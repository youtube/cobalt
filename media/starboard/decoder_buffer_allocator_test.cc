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
#include <memory>
#include <numeric>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "base/check_op.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/functional/bind.h"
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
#include "media/starboard/bidirectional_fit_decoder_buffer_allocator_strategy.h"
#include "starboard/common/embedded_metadata_reuse_allocator_base.h"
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

TEST(DecoderBufferAllocatorNonParameterizedTest,
     BufferAllocationUnitMetricRecordsZero) {
  base::HistogramTester histogram_tester;
  DecoderBufferAllocator allocator(
      /*is_memory_pool_allocated_on_demand=*/true, /*initial_capacity=*/0,
      /*allocation_unit=*/0);
  histogram_tester.ExpectUniqueSample(kBufferAllocationUnitHistogram,
                                      /*sample=*/0,
                                      /*expected_bucket_count=*/1);
}

TEST(DecoderBufferAllocatorNonParameterizedTest,
     BufferAllocationUnitMetricClampsSubMiBToOneMiB) {
  base::HistogramTester histogram_tester;
  DecoderBufferAllocator allocator(
      /*is_memory_pool_allocated_on_demand=*/true, /*initial_capacity=*/0,
      /*allocation_unit=*/512 * 1024);
  histogram_tester.ExpectUniqueSample(kBufferAllocationUnitHistogram,
                                      /*sample=*/1,
                                      /*expected_bucket_count=*/1);
}

TEST(DecoderBufferAllocatorNonParameterizedTest,
     BufferAllocationUnitMetricRecordsOneMiB) {
  base::HistogramTester histogram_tester;
  DecoderBufferAllocator allocator(
      /*is_memory_pool_allocated_on_demand=*/true, /*initial_capacity=*/0,
      /*allocation_unit=*/1 * 1024 * 1024);
  histogram_tester.ExpectUniqueSample(kBufferAllocationUnitHistogram,
                                      /*sample=*/1,
                                      /*expected_bucket_count=*/1);
}

TEST(DecoderBufferAllocatorNonParameterizedTest,
     BufferAllocationUnitMetricRecordsFourMiB) {
  base::HistogramTester histogram_tester;
  DecoderBufferAllocator allocator(
      /*is_memory_pool_allocated_on_demand=*/true, /*initial_capacity=*/0,
      /*allocation_unit=*/4 * 1024 * 1024);
  histogram_tester.ExpectUniqueSample(kBufferAllocationUnitHistogram,
                                      /*sample=*/4,
                                      /*expected_bucket_count=*/1);
}

TEST(DecoderBufferAllocatorNonParameterizedTest,
     BufferAllocationUnitMetricRecordsThirtyTwoMiB) {
  base::HistogramTester histogram_tester;
  DecoderBufferAllocator allocator(
      /*is_memory_pool_allocated_on_demand=*/true, /*initial_capacity=*/0,
      /*allocation_unit=*/32 * 1024 * 1024);
  histogram_tester.ExpectUniqueSample(kBufferAllocationUnitHistogram,
                                      /*sample=*/32,
                                      /*expected_bucket_count=*/1);
}

TEST(DecoderBufferAllocatorNonParameterizedTest,
     BufferAllocationUnitMetricRecordsOverflowBucket) {
  base::HistogramTester histogram_tester;
  DecoderBufferAllocator allocator(
      /*is_memory_pool_allocated_on_demand=*/true, /*initial_capacity=*/0,
      /*allocation_unit=*/64 * 1024 * 1024);
  histogram_tester.ExpectUniqueSample(kBufferAllocationUnitHistogram,
                                      /*sample=*/33,
                                      /*expected_bucket_count=*/1);
}

TEST(DecoderBufferAllocatorNonParameterizedTest,
     BufferAllocationUnitMetricNotRecordedWhenDisabled) {
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndEnableFeature(
      media::kCobaltDisableDecoderBufferAllocator);

  base::HistogramTester histogram_tester;
  DecoderBufferAllocator allocator(
      /*is_memory_pool_allocated_on_demand=*/true, /*initial_capacity=*/0,
      /*allocation_unit=*/4 * 1024 * 1024);
  histogram_tester.ExpectTotalCount(kBufferAllocationUnitHistogram,
                                    /*expected_count=*/0);
}

