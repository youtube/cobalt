// Copyright 2014 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "components/discardable_memory/service/discardable_shared_memory_manager.h"

#include <stddef.h>
#include <stdint.h>

#include <array>
#include <memory>

#include "base/memory/raw_ptr.h"
#include "base/memory/unsafe_shared_memory_region.h"
#include "base/memory_coordinator/test_memory_consumer_registry.h"
#include "base/test/scoped_feature_list.h"
#include "base/test/task_environment.h"
#include "base/threading/simple_thread.h"
#include "base/time/time.h"
#include "build/build_config.h"
#include "testing/gtest/include/gtest/gtest.h"

#if BUILDFLAG(IS_COBALT)
#include <optional>
#include <string>
#include <vector>

#include "base/features.h"
#endif  // BUILDFLAG(IS_COBALT)

namespace discardable_memory {
namespace {

constexpr int kInvalidUniqueID = -1;

class TestDiscardableSharedMemoryManager
    : public DiscardableSharedMemoryManager {
 public:
  TestDiscardableSharedMemoryManager() = default;

  void set_enforce_memory_policy_pending(bool enforce_memory_policy_pending) {
    enforce_memory_policy_pending_ = enforce_memory_policy_pending;
  }
  bool enforce_memory_policy_pending() const {
    return enforce_memory_policy_pending_;
  }

 private:
  // Overriden from DiscardableSharedMemoryManager:
  void ScheduleEnforceMemoryPolicy() override {
    enforce_memory_policy_pending_ = true;
  }

  bool enforce_memory_policy_pending_ = false;
};

class DiscardableSharedMemoryManagerTest : public testing::Test {
 protected:
  // Overridden from testing::Test:
  void SetUp() override {
    manager_ = std::make_unique<TestDiscardableSharedMemoryManager>();
  }

