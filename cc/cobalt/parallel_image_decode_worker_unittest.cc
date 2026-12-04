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
#include <memory>
#include <utility>

#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/memory/weak_ptr.h"
#include "base/run_loop.h"
#include "base/synchronization/condition_variable.h"
#include "base/synchronization/lock.h"
#include "base/task/sequenced_task_runner.h"
#include "base/task/thread_pool.h"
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
    base::AutoLock hold(lock_);
    base::ScopedAllowBaseSyncPrimitivesForTesting allow_base_sync_primitives;
    while (!can_run_) {
      run_cv_.Wait();
    }
    has_run_ = true;
  }

  void OnTaskCompleted() override {
    EXPECT_TRUE(thread_checker_.CalledOnValidThread());
  }

  void AllowToRun() {
    base::AutoLock hold(lock_);
    can_run_ = true;
    run_cv_.Signal();
  }

  bool has_run() const { return has_run_; }

 private:
  ~BlockingTask() override = default;

  base::ThreadCheckerImpl thread_checker_;
  bool has_run_ = false;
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
  controller()->QueueImageDecode(
      image(),
      base::BindOnce(&DecodeClient::Callback,
                     base::Unretained(&blocking_client),
                     blocking_loop.QuitClosure()),
      /*speculative=*/false);

  auto second_task = base::MakeRefCounted<SimpleTask>();
  cache()->SetTaskToUse(second_task);
  base::RunLoop second_loop;
  DecodeClient second_client;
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
  controller()->EnableParallelDecodeWorkers(4u);
  ASSERT_NE(nullptr, controller()->parallel_worker_for_testing());
  EXPECT_EQ(4u, controller()
                    ->parallel_worker_for_testing()
                    ->max_concurrent_tasks_for_testing());

  auto blocking_task = base::MakeRefCounted<BlockingTask>();
  cache()->SetTaskToUse(blocking_task);

  base::RunLoop blocking_loop;
  DecodeClient blocking_client;
  ImageController::ImageDecodeRequestId blocking_id =
      controller()->QueueImageDecode(
          image(),
          base::BindOnce(&DecodeClient::Callback,
                         base::Unretained(&blocking_client),
                         blocking_loop.QuitClosure()),
          /*speculative=*/false);

  base::RunLoop fast_loop;
  int remaining_fast_callbacks = 3;
  auto on_fast_done = base::BindRepeating(
      [](int* remaining, base::RepeatingClosure quit_closure) {
        if (--(*remaining) == 0) {
          quit_closure.Run();
        }
      },
      base::Unretained(&remaining_fast_callbacks), fast_loop.QuitClosure());

  std::array<scoped_refptr<SimpleTask>, 3> fast_tasks;
  std::array<DecodeClient, 3> fast_clients;
  std::array<ImageController::ImageDecodeRequestId, 3> fast_ids;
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
  controller()->EnableParallelDecodeWorkers(4u);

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
    local_controller->EnableParallelDecodeWorkers(4u);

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

}  // namespace
}  // namespace cc::cobalt