TEST(DecoderBufferAllocatorNonParameterizedTest,
     InitialBufferCapacityMetricRecordsZero) {
  base::HistogramTester histogram_tester;
  DecoderBufferAllocator allocator(
      /*is_memory_pool_allocated_on_demand=*/true, /*initial_capacity=*/0,
      /*allocation_unit=*/0);
  histogram_tester.ExpectUniqueSample(kInitialBufferCapacityHistogram,
                                      /*sample=*/0,
                                      /*expected_bucket_count=*/1);
}

TEST(DecoderBufferAllocatorNonParameterizedTest,
     InitialBufferCapacityMetricClampsSubMiBToOneMiB) {
  base::HistogramTester histogram_tester;
  DecoderBufferAllocator allocator(
      /*is_memory_pool_allocated_on_demand=*/true,
      /*initial_capacity=*/512 * 1024, /*allocation_unit=*/0);
  histogram_tester.ExpectUniqueSample(kInitialBufferCapacityHistogram,
                                      /*sample=*/1,
                                      /*expected_bucket_count=*/1);
}

TEST(DecoderBufferAllocatorNonParameterizedTest,
     InitialBufferCapacityMetricTruncatesNonIntegerMiB) {
  base::HistogramTester histogram_tester;
  DecoderBufferAllocator allocator(
      /*is_memory_pool_allocated_on_demand=*/true,
      /*initial_capacity=*/2 * 1024 * 1024 + 512 * 1024,
      /*allocation_unit=*/0);
  histogram_tester.ExpectUniqueSample(kInitialBufferCapacityHistogram,
                                      /*sample=*/2,
                                      /*expected_bucket_count=*/1);
}

TEST(DecoderBufferAllocatorNonParameterizedTest,
     InitialBufferCapacityMetricRecordsFourMiB) {
  base::HistogramTester histogram_tester;
  DecoderBufferAllocator allocator(
      /*is_memory_pool_allocated_on_demand=*/true,
      /*initial_capacity=*/4 * 1024 * 1024, /*allocation_unit=*/0);
  histogram_tester.ExpectUniqueSample(kInitialBufferCapacityHistogram,
                                      /*sample=*/4,
                                      /*expected_bucket_count=*/1);
}

TEST(DecoderBufferAllocatorNonParameterizedTest,
     InitialBufferCapacityMetricRecordsTwentyOneMiB) {
  base::HistogramTester histogram_tester;
  DecoderBufferAllocator allocator(
      /*is_memory_pool_allocated_on_demand=*/true,
      /*initial_capacity=*/21 * 1024 * 1024, /*allocation_unit=*/0);
  histogram_tester.ExpectUniqueSample(kInitialBufferCapacityHistogram,
                                      /*sample=*/21,
                                      /*expected_bucket_count=*/1);
}

TEST(DecoderBufferAllocatorNonParameterizedTest,
     InitialBufferCapacityMetricRecordsExactLargeMiB) {
  base::HistogramTester histogram_tester;
  DecoderBufferAllocator allocator(
      /*is_memory_pool_allocated_on_demand=*/true,
      /*initial_capacity=*/150 * 1024 * 1024, /*allocation_unit=*/0);
  histogram_tester.ExpectUniqueSample(kInitialBufferCapacityHistogram,
                                      /*sample=*/150,
                                      /*expected_bucket_count=*/1);
}

TEST(DecoderBufferAllocatorNonParameterizedTest,
     InitialBufferCapacityMetricNotRecordedWhenDisabled) {
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndEnableFeature(
      media::kCobaltDisableDecoderBufferAllocator);

  base::HistogramTester histogram_tester;
  DecoderBufferAllocator allocator(
      /*is_memory_pool_allocated_on_demand=*/true,
      /*initial_capacity=*/4 * 1024 * 1024, /*allocation_unit=*/0);
  histogram_tester.ExpectTotalCount(kInitialBufferCapacityHistogram,
                                    /*expected_count=*/0);
}

