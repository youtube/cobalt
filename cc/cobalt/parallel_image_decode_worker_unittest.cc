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

#include <array>
#include <atomic>
#include <memory>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/memory/weak_ptr.h"
#include "base/run_loop.h"
#include "base/synchronization/condition_variable.h"
#include "base/synchronization/lock.h"
#include "base/synchronization/waitable_event.h"
#include "base/task/sequenced_task_runner.h"
#include "base/task/thread_pool.h"
#include "base/test/bind.h"
#include "base/test/test_simple_task_runner.h"
#include "base/threading/thread_checker.h"
#include "base/threading/thread_checker_impl.h"
#include "base/threading/thread_restrictions.h"
#include "base/time/time.h"
#include "cc/test/cc_test_suite.h"
#include "cc/test/skia_common.h"
#include "cc/test/stub_decode_cache.h"
#include "cc/tiles/image_controller.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace cc::cobalt {
namespace {

class TestableCache : public StubDecodeCache {
 public:
  ~TestableCache() override { EXPECT_EQ(number_of_refs_, 0); }

  TaskResult GetTaskForImageAndRef(uint32_t client_id,
                                   const DrawImage& image,
                                   const TracingInfo& tracing_info) override {
    ++number_of_refs_;
    if (task_to_use_) {
      return TaskResult(task_to_use_,
                        /*can_do_hardware_accelerated_decode=*/false);
    }
    return TaskResult(/*need_unref=*/true, /*is_at_raster_decode=*/false,
                      /*can_do_hardware_accelerated_decode=*/false);
  }

  TaskResult GetOutOfRasterDecodeTaskForImageAndRef(uint32_t client_id,
                                                    const DrawImage& image,
                                                    bool speculative) override {
    return GetTaskForImageAndRef(client_id, image, TracingInfo());
  }

  void UnrefImage(const DrawImage& image) override {
    ASSERT_GT(number_of_refs_, 0);
    --number_of_refs_;
  }

  size_t GetMaximumMemoryLimitBytes() const override {
    return 256 * 1024 * 1024;
  }

  int number_of_refs() const { return number_of_refs_; }
  void SetTaskToUse(scoped_refptr<TileTask> task) {
    task_to_use_ = std::move(task);
  }

 private:
  int number_of_refs_ = 0;
  scoped_refptr<TileTask> task_to_use_;
};

class DecodeClient {
 public:
  void Callback(base::OnceClosure quit_closure,
                ImageController::ImageDecodeRequestId id,
                ImageController::ImageDecodeResult result) {
    id_ = id;
    result_ = result;
    std::move(quit_closure).Run();
  }

  ImageController::ImageDecodeRequestId id() const { return id_; }
  ImageController::ImageDecodeResult result() const { return result_; }

 private:
  ImageController::ImageDecodeRequestId id_ = 0;
  ImageController::ImageDecodeResult result_ =
      ImageController::ImageDecodeResult::FAILURE;
};

class SimpleTask : public TileTask {
 public:
  explicit SimpleTask(bool is_raster_task = false)
      : TileTask(TileTask::SupportsConcurrentExecution::kYes,
                 TileTask::SupportsBackgroundThreadPriority::kYes),
        is_raster_task_(is_raster_task) {
    EXPECT_TRUE(thread_checker_.CalledOnValidThread());
  }
  SimpleTask(const SimpleTask&) = delete;
  SimpleTask& operator=(const SimpleTask&) = delete;

  void RunOnWorkerThread() override {
    EXPECT_FALSE(HasCompleted());
    has_run_ = true;
  }
  void OnTaskCompleted() override {
    EXPECT_TRUE(thread_checker_.CalledOnValidThread());
  }
  bool IsRasterTask() const override { return is_raster_task_; }
  bool has_run() const { return has_run_; }

 private:
  ~SimpleTask() override = default;

  base::ThreadChecker thread_checker_;
  bool has_run_ = false;
  bool is_raster_task_;
};

class BlockingTask : public TileTask {
 public:
  BlockingTask()
      : TileTask(TileTask::SupportsConcurrentExecution::kYes,
                 TileTask::SupportsBackgroundThreadPriority::kYes),
        run_cv_(&lock_) {
    EXPECT_TRUE(thread_checker_.CalledOnValidThread());
  }
  BlockingTask(const BlockingTask&) = delete;
  BlockingTask& operator=(const BlockingTask&) = delete;

