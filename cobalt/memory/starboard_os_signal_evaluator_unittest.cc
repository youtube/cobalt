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

#include "cobalt/memory/starboard_os_signal_evaluator.h"

#include <memory>
#include <vector>

#include "base/features.h"
#include "base/memory/memory_pressure_listener.h"
#include "base/run_loop.h"
#include "base/task/thread_pool.h"
#include "base/test/bind.h"
#include "base/test/metrics/histogram_tester.h"
#include "base/test/scoped_feature_list.h"
#include "base/test/task_environment.h"
#include "base/time/time.h"
#include "components/memory_pressure/multi_source_memory_pressure_monitor.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace cobalt::memory {

// Fixture installing a mock-time MultiSourceMemoryPressureMonitor with a
// deterministic memory snapshot for StarboardOsSignalEvaluator tests.
class StarboardOsSignalEvaluatorTest : public testing::Test {
 public:
  StarboardOsSignalEvaluatorTest()
      : task_environment_(base::test::TaskEnvironment::TimeSource::MOCK_TIME) {
    feature_list_.InitAndEnableFeature(
        base::features::kCobaltAdaptiveMemoryPressureBackoff);
  }

  void SetUp() override {
    snapshot_.process_bytes = 220ULL * 1024 * 1024;
    snapshot_.system_available_bytes = 500ULL * 1024 * 1024;
    monitor_ =
        std::make_unique<::memory_pressure::MultiSourceMemoryPressureMonitor>();
    monitor_->SetMemorySnapshotGetterForTesting(
        base::BindLambdaForTesting([this]() { return snapshot_; }));
    monitor_->SetDispatchCallbackForTesting(base::BindLambdaForTesting(
        [this](base::MemoryPressureListener::MemoryPressureLevel level) {
          dispatches_.push_back(level);
        }));
    evaluator_ = std::make_unique<StarboardOsSignalEvaluator>(monitor_.get());
  }

  void TearDown() override {
    evaluator_.reset();
    monitor_.reset();
  }

 protected:
  base::test::ScopedFeatureList feature_list_;
  base::test::TaskEnvironment task_environment_;
  ::memory_pressure::MultiSourceMemoryPressureMonitor::MemorySnapshot snapshot_;
  std::unique_ptr<::memory_pressure::MultiSourceMemoryPressureMonitor> monitor_;
  std::unique_ptr<StarboardOsSignalEvaluator> evaluator_;
  std::vector<base::MemoryPressureListener::MemoryPressureLevel> dispatches_;
};

// Covers a Starboard device sending repeated 5s low-memory storms followed by a
// genuine +16 MiB allocation spike: duplicate plateau signals skip expensive
// local reclaim work while leaving no sticky vote, and real growth dispatches
// immediately.
TEST_F(StarboardOsSignalEvaluatorTest,
       SuppressesPlateauStormAndUnregistersCleanly) {
  int local_reclaim_count = 0;

  EXPECT_TRUE(StarboardOsSignalEvaluator::TryHandleLowMemory(
      base::BindLambdaForTesting([&]() { ++local_reclaim_count; })));
  ASSERT_EQ(dispatches_.size(), 1u);
  EXPECT_EQ(dispatches_[0],
            base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_CRITICAL);
  EXPECT_EQ(local_reclaim_count, 1);
  EXPECT_EQ(evaluator_->current_vote(),
            base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_NONE);
  EXPECT_EQ(monitor_->GetCurrentPressureLevel(),
            base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_NONE);

  // Duplicate event 3s later with flat memory is suppressed by adaptive
  // backoff.
  task_environment_.FastForwardBy(base::Seconds(3));
  EXPECT_TRUE(StarboardOsSignalEvaluator::TryHandleLowMemory(
      base::BindLambdaForTesting([&]() { ++local_reclaim_count; })));
  EXPECT_EQ(dispatches_.size(), 1u);
  EXPECT_EQ(local_reclaim_count, 1);

  // +16 MiB growth bypasses backoff immediately and runs local reclaim.
  snapshot_.process_bytes += 16ULL * 1024 * 1024;
  EXPECT_TRUE(StarboardOsSignalEvaluator::TryHandleLowMemory(
      base::BindLambdaForTesting([&]() { ++local_reclaim_count; })));
  ASSERT_EQ(dispatches_.size(), 2u);
  EXPECT_EQ(local_reclaim_count, 2);

  // After destruction, TryHandleLowMemory returns false for direct fallback.
  evaluator_.reset();
  EXPECT_FALSE(StarboardOsSignalEvaluator::TryHandleLowMemory());
}