TEST(DecoderBufferAllocatorNonParameterizedTest,
     CobaltMediaPoolBlockReleaseOffAndMseEvictionAloneKeepStockPool) {
  constexpr int kPlatformInitialCapacity = 21 * 1024 * 1024;
  constexpr int kAllocationUnit = 1 * 1024 * 1024;
  constexpr size_t kAllocSize = 800 * 1024;

  // 1. Both features off: capacity starts at platform initial capacity and
  //    ratchets at peak during active playback.
  {
    DecoderBufferAllocator allocator(
        /*is_memory_pool_allocated_on_demand=*/true, kPlatformInitialCapacity,
        kAllocationUnit);
    Handle h0 = allocator.Allocate(DemuxerStream::VIDEO, kAllocSize);
    EXPECT_EQ(allocator.GetCurrentMemoryCapacity(),
              static_cast<size_t>(kPlatformInitialCapacity));
    allocator.Free(DemuxerStream::VIDEO, h0, kAllocSize);
  }

  // 2. Enabling kCobaltMseEviction alone (without kCobaltMediaPoolBlockRelease)
  //    must leave platform initial_capacity_ and stock pool ratcheting
  //    completely untouched.
  {
    base::test::ScopedFeatureList scoped_feature_list;
    scoped_feature_list.InitWithFeatures({media::kCobaltMseEviction},
                                         {media::kCobaltMediaPoolBlockRelease});

    DecoderBufferAllocator allocator(
        /*is_memory_pool_allocated_on_demand=*/true, kPlatformInitialCapacity,
        kAllocationUnit);
    Handle h0 = allocator.Allocate(DemuxerStream::VIDEO, kAllocSize);
    EXPECT_EQ(allocator.GetCurrentMemoryCapacity(),
              static_cast<size_t>(kPlatformInitialCapacity));
    allocator.Free(DemuxerStream::VIDEO, h0, kAllocSize);
  }
}

TEST(DecoderBufferAllocatorNonParameterizedTest,
     CobaltMediaPoolBlockReleaseByteSizedRetainAcrossUnits) {
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndEnableFeature(media::kCobaltMediaPoolBlockRelease);

  // 8 MiB warm retain target across 1 MiB, 4 MiB, and 16 MiB allocation units:
  //   1 MiB unit -> ceil(8 / 1) = 8 empty blocks retained (+ 1 live = 9 MiB)
  //   4 MiB unit -> ceil(8 / 4) = 2 empty blocks retained (+ 1 live = 12 MiB)
  //  16 MiB unit -> max(1, ceil(8 / 16)) = 1 empty block (+ 1 live = 32 MiB)
  struct Case {
    int unit_mb;
    size_t alloc_count;
    size_t expected_retain_blocks;
  };
  constexpr Case kCases[] = {
      {.unit_mb = 1, .alloc_count = 11, .expected_retain_blocks = 8},
      {.unit_mb = 4, .alloc_count = 5, .expected_retain_blocks = 2},
      {.unit_mb = 16, .alloc_count = 4, .expected_retain_blocks = 1},
  };

  for (const auto& c : kCases) {
    SCOPED_TRACE(c.unit_mb);
    const int unit = c.unit_mb * 1024 * 1024;
    const size_t alloc_size = static_cast<size_t>(unit) * 3 / 4;

    DecoderBufferAllocator allocator(
        /*is_memory_pool_allocated_on_demand=*/true,
        /*initial_capacity=*/21 * 1024 * 1024, unit);
    allocator.SetPerBlockReleaseGraceForTesting(base::TimeDelta());
    EXPECT_EQ(allocator.GetCurrentMemoryCapacity(), 0u);

    std::vector<Handle> handles;
    for (size_t i = 0; i < c.alloc_count; ++i) {
      handles.push_back(allocator.Allocate(DemuxerStream::VIDEO, alloc_size));
    }
    EXPECT_EQ(allocator.GetCurrentMemoryCapacity(),
              c.alloc_count * static_cast<size_t>(unit));

    // Keep handles[0] live while freeing all other slabs.
    for (size_t i = 1; i < handles.size(); ++i) {
      allocator.Free(DemuxerStream::VIDEO, handles[i], alloc_size);
    }
    EXPECT_EQ(allocator.GetCurrentMemoryCapacity(),
              (c.expected_retain_blocks + 1) * static_cast<size_t>(unit));

    // Freeing the final live handle drains the on-demand pool to 0.
    allocator.Free(DemuxerStream::VIDEO, handles[0], alloc_size);
    EXPECT_EQ(allocator.GetCurrentMemoryCapacity(), 0u);
  }
}