  void RunOnWorkerThread() override {
    EXPECT_FALSE(HasCompleted());
    EXPECT_FALSE(thread_checker_.CalledOnValidThread());
    EXPECT_EQ(1, active_runs_.fetch_add(1, std::memory_order_acq_rel) + 1);
    run_count_.fetch_add(1, std::memory_order_relaxed);
    started_.Signal();
    base::AutoLock hold(lock_);
    base::ScopedAllowBaseSyncPrimitivesForTesting allow_base_sync_primitives;
    while (!can_run_) {
      run_cv_.Wait();
    }
    has_run_ = true;
    active_runs_.fetch_sub(1, std::memory_order_acq_rel);
  }

  void OnTaskCompleted() override {
    EXPECT_TRUE(thread_checker_.CalledOnValidThread());
  }

  void WaitUntilStarted() { started_.Wait(); }

  void AllowToRun() {
    base::AutoLock hold(lock_);
    can_run_ = true;
    run_cv_.Signal();
  }

  bool has_run() const { return has_run_.load(std::memory_order_acquire); }
  int run_count() const { return run_count_.load(std::memory_order_acquire); }

 private:
  ~BlockingTask() override = default;

  base::ThreadCheckerImpl thread_checker_;
  std::atomic<bool> has_run_{false};
  std::atomic<int> run_count_{0};
  std::atomic<int> active_runs_{0};
  base::WaitableEvent started_;
  base::Lock lock_;
  base::ConditionVariable run_cv_;
  bool can_run_ = false;
};

DrawImage CreateDiscardableDrawImage(gfx::Size size) {
  return DrawImage(CreateDiscardablePaintImage(size), false,
                   SkIRect::MakeWH(size.width(), size.height()),
                   PaintFlags::FilterQuality::kNone, SkM44(),
                   PaintImage::kDefaultFrameIndex, TargetColorParams());
}

class ParallelImageDecodeWorkerTest : public testing::Test {
 public:
  ParallelImageDecodeWorkerTest()
      : task_runner_(base::SequencedTaskRunner::GetCurrentDefault()),
        image_(CreateDiscardableDrawImage(gfx::Size(1, 1))) {}

  void SetUp() override {
    controller_ = std::make_unique<ImageController>(
        task_runner_,
        base::ThreadPool::CreateSequencedTaskRunner(base::TaskTraits()),
        base::DoNothing());
    controller_->SetImageDecodeCache(&cache_);
  }

  void TearDown() override {
    controller_.reset();
    CCTestSuite::RunUntilIdle();
    weak_ptr_factory_.InvalidateWeakPtrs();
  }

  void ResetController() { controller_.reset(); }
  void EnableThreadPoolWorkers(ImageController* target_controller,
                               size_t max_concurrent_tasks) {
    target_controller->EnableParallelDecodeWorkers(max_concurrent_tasks);
    ASSERT_NE(nullptr, target_controller->parallel_worker_for_testing());
    // Hermetic Cobalt builds disable ThreadPool dispatch by default because
    // PlatformThread::CanChangeThreadType() returns false. Force it on here so
    // multi-worker tests exercise base::ThreadPool on all platforms; fallback
    // behavior is covered separately below.
    target_controller->parallel_worker_for_testing()
        ->SetAllowThreadPoolForTesting(true);
  }
  ImageController* controller() { return controller_.get(); }
  TestableCache* cache() { return &cache_; }
  const DrawImage& image() const { return image_; }

  void RunOrTimeout(base::RunLoop* run_loop) {
    task_runner_->PostDelayedTask(
        FROM_HERE,
        base::BindOnce(&ParallelImageDecodeWorkerTest::Timeout,
                       weak_ptr_factory_.GetWeakPtr(),
                       base::Unretained(run_loop)),
        base::Seconds(10));
    run_loop->Run();
    weak_ptr_factory_.InvalidateWeakPtrs();
  }

 private:
  void Timeout(base::RunLoop* run_loop) {
    ADD_FAILURE() << "Timeout waiting for decode callbacks.";
    run_loop->Quit();
  }

