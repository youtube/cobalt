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

#ifndef CC_COBALT_PARALLEL_IMAGE_DECODE_WORKER_H_
#define CC_COBALT_PARALLEL_IMAGE_DECODE_WORKER_H_

#include <stddef.h>

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/ref_counted.h"
#include "base/synchronization/lock.h"
#include "base/task/sequenced_task_runner.h"
#include "base/thread_annotations.h"
#include "cc/cc_export.h"
#include "cc/tiles/image_controller.h"

namespace cc {

class CompletionEvent;

namespace cobalt {

// Manages bounded concurrent out-of-raster image decode dispatch on
// base::ThreadPool for ImageController while keeping ImageController's
// WorkerState unified and leaving the stock single-worker path untouched when
// this object is null.
//
// Ownership and threading model: Owned by ImageController and destroyed before
// ImageController's WorkerState is released. Public dispatch methods are called
// on ImageController's origin sequence while holding worker_state_->lock;
// WorkerEntry callbacks execute concurrently on base::ThreadPool and coordinate
// via worker_state_->lock and the disjoint DispatchState::dispatch_lock.
//
// Shutdown and teardown contract:
// - WaitUntilIdleForStop() waits only for active running_worker_tasks to reach
//   zero (never for queued-but-unstarted CONTINUE_ON_SHUTDOWN tasks), avoiding
//   deadlocks during process shutdown.
// - ~ParallelImageDecodeWorker() latches DispatchState::destroyed under a
//   disjoint dispatch_lock, waits for any in-flight WorkerEntry callback to
//   exit, and clears DispatchState::worker_state so late-waking ThreadPool
//   tasks exit immediately without touching destroyed WorkerState.
class CC_EXPORT ParallelImageDecodeWorker {
 public:
  ParallelImageDecodeWorker(ImageController::WorkerState* worker_state,
                            size_t max_concurrent_tasks);
  ParallelImageDecodeWorker(const ParallelImageDecodeWorker&) = delete;
  ParallelImageDecodeWorker& operator=(const ParallelImageDecodeWorker&) =
      delete;
  ~ParallelImageDecodeWorker();

  void SetMaxConcurrentTasks(size_t max_concurrent_tasks);
  size_t max_concurrent_tasks_for_testing() const;
  void SetAllowThreadPoolForTesting(bool allow_thread_pool);
  void SetOnStopWaitingForTesting(base::OnceClosure callback);

  static bool IsRequestReadyToRun(
      const ImageController::ImageDecodeRequest& request);

  bool HasReadyToRunTask() const;

  // Must be called while holding worker_state_->lock.
  void ScheduleIfNeeded(
      const scoped_refptr<base::SequencedTaskRunner>& fallback_worker_runner);
  void WaitUntilIdleForStop();
  void WaitUntilIdleForFlush();
  bool ProcessNextWithLock();

 private:
  struct DispatchState : public base::RefCountedThreadSafe<DispatchState> {
    DispatchState(ImageController::WorkerState* worker_state,
                  size_t max_concurrent_tasks);

    // Guards teardown handoff between ~ParallelImageDecodeWorker() and
    // queued ThreadPool callbacks. Never held simultaneously with
    // worker_state->lock.
    base::Lock dispatch_lock;
    bool destroyed GUARDED_BY(dispatch_lock) = false;
    size_t active_dispatch_callbacks GUARDED_BY(dispatch_lock) = 0;
    raw_ptr<CompletionEvent> destroy_event GUARDED_BY(dispatch_lock) = nullptr;
    raw_ptr<ImageController::WorkerState> worker_state
        GUARDED_BY(dispatch_lock) = nullptr;

    // Task accounting fields guarded by worker_state->lock.
    size_t max_concurrent_tasks = 1;
    bool allow_thread_pool = false;
    size_t queued_worker_tasks = 0;
    size_t running_worker_tasks = 0;
    bool stopping = false;
    raw_ptr<CompletionEvent> idle_completion_event = nullptr;
    base::OnceClosure on_stop_waiting_for_testing;

   private:
    friend class base::RefCountedThreadSafe<DispatchState>;
    ~DispatchState();
  };

  static bool UseThreadPoolWorkers(const DispatchState& dispatch_state);
  static void WorkerEntry(scoped_refptr<DispatchState> dispatch_state,
                          bool drain_queue);
  static bool ProcessNextImageDecodeWithLock(
      ImageController::WorkerState* worker_state,
      DispatchState* dispatch_state);

  raw_ptr<ImageController::WorkerState> worker_state_;
  scoped_refptr<DispatchState> dispatch_state_;
};

}  // namespace cobalt
}  // namespace cc

#endif  // CC_COBALT_PARALLEL_IMAGE_DECODE_WORKER_H_