TEST(DecoderBufferAllocatorNonParameterizedTest,
     CobaltMediaPoolBlockReleaseGraceDelaysAndPeriodicTaskReleases) {
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndEnableFeature(media::kCobaltMediaPoolBlockRelease);

  constexpr int kPlatformInitialCapacity = 21 * 1024 * 1024;
  constexpr int kAllocationUnit = 4 * 1024 * 1024;  // retain_blocks = 2
  constexpr size_t kAllocSize = 3 * 1024 * 1024;

  // 1. Default 5 s grace without ThreadPoolInstance: starts at 0 capacity,
  //    grows in 4 MiB slabs, keeps freed slabs warm within the grace window.
  {
    DecoderBufferAllocator allocator(
        /*is_memory_pool_allocated_on_demand=*/true, kPlatformInitialCapacity,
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
    // Re-allocating within the 5 s grace window reuses warm slabs.
    Handle r1 = allocator.Allocate(DemuxerStream::VIDEO, kAllocSize);
    EXPECT_EQ(allocator.GetCurrentMemoryCapacity(),
              static_cast<size_t>(5 * kAllocationUnit));

    allocator.Free(DemuxerStream::VIDEO, r1, kAllocSize);
    allocator.Free(DemuxerStream::VIDEO, h0, kAllocSize);
  }

  // 2. Periodic task flushes deferred frees and releases expired staged slabs
  //    off-thread once the grace window elapses (retaining 2 warm + 1 live).
  {
    base::test::TaskEnvironment task_environment(
        base::test::TaskEnvironment::TimeSource::MOCK_TIME);
    DecoderBufferAllocator allocator(
        /*is_memory_pool_allocated_on_demand=*/true, kPlatformInitialCapacity,
        kAllocationUnit);
    allocator.SetPerBlockReleaseGraceForTesting(base::Milliseconds(1));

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
              static_cast<size_t>(5 * kAllocationUnit));

    task_environment.FastForwardBy(base::Seconds(5));
    base::PlatformThread::Sleep(base::Milliseconds(5));
    task_environment.FastForwardBy(base::Seconds(5));
    EXPECT_EQ(allocator.GetCurrentMemoryCapacity(),
              static_cast<size_t>(3 * kAllocationUnit));

    allocator.Free(DemuxerStream::VIDEO, h0, kAllocSize);
  }
}