  scoped_refptr<base::SequencedTaskRunner> task_runner_;
  TestableCache cache_;
  std::unique_ptr<ImageController> controller_;
  DrawImage image_;
  base::WeakPtrFactory<ParallelImageDecodeWorkerTest> weak_ptr_factory_{this};
};

// Verifies the default OFF-mode invariant: ImageController leaves its
// ParallelImageDecodeWorker null (including when configured with concurrency 1)
// and preserves Chromium's stock single-worker decode serialization.
TEST_F(ParallelImageDecodeWorkerTest,
       DefaultOffLeavesParallelWorkerNullAndRunsSingleWorker) {
  EXPECT_EQ(nullptr, controller()->parallel_worker_for_testing());
  controller()->EnableParallelDecodeWorkers(1u);
  EXPECT_EQ(nullptr, controller()->parallel_worker_for_testing());

  auto blocking_task = base::MakeRefCounted<BlockingTask>();
  cache()->SetTaskToUse(blocking_task);
  base::RunLoop blocking_loop;
  DecodeClient blocking_client;
  base::RunLoop second_loop;
  DecodeClient second_client;
  base::ScopedClosureRunner cleanup(base::BindLambdaForTesting([&]() {
    blocking_task->AllowToRun();
    ResetController();
  }));
  controller()->QueueImageDecode(
      image(),
      base::BindOnce(&DecodeClient::Callback,
                     base::Unretained(&blocking_client),
                     blocking_loop.QuitClosure()),
      /*speculative=*/false);

  auto second_task = base::MakeRefCounted<SimpleTask>();
  cache()->SetTaskToUse(second_task);
  controller()->QueueImageDecode(
      image(),
      base::BindOnce(&DecodeClient::Callback, base::Unretained(&second_client),
                     second_loop.QuitClosure()),
      /*speculative=*/false);

  // Stock single-worker mode keeps second_task queued behind blocking_task.
  base::RunLoop().RunUntilIdle();
  EXPECT_FALSE(second_task->has_run());

  blocking_task->AllowToRun();
  RunOrTimeout(&blocking_loop);
  RunOrTimeout(&second_loop);
  EXPECT_TRUE(blocking_task->has_run());
  EXPECT_TRUE(second_task->has_run());
}

// Verifies the user experience when scrolling onto a YouTube TV shelf where one
// large thumbnail decode takes longer than sibling thumbnails: with parallel
// decode workers enabled (concurrency 4), sibling thumbnail decodes run in
// parallel on base::ThreadPool and complete without waiting behind the blocked
// decode.
TEST_F(ParallelImageDecodeWorkerTest,
       ExecutesConcurrentOutOfRasterDecodesAcrossThreadPool) {
  ASSERT_NO_FATAL_FAILURE(EnableThreadPoolWorkers(controller(), 4u));
  EXPECT_EQ(4u, controller()
                    ->parallel_worker_for_testing()
                    ->max_concurrent_tasks_for_testing());

  auto blocking_task = base::MakeRefCounted<BlockingTask>();
  cache()->SetTaskToUse(blocking_task);

  base::RunLoop blocking_loop;
  DecodeClient blocking_client;
  base::RunLoop fast_loop;
  int remaining_fast_callbacks = 3;
  std::array<scoped_refptr<SimpleTask>, 3> fast_tasks;
  std::array<DecodeClient, 3> fast_clients;
  std::array<ImageController::ImageDecodeRequestId, 3> fast_ids;
  base::ScopedClosureRunner cleanup(base::BindLambdaForTesting([&]() {
    blocking_task->AllowToRun();
    ResetController();
  }));

  ImageController::ImageDecodeRequestId blocking_id =
      controller()->QueueImageDecode(
          image(),
          base::BindOnce(&DecodeClient::Callback,
                         base::Unretained(&blocking_client),
                         blocking_loop.QuitClosure()),
          /*speculative=*/false);

  auto on_fast_done = base::BindRepeating(
      [](int* remaining, base::RepeatingClosure quit_closure) {
        if (--(*remaining) == 0) {
          quit_closure.Run();
        }
      },
      base::Unretained(&remaining_fast_callbacks), fast_loop.QuitClosure());

  for (size_t i = 0; i < 3; ++i) {
    fast_tasks[i] = base::MakeRefCounted<SimpleTask>(/*is_raster_task=*/false);
    cache()->SetTaskToUse(fast_tasks[i]);
    fast_ids[i] = controller()->QueueImageDecode(
        image(),
        base::BindOnce(&DecodeClient::Callback,
                       base::Unretained(&fast_clients[i]), on_fast_done),
        /*speculative=*/false);
  }

  RunOrTimeout(&fast_loop);
  EXPECT_FALSE(blocking_task->has_run());
  for (size_t i = 0; i < 3; ++i) {
    EXPECT_TRUE(fast_tasks[i]->has_run());
    EXPECT_TRUE(fast_tasks[i]->HasCompleted());
    EXPECT_EQ(fast_ids[i], fast_clients[i].id());
    EXPECT_EQ(ImageController::ImageDecodeResult::SUCCESS,
              fast_clients[i].result());
  }

  blocking_task->AllowToRun();
  RunOrTimeout(&blocking_loop);
  EXPECT_TRUE(blocking_task->has_run());
  EXPECT_TRUE(blocking_task->HasCompleted());
  EXPECT_EQ(blocking_id, blocking_client.id());
  EXPECT_EQ(ImageController::ImageDecodeResult::SUCCESS,
            blocking_client.result());
}

// Verifies the user experience when the app suspends or exits during a rapid
// shelf scroll while up to 4 ThreadPool thumbnail decodes are in flight and
// additional decodes are queued beyond the 4-worker cap: tearing down
// ImageController drains running workers without hanging, releases all image
// decode cache references, and notifies pending clients.
TEST_F(ParallelImageDecodeWorkerTest,
       StopsConcurrentWorkerTasksCleanlyWithRunningAndQueuedDecodes) {
  ASSERT_NO_FATAL_FAILURE(EnableThreadPoolWorkers(controller(), 4u));

  std::array<scoped_refptr<BlockingTask>, 6> tasks;
  std::array<DecodeClient, 6> clients;
  for (size_t i = 0; i < tasks.size(); ++i) {
    tasks[i] = base::MakeRefCounted<BlockingTask>();
    cache()->SetTaskToUse(tasks[i]);
    controller()->QueueImageDecode(
        image(),
        base::BindOnce(&DecodeClient::Callback, base::Unretained(&clients[i]),
                       base::DoNothing()),
        /*speculative=*/false);
  }
  EXPECT_EQ(6, cache()->number_of_refs());

  for (auto& task : tasks) {
    task->AllowToRun();
  }
  controller()->SetImageDecodeCache(nullptr);
  EXPECT_EQ(0, cache()->number_of_refs());
  ResetController();
}

// Verifies the user experience when the GPU context is lost and recreated while
// a background thumbnail decode is actively running: SetImageDecodeCache(null)
// blocks inside WaitUntilIdleForStop() until the active decode exits, resets
// the `stopping` flag, and after SetImageDecodeCache(&cache) re-attaches a new
// cache all orphaned and newly queued requests run to completion even with
// previously queued CONTINUE_ON_SHUTDOWN WorkerEntry callbacks still pending.
TEST_F(ParallelImageDecodeWorkerTest,
       StopsWhileTaskIsRunningAndResumesAfterCacheReattach) {
  ASSERT_NO_FATAL_FAILURE(EnableThreadPoolWorkers(controller(), 4u));

  auto blocking_task = base::MakeRefCounted<BlockingTask>();
  cache()->SetTaskToUse(blocking_task);

  base::RunLoop resume_loop;
  int remaining = 3;
  auto on_done = base::BindRepeating(
      [](int* count, base::RepeatingClosure quit) {
        if (--(*count) == 0) {
          quit.Run();
        }
      },
      base::Unretained(&remaining), resume_loop.QuitClosure());

  std::array<DecodeClient, 3> clients;
  base::ScopedClosureRunner cleanup(base::BindLambdaForTesting([&]() {
    blocking_task->AllowToRun();
    ResetController();
  }));
  controller()->QueueImageDecode(
      image(),
      base::BindOnce(&DecodeClient::Callback, base::Unretained(&clients[0]),
                     on_done),
      /*speculative=*/false);
  blocking_task->WaitUntilStarted();

  // Queue two additional tasks that will be orphaned across the cache reset.
  auto second_task = base::MakeRefCounted<SimpleTask>();
  auto third_task = base::MakeRefCounted<SimpleTask>();
  cache()->SetTaskToUse(second_task);
  controller()->QueueImageDecode(
      image(),
      base::BindOnce(&DecodeClient::Callback, base::Unretained(&clients[1]),
                     on_done),
      /*speculative=*/false);
  cache()->SetTaskToUse(third_task);
  controller()->QueueImageDecode(
      image(),
      base::BindOnce(&DecodeClient::Callback, base::Unretained(&clients[2]),
                     on_done),
      /*speculative=*/false);

  // Release the running decode strictly after WaitUntilIdleForStop() enters its
  // wait path, proving the blocking synchronization path actually executed.
  bool stop_waited = false;
  controller()->parallel_worker_for_testing()->SetOnStopWaitingForTesting(
      base::BindOnce(
          [](bool* waited, scoped_refptr<BlockingTask> task) {
            *waited = true;
            base::ThreadPool::PostTask(
                FROM_HERE, {base::TaskPriority::USER_VISIBLE},
                base::BindOnce(&BlockingTask::AllowToRun, std::move(task)));
          },
          base::Unretained(&stop_waited), blocking_task));

  controller()->SetImageDecodeCache(nullptr);
  EXPECT_TRUE(stop_waited);
  EXPECT_TRUE(blocking_task->has_run());
  EXPECT_EQ(0, cache()->number_of_refs());

  // Re-attach the cache with a fresh task and verify all orphaned requests
  // complete (confirming `stopping` was cleared).
  auto resumed_task = base::MakeRefCounted<SimpleTask>();
  cache()->SetTaskToUse(resumed_task);
  controller()->SetImageDecodeCache(cache());
  RunOrTimeout(&resume_loop);
  EXPECT_TRUE(resumed_task->has_run());
  for (const auto& client : clients) {
    EXPECT_EQ(ImageController::ImageDecodeResult::SUCCESS, client.result());
  }
}

// Verifies the user experience when the GPU context is lost and immediately
// recreated while a thumbnail decode is running: a stale ImageDecodeCompleted
// task posted by the pre-reset worker on the origin sequence must not complete
// or notify the caller for the resumed replacement TileTask while that resumed
// decode is still executing on a worker thread.
TEST_F(ParallelImageDecodeWorkerTest,
       StaleCompletionAfterCacheResetDoesNotCompleteResumedRunningTask) {
  ASSERT_NO_FATAL_FAILURE(EnableThreadPoolWorkers(controller(), 4u));

  auto blocking_task = base::MakeRefCounted<BlockingTask>();
  scoped_refptr<BlockingTask> resumed_task;
  cache()->SetTaskToUse(blocking_task);

  base::RunLoop resume_loop;
  int callback_count = 0;
  ImageController::ImageDecodeRequestId callback_id = 0;
  ImageController::ImageDecodeResult callback_result =
      ImageController::ImageDecodeResult::FAILURE;
  base::ScopedClosureRunner cleanup(base::BindLambdaForTesting([&]() {
    blocking_task->AllowToRun();
    if (resumed_task) {
      resumed_task->AllowToRun();
    }
    ResetController();
  }));
  ImageController::ImageDecodeRequestId decode_id =
      controller()->QueueImageDecode(
          image(),
          base::BindLambdaForTesting(
              [&](ImageController::ImageDecodeRequestId id,
                  ImageController::ImageDecodeResult result) {
                ++callback_count;
                callback_id = id;
                callback_result = result;
                resume_loop.Quit();
              }),
          /*speculative=*/false);
  blocking_task->WaitUntilStarted();

  // Release the running decode once WaitUntilIdleForStop() enters its wait
  // path so the worker finishes and posts a stale ImageDecodeCompleted(id)
  // onto the origin sequence before StopWorkerTasks() orphans the request.
  bool stop_waited = false;
  controller()->parallel_worker_for_testing()->SetOnStopWaitingForTesting(
      base::BindOnce(
          [](bool* waited, scoped_refptr<BlockingTask> task) {
            *waited = true;
            base::ThreadPool::PostTask(
                FROM_HERE, {base::TaskPriority::USER_VISIBLE},
                base::BindOnce(&BlockingTask::AllowToRun, std::move(task)));
          },
          base::Unretained(&stop_waited), blocking_task));

  controller()->SetImageDecodeCache(nullptr);
  EXPECT_TRUE(stop_waited);
  EXPECT_TRUE(blocking_task->has_run());
  EXPECT_EQ(0, cache()->number_of_refs());

  // Synchronously re-attach the cache with a fresh blocking task reusing the
  // orphaned decode ID, wait until the resumed task is actively inside
  // RunOnWorkerThread(), and pump the origin sequence so the stale
  // ImageDecodeCompleted(id) runs concurrently with the resumed task.
  resumed_task = base::MakeRefCounted<BlockingTask>();
  cache()->SetTaskToUse(resumed_task);
  controller()->SetImageDecodeCache(cache());
  resumed_task->WaitUntilStarted();

  base::RunLoop().RunUntilIdle();
  EXPECT_FALSE(resumed_task->HasCompleted());
  EXPECT_EQ(0, callback_count);

  resumed_task->AllowToRun();
  RunOrTimeout(&resume_loop);
  EXPECT_TRUE(resumed_task->has_run());
  EXPECT_TRUE(resumed_task->HasCompleted());
  EXPECT_EQ(1, callback_count);
  EXPECT_EQ(decode_id, callback_id);
  EXPECT_EQ(ImageController::ImageDecodeResult::SUCCESS, callback_result);
}

// Verifies the user experience when two tiles or callers request the same
// thumbnail simultaneously under concurrency 4: the shared TileTask executes
// only once (never dispatched concurrently to a second worker), an unrelated
// thumbnail still runs in parallel, and both callers receive SUCCESS callbacks
// only after the shared decode finishes.
TEST_F(ParallelImageDecodeWorkerTest,
       SharedTileTaskRunsOnceAndCompletesBothRequestsUnderConcurrency4) {
  ASSERT_NO_FATAL_FAILURE(EnableThreadPoolWorkers(controller(), 4u));

  auto shared_task = base::MakeRefCounted<BlockingTask>();
  cache()->SetTaskToUse(shared_task);

  std::vector<ImageController::ImageDecodeRequestId> completion_order;
  base::RunLoop both_done_loop;
  base::RunLoop fast_loop;
  DecodeClient fast_client;
  base::ScopedClosureRunner cleanup(base::BindLambdaForTesting([&]() {
    shared_task->AllowToRun();
    ResetController();
  }));
  auto record_done = [&](ImageController::ImageDecodeRequestId id,
                         ImageController::ImageDecodeResult result) {
    EXPECT_EQ(ImageController::ImageDecodeResult::SUCCESS, result);
    EXPECT_TRUE(shared_task->has_run());
    completion_order.push_back(id);
    if (completion_order.size() == 2u) {
      both_done_loop.Quit();
    }
  };

  ImageController::ImageDecodeRequestId first_id =
      controller()->QueueImageDecode(image(),
                                     base::BindLambdaForTesting(record_done),
                                     /*speculative=*/false);
  shared_task->WaitUntilStarted();

  ImageController::ImageDecodeRequestId second_id =
      controller()->QueueImageDecode(image(),
                                     base::BindLambdaForTesting(record_done),
                                     /*speculative=*/false);

  // An independent fast task should complete while the shared task is blocked,
  // confirming parallel workers are active without dispatching `second_id`.
  auto fast_task = base::MakeRefCounted<SimpleTask>();
  cache()->SetTaskToUse(fast_task);
  controller()->QueueImageDecode(
      image(),
      base::BindOnce(&DecodeClient::Callback, base::Unretained(&fast_client),
                     fast_loop.QuitClosure()),
      /*speculative=*/false);
  RunOrTimeout(&fast_loop);
  EXPECT_TRUE(fast_task->has_run());
  EXPECT_TRUE(completion_order.empty());
  EXPECT_EQ(1, shared_task->run_count());

  shared_task->AllowToRun();
  RunOrTimeout(&both_done_loop);
  EXPECT_EQ(1, shared_task->run_count());
  ASSERT_EQ(2u, completion_order.size());
  EXPECT_EQ(first_id, completion_order[0]);
  EXPECT_EQ(second_id, completion_order[1]);
}

// Verifies the DispatchState shutdown/teardown contract under repeated bursts:
// destroying ImageController immediately after queuing concurrent ThreadPool
// decodes never hangs waiting for unstarted tasks and never touches freed
// WorkerState if queued ThreadPool callbacks wake up after destruction.
TEST_F(ParallelImageDecodeWorkerTest,
       DestroysCleanlyWithQueuedThreadPoolTasksStress) {
  ResetController();
  for (int iter = 0; iter < 15; ++iter) {
    TestableCache local_cache;
    auto local_controller = std::make_unique<ImageController>(
        base::SequencedTaskRunner::GetCurrentDefault(),
        base::ThreadPool::CreateSequencedTaskRunner(base::TaskTraits()),
        base::DoNothing());
    local_controller->SetImageDecodeCache(&local_cache);
    ASSERT_NO_FATAL_FAILURE(
        EnableThreadPoolWorkers(local_controller.get(), 4u));

    std::array<scoped_refptr<SimpleTask>, 8> tasks;
    for (size_t i = 0; i < tasks.size(); ++i) {
      tasks[i] = base::MakeRefCounted<SimpleTask>(/*is_raster_task=*/false);
      local_cache.SetTaskToUse(tasks[i]);
      local_controller->QueueImageDecode(image(), base::DoNothing(),
                                         /*speculative=*/false);
    }

    // Destroy immediately while ThreadPool workers are still racing to start
    // or wake up.
    local_controller.reset();
    CCTestSuite::RunUntilIdle();
    EXPECT_EQ(0, local_cache.number_of_refs());
  }
}

// Verifies the user experience on hermetic builds where ThreadPool cannot
// lower worker priority to kBackground (leaving ThreadPool workers at
// foreground priority): even when max_concurrent_tasks > 1,
// ParallelImageDecodeWorker routes decodes to the dedicated low-priority
// fallback runner and processes only one image per posted task so async
// decode pauses take effect between images without draining the whole queue.
TEST_F(ParallelImageDecodeWorkerTest,
       FallsBackToSingleImageTasksOnFallbackRunnerWhenThreadPoolDisallowed) {
  auto fallback_runner = base::MakeRefCounted<base::TestSimpleTaskRunner>();
  TestableCache local_cache;
  auto local_controller = std::make_unique<ImageController>(
      base::SequencedTaskRunner::GetCurrentDefault(), fallback_runner,
      base::DoNothing());
  local_controller->SetImageDecodeCache(&local_cache);
  local_controller->EnableParallelDecodeWorkers(2u);
  ASSERT_NE(nullptr, local_controller->parallel_worker_for_testing());
  local_controller->parallel_worker_for_testing()->SetAllowThreadPoolForTesting(
      false);

  auto first_task = base::MakeRefCounted<SimpleTask>();
  auto second_task = base::MakeRefCounted<SimpleTask>();
  DecodeClient first_client;
  DecodeClient second_client;
  base::RunLoop first_loop;
  base::RunLoop second_loop;

  local_cache.SetTaskToUse(first_task);
  ImageController::ImageDecodeRequestId first_id =
      local_controller->QueueImageDecode(
          image(),
          base::BindOnce(&DecodeClient::Callback,
                         base::Unretained(&first_client),
                         first_loop.QuitClosure()),
          /*speculative=*/false);

  local_cache.SetTaskToUse(second_task);
  ImageController::ImageDecodeRequestId second_id =
      local_controller->QueueImageDecode(
          image(),
          base::BindOnce(&DecodeClient::Callback,
                         base::Unretained(&second_client),
                         second_loop.QuitClosure()),
          /*speculative=*/false);

  // Dispatch must target fallback_runner (not base::ThreadPool) with one
  // queued task for the single-worker fallback path.
  CCTestSuite::RunUntilIdle();
  EXPECT_EQ(1u, fallback_runner->NumPendingTasks());
  EXPECT_FALSE(first_task->has_run());
  EXPECT_FALSE(second_task->has_run());

  // Running one fallback task must execute only the first image (not drain the
  // entire queue in an unbounded loop).
  fallback_runner->RunPendingTasks();
  EXPECT_TRUE(first_task->has_run());
  EXPECT_FALSE(second_task->has_run());
  EXPECT_EQ(0u, fallback_runner->NumPendingTasks());

  // Completing the first decode on the origin sequence schedules the next
  // single-image task onto fallback_runner.
  RunOrTimeout(&first_loop);
  EXPECT_EQ(first_id, first_client.id());
  EXPECT_EQ(ImageController::ImageDecodeResult::SUCCESS, first_client.result());
  EXPECT_EQ(1u, fallback_runner->NumPendingTasks());
  EXPECT_FALSE(second_task->has_run());

  fallback_runner->RunPendingTasks();
  EXPECT_TRUE(second_task->has_run());
  RunOrTimeout(&second_loop);
  EXPECT_EQ(second_id, second_client.id());
  EXPECT_EQ(ImageController::ImageDecodeResult::SUCCESS,
            second_client.result());

  local_controller->SetImageDecodeCache(nullptr);
  local_controller.reset();
  EXPECT_EQ(0, local_cache.number_of_refs());
}

}  // namespace
}  // namespace cc::cobalt
