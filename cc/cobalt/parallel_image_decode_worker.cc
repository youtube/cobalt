// Copyright 2026 The Cobalt Authors. All Rights Reserved.
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

#include "cc/cobalt/parallel_image_decode_worker.h"

#include <algorithm>
#include <utility>

#include "base/check_op.h"
#include "base/functional/bind.h"
#include "base/location.h"
#include "base/task/task_traits.h"
#include "base/task/thread_pool.h"
#include "base/task/thread_pool/thread_pool_instance.h"
#include "base/threading/platform_thread.h"
#include "base/trace_event/trace_event.h"
#include "cc/base/completion_event.h"

namespace cc::cobalt {

ParallelImageDecodeWorker::DispatchState::DispatchState(
    ImageController::WorkerState* worker_state_in,
    size_t max_concurrent_tasks_in)
    : worker_state(worker_state_in),
      max_concurrent_tasks(std::max<size_t>(1u, max_concurrent_tasks_in)),
      allow_thread_pool(base::PlatformThread::CanChangeThreadType(
          base::ThreadType::kDefault,
          base::ThreadType::kBackground)) {}

ParallelImageDecodeWorker::DispatchState::~DispatchState() = default;

ParallelImageDecodeWorker::ParallelImageDecodeWorker(
    ImageController::WorkerState* worker_state,
    size_t max_concurrent_tasks)
    : worker_state_(worker_state),
      dispatch_state_(
          base::MakeRefCounted<DispatchState>(worker_state,
                                              max_concurrent_tasks)) {
  DCHECK(worker_state_);
}

ParallelImageDecodeWorker::~ParallelImageDecodeWorker() {
  base::AutoLock hold(dispatch_state_->dispatch_lock);
  dispatch_state_->destroyed = true;
  while (dispatch_state_->active_dispatch_callbacks > 0) {
    CompletionEvent destroy_event;
    DCHECK(!dispatch_state_->destroy_event);
    dispatch_state_->destroy_event = &destroy_event;
    {
      base::AutoUnlock release(dispatch_state_->dispatch_lock);
      destroy_event.Wait();
    }
    DCHECK(!dispatch_state_->destroy_event);
  }
  dispatch_state_->worker_state = nullptr;
}

void ParallelImageDecodeWorker::SetMaxConcurrentTasks(
    size_t max_concurrent_tasks) {
  worker_state_->lock.AssertAcquired();
  dispatch_state_->max_concurrent_tasks =
      std::max<size_t>(1u, max_concurrent_tasks);
}

size_t ParallelImageDecodeWorker::max_concurrent_tasks_for_testing() const {
  base::AutoLock hold(worker_state_->lock);
  return dispatch_state_->max_concurrent_tasks;
}

void ParallelImageDecodeWorker::SetAllowThreadPoolForTesting(
    bool allow_thread_pool) {
  base::AutoLock hold(worker_state_->lock);
  dispatch_state_->allow_thread_pool = allow_thread_pool;
}

void ParallelImageDecodeWorker::SetOnStopWaitingForTesting(
    base::OnceClosure callback) {
  base::AutoLock hold(worker_state_->lock);
  dispatch_state_->on_stop_waiting_for_testing = std::move(callback);
}

// static
bool ParallelImageDecodeWorker::IsRequestReadyToRun(
    const ImageController::ImageDecodeRequest& request) {
  return !request.has_external_dependency &&
         (!request.task || request.task->state().IsNew() ||
          request.task->state().IsFinished() ||
          request.task->state().IsCanceled());
}

bool ParallelImageDecodeWorker::HasReadyToRunTask() const {
  worker_state_->lock.AssertAcquired();
  return std::ranges::any_of(
      worker_state_->image_decode_queue.begin(),
      worker_state_->image_decode_queue.end(),
      &ParallelImageDecodeWorker::IsRequestReadyToRun,
      &std::pair<const ImageController::ImageDecodeRequestId,
                 ImageController::ImageDecodeRequest>::second);
}

// static
bool ParallelImageDecodeWorker::UseThreadPoolWorkers(
    const DispatchState& dispatch_state) {
  return dispatch_state.max_concurrent_tasks > 1 &&
         base::ThreadPoolInstance::Get() && dispatch_state.allow_thread_pool;
}

void ParallelImageDecodeWorker::ScheduleIfNeeded(
    const scoped_refptr<base::SequencedTaskRunner>& fallback_worker_runner) {
  worker_state_->lock.AssertAcquired();
  if (dispatch_state_->stopping) {
    return;
  }
  const size_t ready_count = static_cast<size_t>(std::ranges::count_if(
      worker_state_->image_decode_queue.begin(),
      worker_state_->image_decode_queue.end(),
      &ParallelImageDecodeWorker::IsRequestReadyToRun,
      &std::pair<const ImageController::ImageDecodeRequestId,
                 ImageController::ImageDecodeRequest>::second));
  if (ready_count == 0) {
    return;
  }
  if (UseThreadPoolWorkers(*dispatch_state_)) {
    while ((dispatch_state_->queued_worker_tasks +
            dispatch_state_->running_worker_tasks) <
               dispatch_state_->max_concurrent_tasks &&
           dispatch_state_->queued_worker_tasks < ready_count) {
      ++dispatch_state_->queued_worker_tasks;
      // Mirror params.image_worker_task_runner in LayerTreeView::Initialize()
      // (third_party/blink/renderer/platform/widget/compositing/
      // layer_tree_view.cc): WithBaseSyncPrimitives() is required in production
      // because discardable shared memory allocations make synchronous waits on
      // the IO thread, while BEST_EFFORT and PREFER_BACKGROUND keep async image
      // decodes below compositor, main, and raster work.
      if (!base::ThreadPool::PostTask(
              FROM_HERE,
              {base::WithBaseSyncPrimitives(), base::TaskPriority::BEST_EFFORT,
               base::ThreadPolicy::PREFER_BACKGROUND,
               base::TaskShutdownBehavior::CONTINUE_ON_SHUTDOWN},
              base::BindOnce(&ParallelImageDecodeWorker::WorkerEntry,
                             dispatch_state_, /*drain_queue=*/true))) {
        --dispatch_state_->queued_worker_tasks;
        break;
      }
    }
    return;
  }
  if (fallback_worker_runner && dispatch_state_->queued_worker_tasks == 0 &&
      dispatch_state_->running_worker_tasks == 0) {
    ++dispatch_state_->queued_worker_tasks;
    if (!fallback_worker_runner->PostTask(
            FROM_HERE, base::BindOnce(&ParallelImageDecodeWorker::WorkerEntry,
                                      dispatch_state_,
                                      /*drain_queue=*/false))) {
      --dispatch_state_->queued_worker_tasks;
    }
  }
}

void ParallelImageDecodeWorker::WaitUntilIdleForStop() {
  worker_state_->lock.AssertAcquired();
  dispatch_state_->stopping = true;
  while (dispatch_state_->running_worker_tasks > 0) {
    CompletionEvent completion_event;
    DCHECK(!dispatch_state_->idle_completion_event);
    dispatch_state_->idle_completion_event = &completion_event;
    base::OnceClosure on_waiting =
        std::move(dispatch_state_->on_stop_waiting_for_testing);
    {
      base::AutoUnlock release(worker_state_->lock);
      if (on_waiting) {
        std::move(on_waiting).Run();
      }
      completion_event.Wait();
    }
    DCHECK(!dispatch_state_->idle_completion_event);
  }
  dispatch_state_->stopping = false;
}

void ParallelImageDecodeWorker::WaitUntilIdleForFlush() {
  worker_state_->lock.AssertAcquired();
  while (dispatch_state_->queued_worker_tasks > 0 ||
         dispatch_state_->running_worker_tasks > 0) {
    CompletionEvent completion_event;
    DCHECK(!dispatch_state_->idle_completion_event);
    dispatch_state_->idle_completion_event = &completion_event;
    {
      base::AutoUnlock release(worker_state_->lock);
      completion_event.Wait();
    }
    DCHECK(!dispatch_state_->idle_completion_event);
  }
}

bool ParallelImageDecodeWorker::ProcessNextWithLock() {
  return ProcessNextImageDecodeWithLock(worker_state_, dispatch_state_.get());
}

// static
void ParallelImageDecodeWorker::WorkerEntry(
    scoped_refptr<DispatchState> dispatch_state,
    bool drain_queue) {
  TRACE_EVENT0("cc", "ParallelImageDecodeWorker::WorkerEntry");

  ImageController::WorkerState* worker_state = nullptr;
  {
    base::AutoLock dispatch_hold(dispatch_state->dispatch_lock);
    if (dispatch_state->destroyed) {
      return;
    }
    ++dispatch_state->active_dispatch_callbacks;
    worker_state = dispatch_state->worker_state.get();
  }
  DCHECK(worker_state);

  {
    base::AutoLock hold(worker_state->lock);
    DCHECK_GT(dispatch_state->queued_worker_tasks, 0u);
    --dispatch_state->queued_worker_tasks;
    if (!dispatch_state->stopping) {
      if (drain_queue) {
        while (!dispatch_state->stopping &&
               ProcessNextImageDecodeWithLock(worker_state,
                                              dispatch_state.get())) {
        }
      } else {
        ProcessNextImageDecodeWithLock(worker_state, dispatch_state.get());
      }
    }
    if (dispatch_state->running_worker_tasks == 0 &&
        (dispatch_state->stopping ||
         dispatch_state->queued_worker_tasks == 0) &&
        dispatch_state->idle_completion_event) {
      CompletionEvent* event = dispatch_state->idle_completion_event.get();
      dispatch_state->idle_completion_event = nullptr;
      event->Signal();
    }
  }

  {
    base::AutoLock dispatch_hold(dispatch_state->dispatch_lock);
    DCHECK_GT(dispatch_state->active_dispatch_callbacks, 0u);
    --dispatch_state->active_dispatch_callbacks;
    if (dispatch_state->destroyed &&
        dispatch_state->active_dispatch_callbacks == 0 &&
        dispatch_state->destroy_event) {
      CompletionEvent* event = dispatch_state->destroy_event.get();
      dispatch_state->destroy_event = nullptr;
      event->Signal();
    }
  }
}

// Mirrors ImageController::ProcessNextImageDecodeWithLock() in
// cc/tiles/image_controller.cc, except IsRequestReadyToRun() also skips shared
// TileTasks currently scheduled/running on another worker (upstream's single
// worker only checks `!has_external_dependency`), tracks `running_worker_tasks`
// across the unlocked RunOnWorkerThread() call, and defers inserting into
// `requests_needing_completion` until after DidFinish(). Keep in sync when
// rebasing image_controller.cc.
// static
bool ParallelImageDecodeWorker::ProcessNextImageDecodeWithLock(
    ImageController::WorkerState* worker_state,
    DispatchState* dispatch_state) {
  worker_state->lock.AssertAcquired();

  if (worker_state->image_decode_queue.empty()) {
    return false;
  }

  auto decode_it = worker_state->image_decode_queue.begin();
  while (decode_it != worker_state->image_decode_queue.end() &&
         !IsRequestReadyToRun(decode_it->second)) {
    ++decode_it;
  }
  if (decode_it == worker_state->image_decode_queue.end()) {
    return false;
  }

  ImageController::ImageDecodeRequest request = std::move(decode_it->second);
  worker_state->image_decode_queue.erase(decode_it);

  scoped_refptr<TileTask> decode_task = request.task;
  ImageController::ImageDecodeRequestId decode_id = request.id;

  if (decode_task && decode_task->state().IsNew()) {
    decode_task->state().DidSchedule();
    decode_task->state().DidStart();
    ++dispatch_state->running_worker_tasks;
    {
      base::AutoUnlock release(worker_state->lock);
      decode_task->RunOnWorkerThread();
    }
    DCHECK_GT(dispatch_state->running_worker_tasks, 0u);
    --dispatch_state->running_worker_tasks;
    decode_task->state().DidFinish();
  }

  // Publish to `requests_needing_completion` only after RunOnWorkerThread() and
  // DidFinish() complete. StopWorkerTasks() reuses orphaned decode IDs without
  // invalidating `worker_state->weak_ptr`, so inserting earlier would let a
  // stale ImageDecodeCompleted(decode_id) complete the resumed task while it is
  // still running.
  worker_state->requests_needing_completion[decode_id] = std::move(request);
  worker_state->origin_task_runner->PostTask(
      FROM_HERE, base::BindOnce(&ImageController::ImageDecodeCompleted,
                                worker_state->weak_ptr, decode_id));
  return true;
}

}  // namespace cc::cobalt