TEST(DecoderBufferAllocatorNonParameterizedTest,
     CobaltMediaPoolBlockReleaseGuardsAndPrecedence) {
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndEnableFeature(media::kCobaltMediaPoolBlockRelease);

  constexpr int kPlatformInitialCapacity = 16 * 1024 * 1024;
  constexpr int kAllocationUnit = 4 * 1024 * 1024;
  constexpr size_t kAllocSize = 3 * 1024 * 1024;

  // 1. Skipped when platform pool is NOT allocated on demand (respects OEM
  //    anti-fragmentation contract, e.g. Android TV): keeps platform initial
  //    capacity and stock ratcheting.
  {
    DecoderBufferAllocator allocator(
        /*is_memory_pool_allocated_on_demand=*/false, kPlatformInitialCapacity,
        kAllocationUnit);
    EXPECT_EQ(allocator.GetCurrentMemoryCapacity(),
              static_cast<size_t>(kPlatformInitialCapacity));

    Handle h0 = allocator.Allocate(DemuxerStream::VIDEO, kAllocSize);
    Handle h1 = allocator.Allocate(DemuxerStream::VIDEO, kAllocSize);
    Handle h2 = allocator.Allocate(DemuxerStream::VIDEO, kAllocSize);
    Handle h3 = allocator.Allocate(DemuxerStream::VIDEO, kAllocSize);
    Handle h4 = allocator.Allocate(DemuxerStream::VIDEO, kAllocSize);
    Handle h5 = allocator.Allocate(DemuxerStream::VIDEO, kAllocSize);
    const size_t peak = allocator.GetCurrentMemoryCapacity();
    EXPECT_GT(peak, static_cast<size_t>(kPlatformInitialCapacity));

    allocator.Free(DemuxerStream::VIDEO, h1, kAllocSize);
    allocator.Free(DemuxerStream::VIDEO, h2, kAllocSize);
    allocator.Free(DemuxerStream::VIDEO, h3, kAllocSize);
    allocator.Free(DemuxerStream::VIDEO, h4, kAllocSize);
    allocator.Free(DemuxerStream::VIDEO, h5, kAllocSize);
    // Stock allocator never shrinks capacity during playback.
    EXPECT_EQ(allocator.GetCurrentMemoryCapacity(), peak);

    allocator.Free(DemuxerStream::VIDEO, h0, kAllocSize);
  }

  // 2. Skipped when allocation_unit == 0: falls back to stock strategy with
  //    platform initial capacity instead of page-aligning individual buffers.
  {
    DecoderBufferAllocator allocator(
        /*is_memory_pool_allocated_on_demand=*/true, kPlatformInitialCapacity,
        /*allocation_unit=*/0);
    Handle h0 = allocator.Allocate(DemuxerStream::VIDEO, 256 * 1024);
    EXPECT_EQ(allocator.GetCurrentMemoryCapacity(),
              static_cast<size_t>(kPlatformInitialCapacity));
    allocator.Free(DemuxerStream::VIDEO, h0, 256 * 1024);
  }

  // 3. H5VCC experimental strategy (V3) takes precedence over
  //    kCobaltMediaPoolBlockRelease.
  {
    DecoderBufferAllocator allocator(
        /*is_memory_pool_allocated_on_demand=*/true, kPlatformInitialCapacity,
        kAllocationUnit);
    bool custom_strategy_called = false;
    allocator.UpdateAllocatorStrategy(base::BindRepeating(
        [](bool* called, int initial_capacity, int allocation_unit)
            -> std::unique_ptr<DecoderBufferAllocator::Strategy> {
          *called = true;
          return std::make_unique<
              BidirectionalFitDecoderBufferAllocatorStrategy<
                  starboard::EmbeddedMetadataReuseAllocatorBase>>(
              initial_capacity, allocation_unit);
        },
        &custom_strategy_called));
    Handle h0 = allocator.Allocate(DemuxerStream::VIDEO, kAllocSize);
    EXPECT_TRUE(custom_strategy_called);
    EXPECT_EQ(allocator.GetCurrentMemoryCapacity(),
              static_cast<size_t>(kPlatformInitialCapacity));
    allocator.Free(DemuxerStream::VIDEO, h0, kAllocSize);
  }

  // 4. kCobaltMediaPoolBlockRelease takes precedence over
  //    kCobaltDecoderBufferDecommitOnMemoryPressure when the pool is allocated
  //    on demand, and falls through cleanly to decommit-on-pressure otherwise.
  {
    scoped_feature_list.Reset();
    scoped_feature_list.InitWithFeatures(
        {media::kCobaltMediaPoolBlockRelease,
         media::kCobaltDecoderBufferDecommitOnMemoryPressure},
        {});

    // On-demand: kCobaltMediaPoolBlockRelease wins (initial_capacity = 0,
    // releases empty blocks down to retain_blocks + 1 = 3).
    DecoderBufferAllocator on_demand_allocator(
        /*is_memory_pool_allocated_on_demand=*/true, kPlatformInitialCapacity,
        kAllocationUnit);
    on_demand_allocator.SetPerBlockReleaseGraceForTesting(base::TimeDelta());
    EXPECT_EQ(on_demand_allocator.GetCurrentMemoryCapacity(), 0u);
    Handle h0 = on_demand_allocator.Allocate(DemuxerStream::VIDEO, kAllocSize);
    Handle h1 = on_demand_allocator.Allocate(DemuxerStream::VIDEO, kAllocSize);
    Handle h2 = on_demand_allocator.Allocate(DemuxerStream::VIDEO, kAllocSize);
    Handle h3 = on_demand_allocator.Allocate(DemuxerStream::VIDEO, kAllocSize);
    Handle h4 = on_demand_allocator.Allocate(DemuxerStream::VIDEO, kAllocSize);
    EXPECT_EQ(on_demand_allocator.GetCurrentMemoryCapacity(),
              static_cast<size_t>(5 * kAllocationUnit));
    on_demand_allocator.Free(DemuxerStream::VIDEO, h1, kAllocSize);
    on_demand_allocator.Free(DemuxerStream::VIDEO, h2, kAllocSize);
    on_demand_allocator.Free(DemuxerStream::VIDEO, h3, kAllocSize);
    on_demand_allocator.Free(DemuxerStream::VIDEO, h4, kAllocSize);
    EXPECT_EQ(on_demand_allocator.GetCurrentMemoryCapacity(),
              static_cast<size_t>(3 * kAllocationUnit));
    on_demand_allocator.Free(DemuxerStream::VIDEO, h0, kAllocSize);

    // Pre-allocated (!on_demand): kCobaltMediaPoolBlockRelease is skipped and
    // falls through to kCobaltDecoderBufferDecommitOnMemoryPressure keeping
    // platform initial_capacity.
    DecoderBufferAllocator prealloc_allocator(
        /*is_memory_pool_allocated_on_demand=*/false, kPlatformInitialCapacity,
        kAllocationUnit);
    EXPECT_EQ(prealloc_allocator.GetCurrentMemoryCapacity(),
              static_cast<size_t>(kPlatformInitialCapacity));
  }
}