  base::TestMemoryConsumerRegistry test_memory_consumer_registry_;
  // DiscardableSharedMemoryManager requires a message loop and a worker thread.
  base::test::TaskEnvironment task_environment_{
      base::test::TaskEnvironment::TimeSource::MOCK_TIME};
  std::unique_ptr<TestDiscardableSharedMemoryManager> manager_;
};

TEST_F(DiscardableSharedMemoryManagerTest, AllocateForClient) {
  constexpr int kDataSize = 1024;
  std::array<uint8_t, kDataSize> data;
  data.fill(0x80);

  base::UnsafeSharedMemoryRegion shared_region;
  manager_->AllocateLockedDiscardableSharedMemoryForClient(
      kInvalidUniqueID, kDataSize, 0, &shared_region);
  ASSERT_TRUE(shared_region.IsValid());

  base::DiscardableSharedMemory memory(std::move(shared_region));
  bool rv = memory.Map(kDataSize);
  ASSERT_TRUE(rv);

  memory.memory().copy_from(data);
  task_environment_.FastForwardBy(base::Seconds(1));
  memory.Unlock(0, 0);

  ASSERT_EQ(base::DiscardableSharedMemory::SUCCESS, memory.Lock(0, 0));
  EXPECT_EQ(data, memory.memory());
  memory.Unlock(0, 0);
}

TEST_F(DiscardableSharedMemoryManagerTest, Purge) {
  constexpr int kDataSize = 1024;

  base::UnsafeSharedMemoryRegion shared_region1;
  manager_->AllocateLockedDiscardableSharedMemoryForClient(
      kInvalidUniqueID, kDataSize, 1, &shared_region1);
  ASSERT_TRUE(shared_region1.IsValid());

  base::DiscardableSharedMemory memory1(std::move(shared_region1));
  bool rv = memory1.Map(kDataSize);
  ASSERT_TRUE(rv);

  base::UnsafeSharedMemoryRegion shared_region2;
  manager_->AllocateLockedDiscardableSharedMemoryForClient(
      kInvalidUniqueID, kDataSize, 2, &shared_region2);
  ASSERT_TRUE(shared_region2.IsValid());

  base::DiscardableSharedMemory memory2(std::move(shared_region2));
  rv = memory2.Map(kDataSize);
  ASSERT_TRUE(rv);

  // Enough memory for both allocations.
  task_environment_.FastForwardBy(base::Seconds(1));
  manager_->SetMaxBytes(memory1.mapped_size() + memory2.mapped_size());

  task_environment_.FastForwardBy(base::Seconds(1));
  memory1.Unlock(0, 0);
  memory2.Unlock(0, 0);

  // Manager should not have to schedule another call to EnforceMemoryPolicy().
  task_environment_.FastForwardBy(base::Seconds(1));
  manager_->EnforceMemoryPolicy();
  EXPECT_FALSE(manager_->enforce_memory_policy_pending());

  // Memory should still be resident.
  EXPECT_TRUE(memory1.IsMemoryResident());
  EXPECT_TRUE(memory2.IsMemoryResident());

  auto lock_rv = memory1.Lock(0, 0);
  EXPECT_EQ(base::DiscardableSharedMemory::SUCCESS, lock_rv);
  lock_rv = memory2.Lock(0, 0);
  EXPECT_EQ(base::DiscardableSharedMemory::SUCCESS, lock_rv);

  task_environment_.FastForwardBy(base::Seconds(1));
  memory1.Unlock(0, 0);
  task_environment_.FastForwardBy(base::Seconds(1));
  memory2.Unlock(0, 0);

  // Just enough memory for one allocation.
  task_environment_.FastForwardBy(base::Seconds(1));
  manager_->SetMaxBytes(memory2.mapped_size());
  EXPECT_FALSE(manager_->enforce_memory_policy_pending());

  // LRU allocation should still be resident.
  EXPECT_FALSE(memory1.IsMemoryResident());
  EXPECT_TRUE(memory2.IsMemoryResident());

  lock_rv = memory1.Lock(0, 0);
  EXPECT_EQ(base::DiscardableSharedMemory::FAILED, lock_rv);
  lock_rv = memory2.Lock(0, 0);
  EXPECT_EQ(base::DiscardableSharedMemory::SUCCESS, lock_rv);
}

TEST_F(DiscardableSharedMemoryManagerTest, EnforceMemoryPolicy) {
  constexpr int kDataSize = 1024;

  base::UnsafeSharedMemoryRegion shared_region;
  manager_->AllocateLockedDiscardableSharedMemoryForClient(
      kInvalidUniqueID, kDataSize, 0, &shared_region);
  ASSERT_TRUE(shared_region.IsValid());

  base::DiscardableSharedMemory memory(std::move(shared_region));
  bool rv = memory.Map(kDataSize);
  ASSERT_TRUE(rv);

  // Not enough memory for one allocation.
  task_environment_.FastForwardBy(base::Seconds(1));
  manager_->SetMaxBytes(memory.mapped_size() - 1);
  // We need to enforce memory policy as our memory usage is currently above
  // the limit.
  EXPECT_TRUE(manager_->enforce_memory_policy_pending());

  manager_->set_enforce_memory_policy_pending(false);
  task_environment_.FastForwardBy(base::Seconds(1));
  manager_->EnforceMemoryPolicy();
  // Still need to enforce memory policy as nothing can be purged.
  EXPECT_TRUE(manager_->enforce_memory_policy_pending());

  task_environment_.FastForwardBy(base::Seconds(1));
  memory.Unlock(0, 0);

  manager_->set_enforce_memory_policy_pending(false);
  task_environment_.FastForwardBy(base::Seconds(1));
  manager_->EnforceMemoryPolicy();
  // Memory policy should have successfully been enforced.
  EXPECT_FALSE(manager_->enforce_memory_policy_pending());

  EXPECT_EQ(base::DiscardableSharedMemory::FAILED, memory.Lock(0, 0));
}

TEST_F(DiscardableSharedMemoryManagerTest,
       ReduceMemoryAfterSegmentHasBeenDeleted) {
  constexpr int kDataSize = 1024;

  base::UnsafeSharedMemoryRegion shared_region1;
  manager_->AllocateLockedDiscardableSharedMemoryForClient(
      kInvalidUniqueID, kDataSize, 1, &shared_region1);
  ASSERT_TRUE(shared_region1.IsValid());

  base::DiscardableSharedMemory memory1(std::move(shared_region1));
  bool rv = memory1.Map(kDataSize);
  ASSERT_TRUE(rv);

  base::UnsafeSharedMemoryRegion shared_region2;
  manager_->AllocateLockedDiscardableSharedMemoryForClient(
      kInvalidUniqueID, kDataSize, 2, &shared_region2);
  ASSERT_TRUE(shared_region2.IsValid());

  base::DiscardableSharedMemory memory2(std::move(shared_region2));
  rv = memory2.Map(kDataSize);
  ASSERT_TRUE(rv);

  // Unlock and delete segment 1.
  task_environment_.FastForwardBy(base::Seconds(1));
  memory1.Unlock(0, 0);
  memory1.Unmap();
  memory1.Close();
  manager_->ClientDeletedDiscardableSharedMemory(1, kInvalidUniqueID);

  // Make sure the manager is able to reduce memory after the segment 1 was
  // deleted.
  task_environment_.FastForwardBy(base::Seconds(1));
  manager_->SetMaxBytes(0);

  // Unlock segment 2.
  task_environment_.FastForwardBy(base::Seconds(1));
  memory2.Unlock(0, 0);
}

TEST_F(DiscardableSharedMemoryManagerTest, OnModerateMemoryPressure) {
  constexpr int kDataSize = 1024;

  base::UnsafeSharedMemoryRegion shared_region1;
  manager_->AllocateLockedDiscardableSharedMemoryForClient(
      kInvalidUniqueID, kDataSize, 1, &shared_region1);
  ASSERT_TRUE(shared_region1.IsValid());
  base::DiscardableSharedMemory memory1(std::move(shared_region1));
  ASSERT_TRUE(memory1.Map(kDataSize));

  base::UnsafeSharedMemoryRegion shared_region2;
  manager_->AllocateLockedDiscardableSharedMemoryForClient(
      kInvalidUniqueID, kDataSize, 2, &shared_region2);
  ASSERT_TRUE(shared_region2.IsValid());
  base::DiscardableSharedMemory memory2(std::move(shared_region2));
  ASSERT_TRUE(memory2.Map(kDataSize));

  // Allow two segments to be resident so moderate pressure should trim to one.
  task_environment_.FastForwardBy(base::Seconds(1));
  manager_->SetMaxBytes(memory1.mapped_size() + memory2.mapped_size());
  task_environment_.FastForwardBy(base::Seconds(1));
  memory1.Unlock(0, 0);
  task_environment_.FastForwardBy(base::Seconds(1));
  memory2.Unlock(0, 0);
  // Manager time must be after all segment unlock times for eviction to work.
  task_environment_.FastForwardBy(base::Seconds(1));

  test_memory_consumer_registry_.NotifyUpdateMemoryLimit(50);
  test_memory_consumer_registry_.NotifyReleaseMemory();
  manager_->FlushMemoryPressureTaskRunnerForTesting(
      task_environment_.QuitClosure());
  task_environment_.RunUntilQuit();

  EXPECT_EQ(memory2.mapped_size(), manager_->GetBytesAllocated());
  EXPECT_FALSE(memory1.IsMemoryResident());
  EXPECT_TRUE(memory2.IsMemoryResident());
}

TEST_F(DiscardableSharedMemoryManagerTest, OnCriticalMemoryPressure) {
  constexpr int kDataSize = 1024;

  base::UnsafeSharedMemoryRegion shared_region1;
  manager_->AllocateLockedDiscardableSharedMemoryForClient(
      kInvalidUniqueID, kDataSize, 1, &shared_region1);
  ASSERT_TRUE(shared_region1.IsValid());
  base::DiscardableSharedMemory memory1(std::move(shared_region1));
  ASSERT_TRUE(memory1.Map(kDataSize));

  base::UnsafeSharedMemoryRegion shared_region2;
  manager_->AllocateLockedDiscardableSharedMemoryForClient(
      kInvalidUniqueID, kDataSize, 2, &shared_region2);
  ASSERT_TRUE(shared_region2.IsValid());
  base::DiscardableSharedMemory memory2(std::move(shared_region2));
  ASSERT_TRUE(memory2.Map(kDataSize));

  task_environment_.FastForwardBy(base::Seconds(1));
  manager_->SetMaxBytes(memory1.mapped_size() + memory2.mapped_size());
  task_environment_.FastForwardBy(base::Seconds(1));
  memory1.Unlock(0, 0);
  task_environment_.FastForwardBy(base::Seconds(1));
  memory2.Unlock(0, 0);
  // Manager time must be after all segment unlock times for eviction to work.
  task_environment_.FastForwardBy(base::Seconds(1));

  test_memory_consumer_registry_.NotifyUpdateMemoryLimit(0);
  test_memory_consumer_registry_.NotifyReleaseMemory();
  manager_->FlushMemoryPressureTaskRunnerForTesting(
      task_environment_.QuitClosure());
  task_environment_.RunUntilQuit();

  EXPECT_EQ(0u, manager_->GetBytesAllocated());
  EXPECT_FALSE(memory1.IsMemoryResident());
  EXPECT_FALSE(memory2.IsMemoryResident());
}

class DiscardableSharedMemoryManagerScheduleEnforceMemoryPolicyTest
    : public testing::Test {
 protected:
  // Overridden from testing::Test:
  void SetUp() override {
    manager_ = std::make_unique<DiscardableSharedMemoryManager>();
  }

  // DiscardableSharedMemoryManager requires a message loop and a worker thread.
  base::test::TaskEnvironment task_environment_{
      base::test::TaskEnvironment::TimeSource::MOCK_TIME};
  std::unique_ptr<DiscardableSharedMemoryManager> manager_;
};

class SetMaxBytesRunner : public base::DelegateSimpleThread::Delegate {
 public:
  SetMaxBytesRunner(DiscardableSharedMemoryManager* manager, size_t bytes)
      : manager_(manager), bytes_(bytes) {}
  ~SetMaxBytesRunner() override = default;

