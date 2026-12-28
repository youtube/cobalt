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
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/logging.h"
#include "base/memory/memory_pressure_listener.h"
#include "base/memory/raw_ptr.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_split.h"
#include "base/test/bind.h"
#include "base/test/metrics/histogram_tester.h"
#include "base/test/scoped_feature_list.h"
#include "base/test/task_environment.h"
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

TEST_P(DecoderBufferAllocatorTest, CapacityWithPoolConfigs) {
  constexpr int kInitialCapacity = 4 * 1024 * 1024;
  constexpr int kAllocationUnit = 4 * 1024 * 1024;

  struct NamedPoolConfig {
    const char* name;
    int encoded_value;
  };
  constexpr NamedPoolConfig kConfigs[] = {
      {"Control", 0},
      {"SinglePoolNoSmallOpt", 0x000004},
      {"SeparatePools", 0x080001},
      {"SeparatePoolsNoSmallOpt", 0x080005},
      {"AudioOnHeap", 0x000006},
      {"Range4KBTo4MB", 0x000454},
  };

  const auto& operations = ReadAllocationLogFile(GetParam());

  for (const auto& entry : kConfigs) {
    DecoderBufferAllocator allocator(
        /*is_memory_pool_allocated_on_demand=*/false, kInitialCapacity,
        kAllocationUnit);
    auto decoded =
        DecoderBufferAllocator::DecodePoolConfig(entry.encoded_value);
    ASSERT_TRUE(decoded.has_value());
    if (decoded->has_value()) {
      allocator.SetPoolConfig(**decoded);
    }

    std::unordered_map<std::string, Handle> handle_to_handle_map;
    size_t max_allocated = 0;
    size_t max_capacity = 0;

    for (const auto& operation : operations) {
      if (operation.operation_type == Operation::Type::kAllocate) {
        Handle handle =
            allocator.Allocate(operation.buffer_type, operation.size);
        ASSERT_NE(handle, DecoderBuffer::Allocator::kInvalidHandle);
        handle_to_handle_map[operation.handle] = handle;
        max_allocated = std::max(max_allocated, allocator.GetAllocatedMemory());
        max_capacity =
            std::max(max_capacity, allocator.GetCurrentMemoryCapacity());
      } else {
        auto it = handle_to_handle_map.find(operation.handle);
        ASSERT_NE(it, handle_to_handle_map.end());
        allocator.Free(operation.buffer_type, it->second, operation.size);
        handle_to_handle_map.erase(it);
      }
    }

    EXPECT_EQ(allocator.GetAllocatedMemory(), 0u);
    LOG(INFO) << "PoolConfig[" << entry.name
              << "] max_allocated=" << max_allocated
              << ", max_capacity=" << max_capacity;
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

TEST(DecoderBufferAllocatorNonParameterizedTest, DecodePoolConfigPlacebo) {
  auto zero = DecoderBufferAllocator::DecodePoolConfig(0);
  ASSERT_TRUE(zero.has_value());
  EXPECT_FALSE(zero->has_value());

  auto negative = DecoderBufferAllocator::DecodePoolConfig(-1);
  ASSERT_TRUE(negative.has_value());
  EXPECT_FALSE(negative->has_value());
}

TEST(DecoderBufferAllocatorNonParameterizedTest, DecodePoolConfigValidArms) {
  using AudioRouting = DecoderBufferAllocator::Strategy::AudioRouting;

  // SinglePoolNoSmallOpt: 0x000004
  auto single_no_opt = DecoderBufferAllocator::DecodePoolConfig(0x000004);
  ASSERT_TRUE(single_no_opt.has_value() && single_no_opt->has_value());
  EXPECT_EQ((*single_no_opt)->audio_routing, AudioRouting::kSharedPool);
  EXPECT_TRUE((*single_no_opt)->disable_small_allocation_threshold);
  EXPECT_EQ((*single_no_opt)->min_pool_allocation_size, 0u);
  EXPECT_EQ((*single_no_opt)->max_pool_allocation_size, 0u);

  // SeparatePools: 0x080001
  auto separate = DecoderBufferAllocator::DecodePoolConfig(0x080001);
  ASSERT_TRUE(separate.has_value() && separate->has_value());
  EXPECT_EQ((*separate)->audio_routing, AudioRouting::kSeparatePool);
  EXPECT_FALSE((*separate)->disable_small_allocation_threshold);
  EXPECT_EQ((*separate)->audio_allocation_unit, 512u * 1024u);

  // SeparatePoolsNoSmallOpt: 0x080005
  auto separate_no_opt = DecoderBufferAllocator::DecodePoolConfig(0x080005);
  ASSERT_TRUE(separate_no_opt.has_value() && separate_no_opt->has_value());
  EXPECT_EQ((*separate_no_opt)->audio_routing, AudioRouting::kSeparatePool);
  EXPECT_TRUE((*separate_no_opt)->disable_small_allocation_threshold);
  EXPECT_EQ((*separate_no_opt)->audio_allocation_unit, 512u * 1024u);

  // AudioOnHeap: 0x000006
  auto audio_heap = DecoderBufferAllocator::DecodePoolConfig(0x000006);
  ASSERT_TRUE(audio_heap.has_value() && audio_heap->has_value());
  EXPECT_EQ((*audio_heap)->audio_routing, AudioRouting::kDefaultHeap);
  EXPECT_TRUE((*audio_heap)->disable_small_allocation_threshold);

  // Range4KBTo4MB: 0x000454
  auto range_4k_4m = DecoderBufferAllocator::DecodePoolConfig(0x000454);
  ASSERT_TRUE(range_4k_4m.has_value() && range_4k_4m->has_value());
  EXPECT_EQ((*range_4k_4m)->audio_routing, AudioRouting::kSharedPool);
  EXPECT_TRUE((*range_4k_4m)->disable_small_allocation_threshold);
  EXPECT_EQ((*range_4k_4m)->min_pool_allocation_size, 4u * 1024u);
  EXPECT_EQ((*range_4k_4m)->max_pool_allocation_size, 4u * 1024u * 1024u);

  // Range512BTo4MB: 0x000424
  auto range_512_4m = DecoderBufferAllocator::DecodePoolConfig(0x000424);
  ASSERT_TRUE(range_512_4m.has_value() && range_512_4m->has_value());
  EXPECT_EQ((*range_512_4m)->min_pool_allocation_size, 512u);
  EXPECT_EQ((*range_512_4m)->max_pool_allocation_size, 4u * 1024u * 1024u);
}

TEST(DecoderBufferAllocatorNonParameterizedTest, DecodePoolConfigInvalid) {
  // Invalid audio routing (bits 0..1 == 3).
  EXPECT_FALSE(DecoderBufferAllocator::DecodePoolConfig(0x000003).has_value());
  // Reserved bit 3 set.
  EXPECT_FALSE(DecoderBufferAllocator::DecodePoolConfig(0x000008).has_value());
  // Reserved upper bits (24..30) set.
  EXPECT_FALSE(
      DecoderBufferAllocator::DecodePoolConfig(0x01000001).has_value());
  // Invalid range: min (4 MiB, code 15) >= max (4 MiB).
  EXPECT_FALSE(DecoderBufferAllocator::DecodePoolConfig(0x0004F0).has_value());
  // Non-zero audio_allocation_unit rejected unless routing is kSeparatePool.
  EXPECT_FALSE(DecoderBufferAllocator::DecodePoolConfig(0x080000).has_value());
  EXPECT_FALSE(DecoderBufferAllocator::DecodePoolConfig(0x080002).has_value());
}

// Saves and restores the global DecoderBuffer::Allocator slot on scope exit.
class ScopedGlobalAllocatorOverride {
 public:
  explicit ScopedGlobalAllocatorOverride(DecoderBuffer::Allocator* replacement)
      : original_(DecoderBuffer::Allocator::Get()) {
    DecoderBuffer::Allocator::Set(nullptr);
    if (replacement) {
      DecoderBuffer::Allocator::Set(replacement);
    }
  }

  ~ScopedGlobalAllocatorOverride() {
    DecoderBuffer::Allocator::Set(nullptr);
    if (original_) {
      DecoderBuffer::Allocator::Set(original_);
    }
  }

  ScopedGlobalAllocatorOverride(const ScopedGlobalAllocatorOverride&) = delete;
  ScopedGlobalAllocatorOverride& operator=(
      const ScopedGlobalAllocatorOverride&) = delete;

 private:
  raw_ptr<DecoderBuffer::Allocator> original_;
};

// Lightweight Strategy double that records ExperimentConfig and decommit calls
// delivered through DecoderBufferAllocator.
class RecordingReuseStrategy : public DecoderBufferAllocator::Strategy {
 public:
  struct Record {
    ExperimentConfig config;
    int decommit_all_calls = 0;
    bool last_include_retained_blocks = false;
  };

  RecordingReuseStrategy(const ExperimentConfig& config, Record* record)
      : capacity_(config.initial_capacity), record_(record) {
    record_->config = config;
  }

  ~RecordingReuseStrategy() override { EXPECT_EQ(allocated_, 0u); }

  void* Allocate(DemuxerStream::Type type, size_t size) override {
    auto* ptr = new uint8_t[size > 0 ? size : 1];
    live_[ptr] = size;
    allocated_ += size;
    capacity_ = std::max(capacity_, allocated_);
    return ptr;
  }

  void Free(DemuxerStream::Type type, void* p, size_t size) override {
    if (!p) {
      return;
    }
    auto it = live_.find(p);
    ASSERT_NE(it, live_.end());
    allocated_ -= it->second;
    live_.erase(it);
    delete[] static_cast<uint8_t*>(p);
  }

  size_t GetCapacity() const override { return capacity_; }
  size_t GetAllocated() const override { return allocated_; }
  void SetSuspended(bool is_suspended) override {}
  void DecommitAllDecommitableBlocks(bool include_retained_blocks) override {
    ++record_->decommit_all_calls;
    record_->last_include_retained_blocks = include_retained_blocks;
  }
  bool TryToDecommitOneBlock() override { return false; }

 private:
  size_t capacity_ = 0;
  size_t allocated_ = 0;
  std::unordered_map<void*, size_t> live_;
  raw_ptr<Record> record_;
};

TEST(DecoderBufferAllocatorNonParameterizedTest,
     SeparatePoolPreservesInitialVideoCapacityAndLazilyAllocatesAudio) {
  constexpr int kVideoInit = 4 * 1024 * 1024;
  constexpr int kVideoUnit = 4 * 1024 * 1024;
  constexpr size_t kAudioUnit = 512 * 1024;

  DecoderBufferAllocator allocator(
      /*is_memory_pool_allocated_on_demand=*/false, kVideoInit, kVideoUnit);
  EXPECT_EQ(allocator.GetCurrentMemoryCapacity(),
            static_cast<size_t>(kVideoInit));

  auto decoded = DecoderBufferAllocator::DecodePoolConfig(0x080005);
  ASSERT_TRUE(decoded.has_value() && decoded->has_value());
  allocator.SetPoolConfig(**decoded);

  // Pre-allocated video pool is preserved immediately; audio pool stays at 0
  // until the first audio buffer arrives.
  EXPECT_EQ(allocator.GetCurrentMemoryCapacity(),
            static_cast<size_t>(kVideoInit));

  Handle audio_handle = allocator.Allocate(DemuxerStream::AUDIO, 320);
  ASSERT_NE(audio_handle, DecoderBuffer::Allocator::kInvalidHandle);
  EXPECT_EQ(allocator.GetCurrentMemoryCapacity(),
            static_cast<size_t>(kVideoInit) + kAudioUnit);

  allocator.Free(DemuxerStream::AUDIO, audio_handle, 320);
  EXPECT_EQ(allocator.GetAllocatedMemory(), 0u);
}

TEST(DecoderBufferAllocatorNonParameterizedTest,
     SetPoolConfigWaitsForDrainBeforeSwitching) {
  constexpr int kPoolSize = 1024 * 1024;
  DecoderBufferAllocator allocator(
      /*is_memory_pool_allocated_on_demand=*/false, kPoolSize, kPoolSize);

  Handle initial_handle = allocator.Allocate(DemuxerStream::AUDIO, 256);
  ASSERT_NE(initial_handle, DecoderBuffer::Allocator::kInvalidHandle);

  // Switch to AudioOnHeap while an allocation from the old pool is still live.
  auto decoded = DecoderBufferAllocator::DecodePoolConfig(0x000006);
  ASSERT_TRUE(decoded.has_value() && decoded->has_value());
  allocator.SetPoolConfig(**decoded);

  // Freeing the old allocation must still go through the old pool cleanly and
  // recreate the pre-allocated video pool immediately for Control parity.
  allocator.Free(DemuxerStream::AUDIO, initial_handle, 256);
  EXPECT_EQ(allocator.GetAllocatedMemory(), 0u);
  EXPECT_EQ(allocator.GetCurrentMemoryCapacity(),
            static_cast<size_t>(kPoolSize));

  // Subsequent audio allocation uses the new AudioOnHeap strategy.
  Handle heap_audio = allocator.Allocate(DemuxerStream::AUDIO, 256);
  ASSERT_NE(heap_audio, DecoderBuffer::Allocator::kInvalidHandle);
  EXPECT_EQ(allocator.GetAllocatedMemory(), 256u);
  EXPECT_EQ(allocator.GetCurrentMemoryCapacity(),
            static_cast<size_t>(kPoolSize) + 256u);
  allocator.Free(DemuxerStream::AUDIO, heap_audio, 256);
  EXPECT_EQ(allocator.GetAllocatedMemory(), 0u);
}

TEST(DecoderBufferAllocatorNonParameterizedTest,
     SetPoolConfigOnDemandStaysEmptyAfterDrain) {
  constexpr int kPoolSize = 1024 * 1024;
  DecoderBufferAllocator allocator(
      /*is_memory_pool_allocated_on_demand=*/true, kPoolSize, kPoolSize);

  Handle initial_handle = allocator.Allocate(DemuxerStream::AUDIO, 256);
  ASSERT_NE(initial_handle, DecoderBuffer::Allocator::kInvalidHandle);

  auto decoded = DecoderBufferAllocator::DecodePoolConfig(0x000006);
  ASSERT_TRUE(decoded.has_value() && decoded->has_value());
  allocator.SetPoolConfig(**decoded);

  allocator.Free(DemuxerStream::AUDIO, initial_handle, 256);
  EXPECT_EQ(allocator.GetAllocatedMemory(), 0u);
  EXPECT_EQ(allocator.GetCurrentMemoryCapacity(), 0u);
}

TEST(DecoderBufferAllocatorNonParameterizedTest,
     SetSettingPoolConfigFailsGracefullyWhenAllocatorUnset) {
  ScopedGlobalAllocatorOverride clear_global(nullptr);

  auto result =
      DecoderBufferAllocator::SetSetting("DecoderBuffer.PoolConfig", 0x080005);
  EXPECT_FALSE(result.has_value());

  // Placebo value still succeeds without touching the allocator.
  auto placebo =
      DecoderBufferAllocator::SetSetting("DecoderBuffer.PoolConfig", 0);
  EXPECT_TRUE(placebo.has_value());
}

TEST(DecoderBufferAllocatorNonParameterizedTest,
     PoolConfigComposesWithDecommitOnMemoryPressure) {
  base::test::TaskEnvironment task_environment;
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndEnableFeatureWithParameters(
      media::kCobaltDecoderBufferDecommitOnMemoryPressure,
      {{"retain_blocks", "3"}, {"release_retained_on_critical", "true"}});

  constexpr int kVideoInit = 4 * 1024 * 1024;
  constexpr int kVideoUnit = 4 * 1024 * 1024;

  DecoderBufferAllocator allocator(
      /*is_memory_pool_allocated_on_demand=*/false, kVideoInit, kVideoUnit);

  std::vector<std::unique_ptr<RecordingReuseStrategy::Record>> records;
  allocator.SetReuseStrategyFactoryForTesting(base::BindLambdaForTesting(
      [&](const DecoderBufferAllocator::Strategy::ExperimentConfig& config)
          -> std::unique_ptr<DecoderBufferAllocator::Strategy> {
        records.push_back(std::make_unique<RecordingReuseStrategy::Record>());
        return std::make_unique<RecordingReuseStrategy>(config,
                                                        records.back().get());
      }));

  auto decoded = DecoderBufferAllocator::DecodePoolConfig(0x080005);
  ASSERT_TRUE(decoded.has_value() && decoded->has_value());
  allocator.SetPoolConfig(**decoded);

  // Allocate a video buffer first: only the video pool strategy is created.
  Handle video_handle = allocator.Allocate(DemuxerStream::VIDEO, 8192);
  ASSERT_NE(video_handle, DecoderBuffer::Allocator::kInvalidHandle);
  ASSERT_EQ(records.size(), 1u);
  EXPECT_EQ(records[0]->config.retain_blocks, 3u);
  EXPECT_TRUE(records[0]->config.enable_decommit_only_on_memory_pressure);

  // First audio allocation creates the audio strategy lazily with retain
  // window capped at 1.
  Handle audio_handle = allocator.Allocate(DemuxerStream::AUDIO, 320);
  ASSERT_NE(audio_handle, DecoderBuffer::Allocator::kInvalidHandle);
  ASSERT_EQ(records.size(), 2u);
  EXPECT_EQ(records[1]->config.initial_capacity, 0u);
  EXPECT_EQ(records[1]->config.allocation_increment, 512u * 1024u);
  EXPECT_EQ(records[1]->config.retain_blocks, 1u);
  EXPECT_TRUE(records[1]->config.enable_decommit_only_on_memory_pressure);

  // MODERATE pressure forwards include_retained_blocks=false to both pools.
  base::MemoryPressureListener::NotifyMemoryPressure(
      base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_MODERATE);
  task_environment.RunUntilIdle();
  EXPECT_EQ(records[0]->decommit_all_calls, 1);
  EXPECT_FALSE(records[0]->last_include_retained_blocks);
  EXPECT_EQ(records[1]->decommit_all_calls, 1);
  EXPECT_FALSE(records[1]->last_include_retained_blocks);

  // CRITICAL pressure forwards include_retained_blocks=true to both pools.
  base::MemoryPressureListener::NotifyMemoryPressure(
      base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_CRITICAL);
  task_environment.RunUntilIdle();
  EXPECT_EQ(records[0]->decommit_all_calls, 2);
  EXPECT_TRUE(records[0]->last_include_retained_blocks);
  EXPECT_EQ(records[1]->decommit_all_calls, 2);
  EXPECT_TRUE(records[1]->last_include_retained_blocks);

  allocator.Free(DemuxerStream::AUDIO, audio_handle, 320);
  allocator.Free(DemuxerStream::VIDEO, video_handle, 8192);
  EXPECT_EQ(allocator.GetAllocatedMemory(), 0u);
}

TEST(DecoderBufferAllocatorNonParameterizedTest,
     PoolConfigAndV3ComposeInBothOrders) {
  base::test::TaskEnvironment task_environment;
  // V3: flags=0x01 (decommit on suspend), block_size=2 MiB, retain=3,
  // conservative=2.
  constexpr int kV3Setting = 0x01020302;
  // SeparatePool + NoSmallOpt with implicit audio unit (0 => platform clamp).
  constexpr int kPoolSetting = 0x000005;
  constexpr int kPlatformInit = 4 * 1024 * 1024;
  constexpr int kPlatformUnit = 4 * 1024 * 1024;

  for (bool v3_first : {true, false}) {
    SCOPED_TRACE(v3_first ? "V3_then_PoolConfig" : "PoolConfig_then_V3");
    DecoderBufferAllocator allocator(
        /*is_memory_pool_allocated_on_demand=*/false, kPlatformInit,
        kPlatformUnit);
    ScopedGlobalAllocatorOverride install_allocator(&allocator);

    std::vector<std::unique_ptr<RecordingReuseStrategy::Record>> records;
    allocator.SetReuseStrategyFactoryForTesting(base::BindLambdaForTesting(
        [&](const DecoderBufferAllocator::Strategy::ExperimentConfig& config)
            -> std::unique_ptr<DecoderBufferAllocator::Strategy> {
          records.push_back(std::make_unique<RecordingReuseStrategy::Record>());
          return std::make_unique<RecordingReuseStrategy>(config,
                                                          records.back().get());
        }));

    if (v3_first) {
      ASSERT_TRUE(
          DecoderBufferAllocator::SetSetting(
              "DecoderBuffer.EnableConfigurableDecommitStrategyV3", kV3Setting)
              .has_value());
      ASSERT_TRUE(DecoderBufferAllocator::SetSetting("DecoderBuffer.PoolConfig",
                                                     kPoolSetting)
                      .has_value());
    } else {
      ASSERT_TRUE(DecoderBufferAllocator::SetSetting("DecoderBuffer.PoolConfig",
                                                     kPoolSetting)
                      .has_value());
      ASSERT_TRUE(
          DecoderBufferAllocator::SetSetting(
              "DecoderBuffer.EnableConfigurableDecommitStrategyV3", kV3Setting)
              .has_value());
    }

    // Both orders defer strategy creation while idle when V3 is active.
    EXPECT_TRUE(records.empty());

    Handle video_handle = allocator.Allocate(DemuxerStream::VIDEO, 4096);
    ASSERT_NE(video_handle, DecoderBuffer::Allocator::kInvalidHandle);
    ASSERT_EQ(records.size(), 1u);
    EXPECT_EQ(records[0]->config.initial_capacity, 2u * 1024u * 1024u);
    EXPECT_EQ(records[0]->config.allocation_increment, 2u * 1024u * 1024u);
    EXPECT_EQ(records[0]->config.small_allocation_threshold, 0u);
    EXPECT_EQ(records[0]->config.retain_blocks, 3u);
    EXPECT_EQ(records[0]->config.conservative_decommit_blocks, 2u);

    Handle audio_handle = allocator.Allocate(DemuxerStream::AUDIO, 256);
    ASSERT_NE(audio_handle, DecoderBuffer::Allocator::kInvalidHandle);
    ASSERT_EQ(records.size(), 2u);
    EXPECT_EQ(records[1]->config.initial_capacity, 0u);
    EXPECT_EQ(records[1]->config.allocation_increment, 512u * 1024u);
    EXPECT_EQ(records[1]->config.small_allocation_threshold, 0u);
    EXPECT_EQ(records[1]->config.retain_blocks, 1u);
    EXPECT_EQ(records[1]->config.conservative_decommit_blocks, 1u);

    allocator.Free(DemuxerStream::AUDIO, audio_handle, 256);
    allocator.Free(DemuxerStream::VIDEO, video_handle, 4096);
  }
}

TEST(DecoderBufferAllocatorNonParameterizedTest,
     ImplicitAudioUnitClampsToPlatformUnitWhenV3BlockSizeIsZero) {
  base::test::TaskEnvironment task_environment;
  // V3 with block_size = 0 MiB, retain = 4, conservative = 2.
  constexpr int kV3ZeroBlockSize = 0x00000402;
  // SeparatePool with implicit audio unit (0).
  constexpr int kPoolSetting = 0x000001;

  // Platform reports 4 MiB allocation unit -> audio clamps to 512 KiB even
  // though V3 sets block_size to 0.
  {
    DecoderBufferAllocator allocator(
        /*is_memory_pool_allocated_on_demand=*/false, 4 * 1024 * 1024,
        4 * 1024 * 1024);
    ScopedGlobalAllocatorOverride install_allocator(&allocator);

    std::vector<std::unique_ptr<RecordingReuseStrategy::Record>> records;
    allocator.SetReuseStrategyFactoryForTesting(base::BindLambdaForTesting(
        [&](const DecoderBufferAllocator::Strategy::ExperimentConfig& config)
            -> std::unique_ptr<DecoderBufferAllocator::Strategy> {
          records.push_back(std::make_unique<RecordingReuseStrategy::Record>());
          return std::make_unique<RecordingReuseStrategy>(config,
                                                          records.back().get());
        }));

    ASSERT_TRUE(DecoderBufferAllocator::SetSetting(
                    "DecoderBuffer.EnableConfigurableDecommitStrategyV3",
                    kV3ZeroBlockSize)
                    .has_value());
    ASSERT_TRUE(DecoderBufferAllocator::SetSetting("DecoderBuffer.PoolConfig",
                                                   kPoolSetting)
                    .has_value());

    Handle audio_handle = allocator.Allocate(DemuxerStream::AUDIO, 256);
    ASSERT_NE(audio_handle, DecoderBuffer::Allocator::kInvalidHandle);
    ASSERT_EQ(records.size(), 2u);
    EXPECT_EQ(records[0]->config.allocation_increment, 0u);
    EXPECT_EQ(records[1]->config.allocation_increment, 512u * 1024u);
    allocator.Free(DemuxerStream::AUDIO, audio_handle, 256);
  }

  // Platform genuinely reporting 0 keeps audio allocation_increment at 0.
  {
    DecoderBufferAllocator allocator(
        /*is_memory_pool_allocated_on_demand=*/true, 0, 0);
    std::vector<std::unique_ptr<RecordingReuseStrategy::Record>> records;
    allocator.SetReuseStrategyFactoryForTesting(base::BindLambdaForTesting(
        [&](const DecoderBufferAllocator::Strategy::ExperimentConfig& config)
            -> std::unique_ptr<DecoderBufferAllocator::Strategy> {
          records.push_back(std::make_unique<RecordingReuseStrategy::Record>());
          return std::make_unique<RecordingReuseStrategy>(config,
                                                          records.back().get());
        }));
    auto decoded = DecoderBufferAllocator::DecodePoolConfig(kPoolSetting);
    ASSERT_TRUE(decoded.has_value() && decoded->has_value());
    allocator.SetPoolConfig(**decoded);

    Handle audio_handle = allocator.Allocate(DemuxerStream::AUDIO, 256);
    ASSERT_NE(audio_handle, DecoderBuffer::Allocator::kInvalidHandle);
    ASSERT_EQ(records.size(), 2u);
    EXPECT_EQ(records[1]->config.allocation_increment, 0u);
    allocator.Free(DemuxerStream::AUDIO, audio_handle, 256);
  }
}

TEST(DecoderBufferAllocatorNonParameterizedTest,
     RepeatedIdenticalSetPoolConfigIsNoOp) {
  constexpr int kVideoInit = 1024 * 1024;
  constexpr int kVideoUnit = 1024 * 1024;
  constexpr size_t kAudioUnit = 512 * 1024;

  DecoderBufferAllocator allocator(
      /*is_memory_pool_allocated_on_demand=*/false, kVideoInit, kVideoUnit);
  auto decoded = DecoderBufferAllocator::DecodePoolConfig(0x080005);
  ASSERT_TRUE(decoded.has_value() && decoded->has_value());
  allocator.SetPoolConfig(**decoded);

  // Trigger audio pool creation and drain back to 0.
  Handle audio_handle = allocator.Allocate(DemuxerStream::AUDIO, 320);
  ASSERT_NE(audio_handle, DecoderBuffer::Allocator::kInvalidHandle);
  allocator.Free(DemuxerStream::AUDIO, audio_handle, 320);
  const size_t capacity_before = allocator.GetCurrentMemoryCapacity();
  EXPECT_EQ(capacity_before, static_cast<size_t>(kVideoInit) + kAudioUnit);

  // Re-applying the same PoolConfig must not tear down or reset the pools.
  allocator.SetPoolConfig(**decoded);
  EXPECT_EQ(allocator.GetCurrentMemoryCapacity(), capacity_before);
}

}  // namespace
}  // namespace media