TEST(DecoderBufferAllocatorNonParameterizedTest,
     CobaltMediaPoolBlockReleasePeriodicLoopStopsWhilePoolIsReleased) {
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndEnableFeature(media::kCobaltMediaPoolBlockRelease);
  base::test::TaskEnvironment task_environment(
      base::test::TaskEnvironment::TimeSource::MOCK_TIME);

  constexpr int kPlatformInitialCapacity = 16 * 1024 * 1024;
  constexpr int kAllocationUnit = 4 * 1024 * 1024;
  constexpr size_t kAllocSize = 3 * 1024 * 1024;

  // 1. The loop starts with the strategy, keeps running during playback, stops
  //    on the first tick after the on-demand pool is fully released, and
  //    restarts with the next strategy.
  {
    DecoderBufferAllocator allocator(
        /*is_memory_pool_allocated_on_demand=*/true, kPlatformInitialCapacity,
        kAllocationUnit);
    EXPECT_FALSE(allocator.HasPeriodicDecommitLoopForTesting());

    Handle h0 = allocator.Allocate(DemuxerStream::VIDEO, kAllocSize);
    task_environment.FastForwardBy(base::Seconds(11));
    EXPECT_TRUE(allocator.HasPeriodicDecommitLoopForTesting());

    allocator.Free(DemuxerStream::VIDEO, h0, kAllocSize);
    EXPECT_EQ(allocator.GetCurrentMemoryCapacity(), 0u);
    task_environment.FastForwardBy(base::Seconds(5));
    EXPECT_FALSE(allocator.HasPeriodicDecommitLoopForTesting());

    h0 = allocator.Allocate(DemuxerStream::VIDEO, kAllocSize);
    EXPECT_TRUE(allocator.HasPeriodicDecommitLoopForTesting());
    allocator.Free(DemuxerStream::VIDEO, h0, kAllocSize);
  }

  // 2. A loop enabled through h5vcc settings keeps running while the pool is
  //    released, even when CobaltMediaPoolBlockRelease created the last
  //    strategy.
  {
    DecoderBufferAllocator allocator(
        /*is_memory_pool_allocated_on_demand=*/true, kPlatformInitialCapacity,
        kAllocationUnit);
    Handle h0 = allocator.Allocate(DemuxerStream::VIDEO, kAllocSize);

    // SetSetting() applies to the global allocator.
    DecoderBuffer::Allocator* original_allocator =
        DecoderBuffer::Allocator::Get();
    DecoderBuffer::Allocator::Set(nullptr);
    DecoderBuffer::Allocator::Set(&allocator);
    EXPECT_TRUE(
        DecoderBufferAllocator::SetSetting(
            "DecoderBuffer.EnableConfigurableDecommitStrategyV3", 0x01040402)
            .has_value());
    DecoderBuffer::Allocator::Set(nullptr);
    DecoderBuffer::Allocator::Set(original_allocator);

    allocator.Free(DemuxerStream::VIDEO, h0, kAllocSize);
    EXPECT_EQ(allocator.GetCurrentMemoryCapacity(), 0u);
    task_environment.FastForwardBy(base::Seconds(11));
    EXPECT_TRUE(allocator.HasPeriodicDecommitLoopForTesting());
  }
}

}  // namespace
}  // namespace media