  void Run() override { manager_->SetMaxBytes(bytes_); }

 private:
  const raw_ptr<DiscardableSharedMemoryManager> manager_;
  const size_t bytes_;
};

TEST_F(DiscardableSharedMemoryManagerScheduleEnforceMemoryPolicyTest,
       SetMaxBytesOnSimpleThread) {
  constexpr int kDataSize = 1024;

  base::UnsafeSharedMemoryRegion shared_region;
  manager_->AllocateLockedDiscardableSharedMemoryForClient(
      kInvalidUniqueID, kDataSize, 0, &shared_region);
  ASSERT_TRUE(shared_region.IsValid());

  // Set the max bytes to a value that will require EnforceMemoryPolicy()
  // to be schedule on a thread without a message loop.
  SetMaxBytesRunner runner(manager_.get(), kDataSize - 1);
  base::DelegateSimpleThread thread(&runner, "max_bytes_setter");
  thread.Start();
  thread.Join();
}

TEST_F(DiscardableSharedMemoryManagerTest,
       MemoryConsumerLimitUpdateAndRelease) {
  constexpr int kDataSize = 1024;

  base::UnsafeSharedMemoryRegion shared_region1;
  manager_->AllocateLockedDiscardableSharedMemoryForClient(
      kInvalidUniqueID, kDataSize, 1, &shared_region1);
  ASSERT_TRUE(shared_region1.IsValid());
  base::DiscardableSharedMemory memory1(std::move(shared_region1));
  ASSERT_TRUE(memory1.Map(kDataSize));

  base::UnsafeSharedMemoryRegion shared_region2;
  manager_->AllocateLockedDiscardableSharedMemoryForClient(
      kInvalidUniqueID, kDataSize, 2, &shared_region2);
  ASSERT_TRUE(shared_region2.IsValid());
  base::DiscardableSharedMemory memory2(std::move(shared_region2));
  ASSERT_TRUE(memory2.Map(kDataSize));

  // Allow two segments to be resident.
  task_environment_.FastForwardBy(base::Seconds(1));
  manager_->SetMaxBytes(memory1.mapped_size() + memory2.mapped_size());
  task_environment_.FastForwardBy(base::Seconds(1));
  memory1.Unlock(0, 0);
  task_environment_.FastForwardBy(base::Seconds(1));
  memory2.Unlock(0, 0);
  // Manager time must be after all segment unlock times for eviction to work.
  task_environment_.FastForwardBy(base::Seconds(1));

  // Limit update to 50% alone should NOT evict memory immediately.
  test_memory_consumer_registry_.NotifyUpdateMemoryLimit(50);
  manager_->FlushMemoryPressureTaskRunnerForTesting(
      task_environment_.QuitClosure());
  task_environment_.RunUntilQuit();
  EXPECT_EQ(memory1.mapped_size() + memory2.mapped_size(),
            manager_->GetBytesAllocated());
  EXPECT_TRUE(memory1.IsMemoryResident());
  EXPECT_TRUE(memory2.IsMemoryResident());

  // Memory release should reduce effective limit to 50% (one segment).
  test_memory_consumer_registry_.NotifyReleaseMemory();
  manager_->FlushMemoryPressureTaskRunnerForTesting(
      task_environment_.QuitClosure());
  task_environment_.RunUntilQuit();
  EXPECT_EQ(memory2.mapped_size(), manager_->GetBytesAllocated());
  EXPECT_FALSE(memory1.IsMemoryResident());
  EXPECT_TRUE(memory2.IsMemoryResident());

  // Relieving pressure should restore the limit, but not re-allocate memory.
  test_memory_consumer_registry_.NotifyUpdateMemoryLimit(100);
  test_memory_consumer_registry_.NotifyReleaseMemory();
  manager_->FlushMemoryPressureTaskRunnerForTesting(
      task_environment_.QuitClosure());
  task_environment_.RunUntilQuit();
  EXPECT_EQ(memory2.mapped_size(), manager_->GetBytesAllocated());

  // Critical pressure (0% limit) should reduce limit and release all segments.
  test_memory_consumer_registry_.NotifyUpdateMemoryLimit(0);
  test_memory_consumer_registry_.NotifyReleaseMemory();
  manager_->FlushMemoryPressureTaskRunnerForTesting(
      task_environment_.QuitClosure());
  task_environment_.RunUntilQuit();
  EXPECT_EQ(0u, manager_->GetBytesAllocated());
  EXPECT_FALSE(memory2.IsMemoryResident());
}

#if BUILDFLAG(IS_COBALT)
void AllocateSegments(
    DiscardableSharedMemoryManager* manager,
    base::test::TaskEnvironment* task_environment,
    size_t count,
    bool unlock_segments,
    std::vector<std::unique_ptr<base::DiscardableSharedMemory>>* segments) {
  ASSERT_GT(count, 0u);
  constexpr int kDataSize = 1024;
  segments->clear();
  segments->reserve(count);
  for (size_t i = 0; i < count; ++i) {
    base::UnsafeSharedMemoryRegion region;
    manager->AllocateLockedDiscardableSharedMemoryForClient(
        kInvalidUniqueID, kDataSize, static_cast<int32_t>(i + 1), &region);
    ASSERT_TRUE(region.IsValid());
    auto segment =
        std::make_unique<base::DiscardableSharedMemory>(std::move(region));
    ASSERT_TRUE(segment->Map(kDataSize));
    segments->push_back(std::move(segment));
  }

  const size_t seg_size = (*segments)[0]->mapped_size();
  manager->SetMaxBytes(seg_size * count);
  if (unlock_segments) {
    for (auto& segment : *segments) {
      task_environment->FastForwardBy(base::Seconds(1));
      segment->Unlock(0, 0);
    }
    task_environment->FastForwardBy(base::Seconds(1));
  }
}

void RunReleaseWithLimit(base::TestMemoryConsumerRegistry* registry,
                         DiscardableSharedMemoryManager* manager,
                         base::test::TaskEnvironment* task_environment,
                         int limit) {
  registry->NotifyUpdateMemoryLimit(limit);
  registry->NotifyReleaseMemory();
  manager->FlushMemoryPressureTaskRunnerForTesting(
      task_environment->QuitClosure());
  task_environment->RunUntilQuit();
}

void RunModeratePressureCase(std::optional<std::string> fraction_param,
                             size_t segment_count,
                             bool unlock_segments,
                             int limit,
                             size_t expected_remaining_segments,
                             bool expected_enforce_pending) {
  base::test::ScopedFeatureList scoped_features;
  if (fraction_param.has_value()) {
    scoped_features.InitAndEnableFeatureWithParameters(
        base::features::kCobaltDiscardableModeratePressureLimit,
        {{base::features::kCobaltDiscardableModeratePressureLimitFraction.name,
          *fraction_param}});
  } else {
    scoped_features.InitAndDisableFeature(
        base::features::kCobaltDiscardableModeratePressureLimit);
  }

  base::TestMemoryConsumerRegistry registry;
  base::test::TaskEnvironment task_environment{
      base::test::TaskEnvironment::TimeSource::MOCK_TIME};
  TestDiscardableSharedMemoryManager manager;

  std::vector<std::unique_ptr<base::DiscardableSharedMemory>> segments;
  ASSERT_NO_FATAL_FAILURE(AllocateSegments(
      &manager, &task_environment, segment_count, unlock_segments, &segments));
  const size_t seg_size = segments[0]->mapped_size();

  RunReleaseWithLimit(&registry, &manager, &task_environment, limit);

  EXPECT_EQ(seg_size * expected_remaining_segments,
            manager.GetBytesAllocated());
  EXPECT_EQ(expected_enforce_pending, manager.enforce_memory_policy_pending());
  const size_t evicted_count = segment_count - expected_remaining_segments;
  for (size_t i = 0; i < segment_count; ++i) {
    EXPECT_EQ(i >= evicted_count, segments[i]->IsMemoryResident());
  }
}

TEST(DiscardableSharedMemoryManagerCobaltTest, DisabledKeepsHalfLimit) {
  ASSERT_NO_FATAL_FAILURE(
      RunModeratePressureCase(std::nullopt, 4, true, 50, 2, false));
}

TEST(DiscardableSharedMemoryManagerCobaltTest, UsesFractionParam) {
  ASSERT_NO_FATAL_FAILURE(
      RunModeratePressureCase("0.25", 4, true, 50, 1, false));
}

TEST(DiscardableSharedMemoryManagerCobaltTest, ZeroFractionPurgesAll) {
  ASSERT_NO_FATAL_FAILURE(RunModeratePressureCase("0", 2, true, 50, 0, false));
}

TEST(DiscardableSharedMemoryManagerCobaltTest, ClampsOutOfRangeFraction) {
  ASSERT_NO_FATAL_FAILURE(
      RunModeratePressureCase("-0.5", 4, true, 50, 0, false));
  ASSERT_NO_FATAL_FAILURE(
      RunModeratePressureCase("1.5", 4, true, 50, 2, false));
}

TEST(DiscardableSharedMemoryManagerCobaltTest, IgnoresZeroAndFullLimit) {
  base::test::ScopedFeatureList scoped_features;
  scoped_features.InitAndEnableFeatureWithParameters(
      base::features::kCobaltDiscardableModeratePressureLimit,
      {{base::features::kCobaltDiscardableModeratePressureLimitFraction.name,
        "0.25"}});

  base::TestMemoryConsumerRegistry registry;
  base::test::TaskEnvironment task_environment{
      base::test::TaskEnvironment::TimeSource::MOCK_TIME};
  TestDiscardableSharedMemoryManager manager;

  std::vector<std::unique_ptr<base::DiscardableSharedMemory>> segments;
  ASSERT_NO_FATAL_FAILURE(
      AllocateSegments(&manager, &task_environment, 4, true, &segments));
  const size_t seg_size = segments[0]->mapped_size();

  RunReleaseWithLimit(&registry, &manager, &task_environment, 100);
  EXPECT_EQ(seg_size * 4, manager.GetBytesAllocated());

  RunReleaseWithLimit(&registry, &manager, &task_environment, 0);
  EXPECT_EQ(0u, manager.GetBytesAllocated());
}

TEST(DiscardableSharedMemoryManagerCobaltTest, RespectsStricterLimit) {
  {
    base::test::ScopedFeatureList scoped_features;
    scoped_features.InitAndEnableFeatureWithParameters(
        base::features::kCobaltDiscardableModeratePressureLimit,
        {{base::features::kCobaltDiscardableModeratePressureLimitFraction.name,
          "0.75"}});

    base::TestMemoryConsumerRegistry registry;
    base::test::TaskEnvironment task_environment{
        base::test::TaskEnvironment::TimeSource::MOCK_TIME};
    TestDiscardableSharedMemoryManager manager;

    std::vector<std::unique_ptr<base::DiscardableSharedMemory>> segments;
    ASSERT_NO_FATAL_FAILURE(
        AllocateSegments(&manager, &task_environment, 4, true, &segments));
    const size_t seg_size = segments[0]->mapped_size();

    // Drop usage to 3/4 (equals target_bytes at 0.75, still above 50% limit).
    segments[0]->Unmap();
    segments[0]->Close();
    manager.ClientDeletedDiscardableSharedMemory(1, kInvalidUniqueID);

    RunReleaseWithLimit(&registry, &manager, &task_environment, 50);

    EXPECT_EQ(seg_size * 2, manager.GetBytesAllocated());
    EXPECT_FALSE(manager.enforce_memory_policy_pending());
  }
  ASSERT_NO_FATAL_FAILURE(
      RunModeratePressureCase("0.25", 10, true, 10, 1, false));
}

TEST(DiscardableSharedMemoryManagerCobaltTest,
     SchedulesEnforceWhenLockedSegmentsExceedLimit) {
  ASSERT_NO_FATAL_FAILURE(
      RunModeratePressureCase("0.25", 4, false, 50, 4, true));
}
#endif  // BUILDFLAG(IS_COBALT)

}  // namespace
}  // namespace discardable_memory