// Covers Starboard sending kSbEventTypeLowMemory from a non-UI platform thread:
// TryHandleLowMemory safely hops to the evaluator's UI sequence and dispatches
// without data races.
TEST_F(StarboardOsSignalEvaluatorTest, ForwardsOffUiThreadToEvaluatorSequence) {
  int local_reclaim_count = 0;
  base::RunLoop run_loop;

  base::ThreadPool::PostTask(
      FROM_HERE, base::BindLambdaForTesting([&]() {
        EXPECT_TRUE(StarboardOsSignalEvaluator::TryHandleLowMemory(
            base::BindLambdaForTesting([&]() {
              ++local_reclaim_count;
              run_loop.Quit();
            })));
      }));

  run_loop.Run();
  ASSERT_EQ(dispatches_.size(), 1u);
  EXPECT_EQ(local_reclaim_count, 1);
}

// Covers Starboard low-memory notifications coexisting with a periodic
// evaluator holding a MODERATE vote: StarboardOsSignalEvaluator escalates
// immediately to CRITICAL without clearing the other voter's persistent vote.
TEST_F(StarboardOsSignalEvaluatorTest,
       DualVoterDoesNotClearOtherVoterAndEscalatesImmediately) {
  auto other_voter = monitor_->CreateVoter();
  other_voter->SetVote(
      base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_MODERATE, true);
  ASSERT_EQ(dispatches_.size(), 1u);
  EXPECT_EQ(dispatches_[0],
            base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_MODERATE);

  // Even 1s later inside backoff, Starboard CRITICAL escalates immediately and
  // leaves the other voter's MODERATE vote intact afterward.
  task_environment_.FastForwardBy(base::Seconds(1));
  int local_reclaim_count = 0;
  EXPECT_TRUE(StarboardOsSignalEvaluator::TryHandleLowMemory(
      base::BindLambdaForTesting([&]() { ++local_reclaim_count; })));
  ASSERT_EQ(dispatches_.size(), 2u);
  EXPECT_EQ(dispatches_[1],
            base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_CRITICAL);
  EXPECT_EQ(local_reclaim_count, 1);
  EXPECT_EQ(evaluator_->current_vote(),
            base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_NONE);
  EXPECT_EQ(monitor_->GetCurrentPressureLevel(),
            base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_MODERATE);

  other_voter->SetVote(base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_NONE,
                       false);
}

// Covers suppressed 5s storm ticks under adaptive backoff: suppressed signals
// must not toggle the aggregator vote NONE -> CRITICAL -> NONE, preventing
// bogus ~0ms samples in Memory.PressureWindowDuration.CriticalToNone.
TEST_F(StarboardOsSignalEvaluatorTest,
       SuppressedStormDoesNotChurnLevelReporterHistograms) {
  base::HistogramTester histogram_tester;

  EXPECT_TRUE(StarboardOsSignalEvaluator::TryHandleLowMemory());
  ASSERT_EQ(dispatches_.size(), 1u);
  histogram_tester.ExpectTotalCount(
      "Memory.PressureWindowDuration.CriticalToNone", 1);

  for (int i = 0; i < 3; ++i) {
    task_environment_.FastForwardBy(base::Seconds(1));
    EXPECT_TRUE(StarboardOsSignalEvaluator::TryHandleLowMemory());
  }

  EXPECT_EQ(dispatches_.size(), 1u);
  histogram_tester.ExpectTotalCount(
      "Memory.PressureWindowDuration.CriticalToNone", 1);
  histogram_tester.ExpectBucketCount(
      "Cobalt.Memory.AdaptiveBackoffOutcome",
      ::memory_pressure::MultiSourceMemoryPressureMonitor::
          AdaptiveBackoffOutcome::kSuppressed,
      3);
}

}  // namespace cobalt::memory
