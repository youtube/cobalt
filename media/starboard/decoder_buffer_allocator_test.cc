// Copyright 2025 The Cobalt Authors. All Rights Reserved.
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

#include "media/starboard/decoder_buffer_allocator.h"

#include <algorithm>
#include <numeric>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "base/check_op.h"
#include "base/features.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/logging.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_split.h"
#include "base/test/metrics/histogram_tester.h"
#include "base/test/scoped_feature_list.h"
#include "base/test/task_environment.h"
#include "base/threading/platform_thread.h"
#include "base/time/time.h"
#include "media/base/demuxer_stream.h"
#include "media/base/media_switches.h"
#include "media/base/starboard/sbmedia_histograms.h"
#include "media/base/test_data_util.h"
#include "testing/gtest/include/gtest/gtest.h"

// TODO: b/369245553 - Cobalt: As of today the tests here are used to experiment
//                     different allocation patterns.  Consider setting a real
//                     limit and fail allocation patterns taking excessive
//                     memory.

namespace media {
namespace {

typedef DecoderBufferAllocator::Handle Handle;
using ::testing::Values;

struct Operation {
  enum class Type { kAllocate, kFree } operation_type;
  std::string handle;
  DemuxerStream::Type buffer_type;
  int size;
};

int StringToInt(std::string_view input) {
  int result;

  CHECK(base::StringToInt(input, &result));

  return result;
}

const std::vector<Operation>& ReadAllocationLogFile(const std::string& name) {
  static std::unordered_map<std::string, std::vector<Operation>>
      name_to_operations_map;
  auto iter = name_to_operations_map.find(name);

  if (iter == name_to_operations_map.end()) {
    LOG(INFO) << "Loading " << name << " ...";

    base::FilePath file_path = GetTestDataFilePath(name);

    std::optional<int64_t> file_size = base::GetFileSize(file_path);
    CHECK(file_size.has_value())
        << "Failed to get file size for '" << name << "'";
    CHECK_GE(file_size.value(), 0);

    std::string buffer;

    buffer.resize(static_cast<size_t>(file_size.value()));
    CHECK_EQ(file_size.value(),
             base::ReadFile(file_path, buffer.data(), file_size.value()))
        << "Failed to read '" << name << "'";

    auto allocations = base::SplitStringUsingSubstr(
        buffer, "\n", base::TRIM_WHITESPACE, base::SPLIT_WANT_NONEMPTY);

    std::vector<Operation> operations;
    std::unordered_set<std::string> handles;
    for (auto&& allocation : allocations) {
      auto tokens = base::SplitStringUsingSubstr(
          allocation, " ", base::TRIM_WHITESPACE, base::SPLIT_WANT_NONEMPTY);
      CHECK_EQ(tokens.size(), 4u);

      const std::string& handle = tokens[1];
      const DemuxerStream::Type buffer_type =
          static_cast<DemuxerStream::Type>(StringToInt(tokens[2]));
      const int size = StringToInt(tokens[3]);

      CHECK(buffer_type == DemuxerStream::UNKNOWN ||
            buffer_type == DemuxerStream::AUDIO ||
            buffer_type == DemuxerStream::VIDEO);

      if (tokens[0] == "allocate") {
        // In the format of "allocate <handle> <buffer_type> <size>"
        CHECK_EQ(handles.count(handle), 0u);

        handles.insert(handle);

        operations.emplace_back(
            Operation{Operation::Type::kAllocate, handle, buffer_type, size});
      } else {
        // In the format of "free <handle> <buffer_type> <size>"
        CHECK_EQ(tokens[0], "free");
        CHECK_EQ(handles.erase(handle), 1u);

        operations.emplace_back(
            Operation{Operation::Type::kFree, handle, buffer_type, size});
      }
    }

    iter =
        name_to_operations_map.insert(std::make_pair(name, operations)).first;
  }

  return iter->second;
}

class DecoderBufferAllocatorTest
    : public ::testing::TestWithParam<std::string> {};

TEST_P(DecoderBufferAllocatorTest, VerifyAndCacheAllocationLogs) {
  ReadAllocationLogFile(GetParam());
}

TEST_P(DecoderBufferAllocatorTest, CapacityUnderLimit) {
  DecoderBufferAllocator allocator;
  std::unordered_map<std::string, Handle> handle_to_handle_map;
  size_t max_allocated = 0, max_capacity = 0;
  base::Time start_time = base::Time::Now();
  base::Time last_allocate_time = start_time;
  int free_operations_since_last_allocate = 0;

  const auto& operations = ReadAllocationLogFile(GetParam());

  for (auto&& operation : operations) {
    if (operation.operation_type == Operation::Type::kAllocate) {
      CHECK_EQ(handle_to_handle_map.count(operation.handle), 0u);

      Handle h = allocator.Allocate(operation.buffer_type, operation.size);

      handle_to_handle_map[operation.handle] = h;
      max_allocated = std::max(max_allocated, allocator.GetAllocatedMemory());
      max_capacity =
          std::max(max_capacity, allocator.GetCurrentMemoryCapacity());
      last_allocate_time = base::Time::Now();
      free_operations_since_last_allocate = 0;
    } else {
      CHECK_EQ(operation.operation_type, Operation::Type::kFree);

      allocator.Free(operation.buffer_type,
                     handle_to_handle_map[operation.handle], operation.size);
      ++free_operations_since_last_allocate;

      CHECK_EQ(handle_to_handle_map.erase(operation.handle), 1u);
    }
  }

  LOG(INFO) << "DecoderBufferAllocator reached max allocated of "
            << max_allocated << ", and max capacity of " << max_capacity;
  LOG(INFO) << "Total " << operations.size()
            << " allocate/free operations take "
            << (base::Time::Now() - start_time).InMicroseconds()
            << " microseconds.";
  // Logging the time since the last allocate operation, as there are often >10k
  // free operations when playback finishes.  Measuring the time spent on tail
  // free operations allows to understand how long this may take when playback
  // finishes.
  LOG(INFO) << "The last " << free_operations_since_last_allocate
            << " free operations take "
            << (base::Time::Now() - last_allocate_time).InMicroseconds()
            << " microseconds.";
}

TEST_P(DecoderBufferAllocatorTest, CapacityByType) {
  struct AllocatorConfig {
    int initial_capacity[3];      // UNKNOWN, AUDIO, VIDEO
    int allocation_increment[3];  // UNKNOWN, AUDIO, VIDEO
  };

  constexpr AllocatorConfig kConfigs[] = {
      {{0, 0, 0}, {4 * 1024 * 1024, 4 * 1024 * 1024, 4 * 1024 * 1024}},
      {{0, 5 * 1024 * 1024, 30 * 1024 * 1024},
       {4 * 1024 * 1024, 1 * 1024 * 1024, 4 * 1024 * 1024}},
  };

  for (size_t i = 0; i < sizeof(kConfigs) / sizeof(*kConfigs); ++i) {
    size_t max_total_allocated = 0;
    size_t max_total_capacity = 0;

    for (auto buffer_type :
         {DemuxerStream::UNKNOWN, DemuxerStream::AUDIO, DemuxerStream::VIDEO}) {
      LOG(INFO) << "Checking allocation for initial capacity "
                << kConfigs[i].initial_capacity[buffer_type]
                << " and allocation increment "
                << kConfigs[i].allocation_increment[buffer_type];

      DecoderBufferAllocator allocator(
          /*is_memory_pool_allocated_on_demand=*/false,
          kConfigs[i].initial_capacity[buffer_type],
          kConfigs[i].allocation_increment[buffer_type]);
      std::unordered_map<std::string, Handle> handle_to_handle_map;
      size_t max_allocated = 0;
      size_t max_capacity = 0;
      const auto& operations = ReadAllocationLogFile(GetParam());

      for (auto&& operation : operations) {
        if (operation.buffer_type != buffer_type) {
          continue;
        }

        if (operation.operation_type == Operation::Type::kAllocate) {
          CHECK_EQ(handle_to_handle_map.count(operation.handle), 0u);

          handle_to_handle_map[operation.handle] =
              allocator.Allocate(operation.buffer_type, operation.size);
          max_allocated =
              std::max(max_allocated, allocator.GetAllocatedMemory());
          max_capacity =
              std::max(max_capacity, allocator.GetCurrentMemoryCapacity());
        } else {
          CHECK_EQ(operation.operation_type, Operation::Type::kFree);

          allocator.Free(operation.buffer_type,
                         handle_to_handle_map[operation.handle],
                         operation.size);
          CHECK_EQ(handle_to_handle_map.erase(operation.handle), 1u);
        }
      }

      LOG(INFO) << "Max allocated for type " << buffer_type << " is "
                << max_allocated << ", and max capacity is " << max_capacity;
      max_total_allocated += max_allocated;
      max_total_capacity += max_capacity;
    }

    LOG(INFO) << "Total max allocated: " << max_total_allocated
              << ", and total max capacity: " << max_total_capacity;
  }
}

INSTANTIATE_TEST_SUITE_P(DecoderBufferAllocatorTests,
                         DecoderBufferAllocatorTest,
                         Values("starboard/allocations_1La4QzGeaaQ.txt",
                                "starboard/allocations_8k.txt",
                                "starboard/allocations_PMwaIrjiz8w.txt"),
                         [](const ::testing::TestParamInfo<std::string>& info) {
                           std::string name = info.param;
                           std::replace(name.begin(), name.end(), '.', '_');
                           std::replace(name.begin(), name.end(), '/', '_');
                           return name;
                         });

TEST(DecoderBufferAllocatorNonParameterizedTest,
     IsBufferPoolAllocateOnDemandMetric) {
  base::HistogramTester histogram_tester;

  {
    DecoderBufferAllocator allocator(
        /*is_memory_pool_allocated_on_demand=*/true, 0, 0);
    histogram_tester.ExpectBucketCount(kIsBufferPoolAllocateOnDemandHistogram,
                                       true, 1);
  }

  {
    DecoderBufferAllocator allocator(
        /*is_memory_pool_allocated_on_demand=*/false, 1024, 1024);
    histogram_tester.ExpectBucketCount(kIsBufferPoolAllocateOnDemandHistogram,
                                       false, 1);
  }
}

TEST(DecoderBufferAllocatorNonParameterizedTest, DisabledViaFeatureFlag) {
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndEnableFeature(
      media::kCobaltDisableDecoderBufferAllocator);

  DecoderBufferAllocator allocator;
  EXPECT_EQ(allocator.GetAllocatedMemory(), 0u);
  EXPECT_EQ(allocator.GetCurrentMemoryCapacity(), 0u);
}

#if BUILDFLAG(IS_COBALT)
TEST(DecoderBufferAllocatorNonParameterizedTest,
     CobaltMseEvictionPerBlockReleaseOffMatchesStock) {
  constexpr int kSlabSize = 256 * 1024;
  constexpr size_t kAllocSize = 200 * 1024;

  // Feature off: capacity ratchets and stays at peak during active playback.
  DecoderBufferAllocator allocator(/*is_memory_pool_allocated_on_demand=*/false,
                                   kSlabSize, kSlabSize);
  Handle h0 = allocator.Allocate(DemuxerStream::VIDEO, kAllocSize);
  Handle h1 = allocator.Allocate(DemuxerStream::VIDEO, kAllocSize);
  Handle h2 = allocator.Allocate(DemuxerStream::VIDEO, kAllocSize);
  Handle h3 = allocator.Allocate(DemuxerStream::VIDEO, kAllocSize);
  EXPECT_EQ(allocator.GetCurrentMemoryCapacity(),
            static_cast<size_t>(4 * kSlabSize));

  allocator.Free(DemuxerStream::VIDEO, h1, kAllocSize);
  allocator.Free(DemuxerStream::VIDEO, h2, kAllocSize);
  allocator.Free(DemuxerStream::VIDEO, h3, kAllocSize);
  EXPECT_EQ(allocator.GetCurrentMemoryCapacity(),
            static_cast<size_t>(4 * kSlabSize));

  allocator.Free(DemuxerStream::VIDEO, h0, kAllocSize);
}

TEST(DecoderBufferAllocatorNonParameterizedTest,
     CobaltMseEvictionPerBlockReleaseShrinksCapacityDuringPlayback) {
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndEnableFeatureWithParameters(
      base::features::kCobaltMseEviction,
      {{"CobaltMseEviction:initial_capacity_mb", "-1"},
       {"CobaltMseEviction:release_retain_blocks", "1"},
       {"CobaltMseEviction:release_grace_ms", "0"}});

  constexpr int kSlabSize = 256 * 1024;
  constexpr size_t kAllocSize = 200 * 1024;

  DecoderBufferAllocator allocator(/*is_memory_pool_allocated_on_demand=*/false,
                                   kSlabSize, kSlabSize);
  Handle h0 = allocator.Allocate(DemuxerStream::VIDEO, kAllocSize);
  Handle h1 = allocator.Allocate(DemuxerStream::VIDEO, kAllocSize);
  Handle h2 = allocator.Allocate(DemuxerStream::VIDEO, kAllocSize);
  Handle h3 = allocator.Allocate(DemuxerStream::VIDEO, kAllocSize);
  EXPECT_EQ(allocator.GetCurrentMemoryCapacity(),
            static_cast<size_t>(4 * kSlabSize));

  // Emptying 3 slabs while h0 stays live retains 1 empty slab and releases 2.
  allocator.Free(DemuxerStream::VIDEO, h1, kAllocSize);
  allocator.Free(DemuxerStream::VIDEO, h2, kAllocSize);
  allocator.Free(DemuxerStream::VIDEO, h3, kAllocSize);
  EXPECT_EQ(allocator.GetCurrentMemoryCapacity(),
            static_cast<size_t>(2 * kSlabSize));

  // Draining to zero retains 1 empty slab.
  allocator.Free(DemuxerStream::VIDEO, h0, kAllocSize);
  EXPECT_EQ(allocator.GetCurrentMemoryCapacity(),
            static_cast<size_t>(1 * kSlabSize));
}

TEST(DecoderBufferAllocatorNonParameterizedTest,
     CobaltMseEvictionPerBlockReleaseGraceDelaysReleaseWithoutTaskEnv) {
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndEnableFeatureWithParameters(
      base::features::kCobaltMseEviction,
      {{"CobaltMseEviction:initial_capacity_mb", "-1"},
       {"CobaltMseEviction:release_retain_blocks", "1"},
       {"CobaltMseEviction:release_grace_ms", "60000"}});

  constexpr int kSlabSize = 256 * 1024;
  constexpr size_t kAllocSize = 200 * 1024;

  // Works safely without ThreadPoolInstance and keeps staged slabs committed
  // for zero-fault reuse while within the grace window.
  DecoderBufferAllocator allocator(/*is_memory_pool_allocated_on_demand=*/false,
                                   kSlabSize, kSlabSize);
  Handle h0 = allocator.Allocate(DemuxerStream::VIDEO, kAllocSize);
  Handle h1 = allocator.Allocate(DemuxerStream::VIDEO, kAllocSize);
  Handle h2 = allocator.Allocate(DemuxerStream::VIDEO, kAllocSize);
  Handle h3 = allocator.Allocate(DemuxerStream::VIDEO, kAllocSize);
  EXPECT_EQ(allocator.GetCurrentMemoryCapacity(),
            static_cast<size_t>(4 * kSlabSize));

  allocator.Free(DemuxerStream::VIDEO, h1, kAllocSize);
  allocator.Free(DemuxerStream::VIDEO, h2, kAllocSize);
  allocator.Free(DemuxerStream::VIDEO, h3, kAllocSize);

  // Re-allocating within the grace window reuses staged slabs without growing.
  Handle r1 = allocator.Allocate(DemuxerStream::VIDEO, kAllocSize);
  Handle r2 = allocator.Allocate(DemuxerStream::VIDEO, kAllocSize);
  EXPECT_EQ(allocator.GetCurrentMemoryCapacity(),
            static_cast<size_t>(4 * kSlabSize));

  allocator.Free(DemuxerStream::VIDEO, r2, kAllocSize);
  allocator.Free(DemuxerStream::VIDEO, r1, kAllocSize);
  allocator.Free(DemuxerStream::VIDEO, h0, kAllocSize);
}

TEST(DecoderBufferAllocatorNonParameterizedTest,
     CobaltMseEvictionPerBlockReleasePeriodicTaskReleasesAfterGrace) {
  base::test::TaskEnvironment task_environment(
      base::test::TaskEnvironment::TimeSource::MOCK_TIME);
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndEnableFeatureWithParameters(
      base::features::kCobaltMseEviction,
      {{"CobaltMseEviction:initial_capacity_mb", "-1"},
       {"CobaltMseEviction:release_retain_blocks", "1"},
       {"CobaltMseEviction:release_grace_ms", "1"}});

  constexpr int kSlabSize = 256 * 1024;
  constexpr size_t kAllocSize = 200 * 1024;

  DecoderBufferAllocator allocator(/*is_memory_pool_allocated_on_demand=*/false,
                                   kSlabSize, kSlabSize);
  Handle h0 = allocator.Allocate(DemuxerStream::VIDEO, kAllocSize);
  Handle h1 = allocator.Allocate(DemuxerStream::VIDEO, kAllocSize);
  Handle h2 = allocator.Allocate(DemuxerStream::VIDEO, kAllocSize);
  Handle h3 = allocator.Allocate(DemuxerStream::VIDEO, kAllocSize);
  EXPECT_EQ(allocator.GetCurrentMemoryCapacity(),
            static_cast<size_t>(4 * kSlabSize));

  // Free 3 slabs while h0 stays live; without subsequent Allocate() calls,
  // the 5s periodic task flushes pending frees, stages excess slabs, and
  // releases them after the grace window elapses.
  allocator.Free(DemuxerStream::VIDEO, h1, kAllocSize);
  allocator.Free(DemuxerStream::VIDEO, h2, kAllocSize);
  allocator.Free(DemuxerStream::VIDEO, h3, kAllocSize);
  EXPECT_EQ(allocator.GetCurrentMemoryCapacity(),
            static_cast<size_t>(4 * kSlabSize));

  // First periodic tick flushes deferred frees and stages slabs 2 & 3.
  task_environment.FastForwardBy(base::Seconds(5));
  // Ensure the real monotonic clock advances past the 1ms grace delay.
  base::PlatformThread::Sleep(base::Milliseconds(5));
  // Second periodic tick releases expired staged slabs 2 & 3 off-thread.
  task_environment.FastForwardBy(base::Seconds(5));
  EXPECT_EQ(allocator.GetCurrentMemoryCapacity(),
            static_cast<size_t>(2 * kSlabSize));

  allocator.Free(DemuxerStream::VIDEO, h0, kAllocSize);
}

TEST(DecoderBufferAllocatorNonParameterizedTest,
     CobaltMseEvictionInitialCapacityMbOverride) {
  constexpr int kPlatformInitialCapacity = 21 * 1024 * 1024;
  constexpr int kAllocationUnit = 1 * 1024 * 1024;

  // 1. Feature off: keeps platform initial capacity (21 MiB on RDK).
  {
    DecoderBufferAllocator allocator(
        /*is_memory_pool_allocated_on_demand=*/false, kPlatformInitialCapacity,
        kAllocationUnit);
    EXPECT_EQ(allocator.GetCurrentMemoryCapacity(),
              static_cast<size_t>(kPlatformInitialCapacity));
  }

  // 2. initial_capacity_mb = 0 without per-block release (retain_blocks < 0):
  //    starts at 0 and grows purely in 1 MiB allocation_unit slabs.
  {
    base::test::ScopedFeatureList scoped_feature_list;
    scoped_feature_list.InitAndEnableFeatureWithParameters(
        base::features::kCobaltMseEviction,
        {{"CobaltMseEviction:initial_capacity_mb", "0"},
         {"CobaltMseEviction:release_retain_blocks", "-1"}});

    DecoderBufferAllocator allocator(
        /*is_memory_pool_allocated_on_demand=*/false, kPlatformInitialCapacity,
        kAllocationUnit);
    EXPECT_EQ(allocator.GetCurrentMemoryCapacity(), 0u);

    Handle h0 = allocator.Allocate(DemuxerStream::VIDEO, 200 * 1024);
    EXPECT_EQ(allocator.GetCurrentMemoryCapacity(),
              static_cast<size_t>(1 * kAllocationUnit));

    Handle h1 = allocator.Allocate(DemuxerStream::VIDEO, 900 * 1024);
    EXPECT_EQ(allocator.GetCurrentMemoryCapacity(),
              static_cast<size_t>(2 * kAllocationUnit));

    allocator.Free(DemuxerStream::VIDEO, h1, 900 * 1024);
    allocator.Free(DemuxerStream::VIDEO, h0, 200 * 1024);
  }

  // 3. initial_capacity_mb = 0 with per-block release (retain_blocks = 1):
  //    grows and shrinks in 1 MiB slabs without pinning a 21 MiB base block.
  {
    base::test::ScopedFeatureList scoped_feature_list;
    scoped_feature_list.InitAndEnableFeatureWithParameters(
        base::features::kCobaltMseEviction,
        {{"CobaltMseEviction:initial_capacity_mb", "0"},
         {"CobaltMseEviction:release_retain_blocks", "1"},
         {"CobaltMseEviction:release_grace_ms", "0"}});

    DecoderBufferAllocator allocator(
        /*is_memory_pool_allocated_on_demand=*/false, kPlatformInitialCapacity,
        kAllocationUnit);
    EXPECT_EQ(allocator.GetCurrentMemoryCapacity(), 0u);

    constexpr size_t kAllocSize = 800 * 1024;
    Handle h0 = allocator.Allocate(DemuxerStream::VIDEO, kAllocSize);
    Handle h1 = allocator.Allocate(DemuxerStream::VIDEO, kAllocSize);
    Handle h2 = allocator.Allocate(DemuxerStream::VIDEO, kAllocSize);
    EXPECT_EQ(allocator.GetCurrentMemoryCapacity(),
              static_cast<size_t>(3 * kAllocationUnit));

    allocator.Free(DemuxerStream::VIDEO, h1, kAllocSize);
    allocator.Free(DemuxerStream::VIDEO, h2, kAllocSize);
    EXPECT_EQ(allocator.GetCurrentMemoryCapacity(),
              static_cast<size_t>(2 * kAllocationUnit));

    allocator.Free(DemuxerStream::VIDEO, h0, kAllocSize);
    EXPECT_EQ(allocator.GetCurrentMemoryCapacity(),
              static_cast<size_t>(1 * kAllocationUnit));
  }

  // 4. Positive initial_capacity_mb = 2 overrides 21 MiB down to 2 MiB.
  {
    base::test::ScopedFeatureList scoped_feature_list;
    scoped_feature_list.InitAndEnableFeatureWithParameters(
        base::features::kCobaltMseEviction,
        {{"CobaltMseEviction:initial_capacity_mb", "2"},
         {"CobaltMseEviction:release_retain_blocks", "-1"}});

    DecoderBufferAllocator allocator(
        /*is_memory_pool_allocated_on_demand=*/false, kPlatformInitialCapacity,
        kAllocationUnit);
    EXPECT_EQ(allocator.GetCurrentMemoryCapacity(),
              static_cast<size_t>(2 * kAllocationUnit));
  }
}

TEST(DecoderBufferAllocatorNonParameterizedTest,
     CobaltMseEvictionBareEnableActivatesRecommendedPoolDefaults) {
  constexpr int kPlatformInitialCapacity = 21 * 1024 * 1024;
  constexpr int kAllocationUnit = 1 * 1024 * 1024;
  constexpr size_t kAllocSize = 800 * 1024;

  // 1. Bare enable (zero params): initial_capacity_mb=0 overrides 21 MiB down
  //    to 0, grows in 1 MiB slabs, and release_grace_ms=5000 keeps freed slabs
  //    warm inside the grace window.
  {
    base::test::ScopedFeatureList scoped_feature_list;
    scoped_feature_list.InitAndEnableFeature(
        base::features::kCobaltMseEviction);

    DecoderBufferAllocator allocator(
        /*is_memory_pool_allocated_on_demand=*/false, kPlatformInitialCapacity,
        kAllocationUnit);
    EXPECT_EQ(allocator.GetCurrentMemoryCapacity(), 0u);

    Handle h0 = allocator.Allocate(DemuxerStream::VIDEO, kAllocSize);
    Handle h1 = allocator.Allocate(DemuxerStream::VIDEO, kAllocSize);
    Handle h2 = allocator.Allocate(DemuxerStream::VIDEO, kAllocSize);
    Handle h3 = allocator.Allocate(DemuxerStream::VIDEO, kAllocSize);
    EXPECT_EQ(allocator.GetCurrentMemoryCapacity(),
              static_cast<size_t>(4 * kAllocationUnit));

    allocator.Free(DemuxerStream::VIDEO, h1, kAllocSize);
    allocator.Free(DemuxerStream::VIDEO, h2, kAllocSize);
    allocator.Free(DemuxerStream::VIDEO, h3, kAllocSize);
    // Still within the default 5000 ms grace window -> stays warm.
    EXPECT_EQ(allocator.GetCurrentMemoryCapacity(),
              static_cast<size_t>(4 * kAllocationUnit));

    allocator.Free(DemuxerStream::VIDEO, h0, kAllocSize);
  }

  // 2. Default release_retain_blocks=2 and initial_capacity_mb=0 (only
  //    shortening grace to 0ms for deterministic immediate release): emptying 4
  //    of 5 slabs retains 2 empty slabs + 1 live slab = 3 MiB.
  {
    base::test::ScopedFeatureList scoped_feature_list;
    scoped_feature_list.InitAndEnableFeatureWithParameters(
        base::features::kCobaltMseEviction,
        {{"CobaltMseEviction:release_grace_ms", "0"}});

    DecoderBufferAllocator allocator(
        /*is_memory_pool_allocated_on_demand=*/false, kPlatformInitialCapacity,
        kAllocationUnit);
    EXPECT_EQ(allocator.GetCurrentMemoryCapacity(), 0u);

    Handle h0 = allocator.Allocate(DemuxerStream::VIDEO, kAllocSize);
    Handle h1 = allocator.Allocate(DemuxerStream::VIDEO, kAllocSize);
    Handle h2 = allocator.Allocate(DemuxerStream::VIDEO, kAllocSize);
    Handle h3 = allocator.Allocate(DemuxerStream::VIDEO, kAllocSize);
    Handle h4 = allocator.Allocate(DemuxerStream::VIDEO, kAllocSize);
    EXPECT_EQ(allocator.GetCurrentMemoryCapacity(),
              static_cast<size_t>(5 * kAllocationUnit));

    allocator.Free(DemuxerStream::VIDEO, h1, kAllocSize);
    allocator.Free(DemuxerStream::VIDEO, h2, kAllocSize);
    allocator.Free(DemuxerStream::VIDEO, h3, kAllocSize);
    allocator.Free(DemuxerStream::VIDEO, h4, kAllocSize);
    EXPECT_EQ(allocator.GetCurrentMemoryCapacity(),
              static_cast<size_t>(3 * kAllocationUnit));

    allocator.Free(DemuxerStream::VIDEO, h0, kAllocSize);
    EXPECT_EQ(allocator.GetCurrentMemoryCapacity(),
              static_cast<size_t>(2 * kAllocationUnit));
  }
}
#endif  // BUILDFLAG(IS_COBALT)

}  // namespace
}  // namespace media
