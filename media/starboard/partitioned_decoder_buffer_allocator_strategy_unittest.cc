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

#include "media/starboard/partitioned_decoder_buffer_allocator_strategy.h"

#include <cstdint>
#include <cstring>
#include <memory>
#include <unordered_map>
#include <utility>

#include "base/test/bind.h"
#include "media/base/demuxer_stream.h"
#include "media/starboard/decoder_buffer_allocator.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace media {
namespace {

using AudioRouting = DecoderBufferAllocator::Strategy::AudioRouting;
using PoolConfig = DecoderBufferAllocator::Strategy::PoolConfig;

// Fake Strategy implementation that records calls and tracks live allocations
// without relying on reuse allocator internals.
//
// Reason for existence: Allows deterministic verification of routing, capacity
// aggregation, and decommit forwarding in
// PartitionedDecoderBufferAllocatorStrategy.
//
// Expected lifetime and ownership: Owned by
// PartitionedDecoderBufferAllocatorStrategy during each unit test; raw pointer
// observers are valid until the strategy is destroyed.
//
// Threading model: Single-threaded test double.
class FakeStrategy : public DecoderBufferAllocator::Strategy {
 public:
  explicit FakeStrategy(size_t initial_capacity = 0)
      : capacity_(initial_capacity) {}

  ~FakeStrategy() override { EXPECT_EQ(allocated_, 0u); }

  // DecoderBufferAllocator::Strategy overrides.
  void* Allocate(DemuxerStream::Type type, size_t size) override {
    ++allocate_calls_;
    last_allocate_type_ = type;
    auto* buffer = new uint8_t[size > 0 ? size : 1];
    live_allocations_[buffer] = size;
    allocated_ += size;
    if (allocated_ > capacity_) {
      capacity_ = allocated_;
    }
    return buffer;
  }

  void Free(DemuxerStream::Type type, void* memory, size_t size) override {
    ++free_calls_;
    last_free_type_ = type;
    auto it = live_allocations_.find(memory);
    ASSERT_NE(it, live_allocations_.end());
    EXPECT_EQ(it->second, size);
    allocated_ -= size;
    live_allocations_.erase(it);
    delete[] static_cast<uint8_t*>(memory);
  }

  size_t GetCapacity() const override { return capacity_; }

  size_t GetAllocated() const override { return allocated_; }

  void SetSuspended(bool is_suspended) override {
    is_suspended_ = is_suspended;
    ++set_suspended_calls_;
  }

  void DecommitAllDecommitableBlocks(bool include_retained_blocks) override {
    ++decommit_all_calls_;
    last_include_retained_blocks_ = include_retained_blocks;
  }

  bool TryToDecommitOneBlock() override {
    ++try_decommit_calls_;
    if (pending_decommit_blocks_ == 0) {
      return false;
    }
    --pending_decommit_blocks_;
    return true;
  }

  void set_pending_decommit_blocks(int count) {
    pending_decommit_blocks_ = count;
  }

  int allocate_calls() const { return allocate_calls_; }
  int free_calls() const { return free_calls_; }
  DemuxerStream::Type last_allocate_type() const { return last_allocate_type_; }
  DemuxerStream::Type last_free_type() const { return last_free_type_; }
  bool is_suspended() const { return is_suspended_; }
  int set_suspended_calls() const { return set_suspended_calls_; }
  int decommit_all_calls() const { return decommit_all_calls_; }
  bool last_include_retained_blocks() const {
    return last_include_retained_blocks_;
  }
  int try_decommit_calls() const { return try_decommit_calls_; }

 private:
  size_t capacity_ = 0;
  size_t allocated_ = 0;
  std::unordered_map<void*, size_t> live_allocations_;
  int allocate_calls_ = 0;
  int free_calls_ = 0;
  DemuxerStream::Type last_allocate_type_ = DemuxerStream::UNKNOWN;
  DemuxerStream::Type last_free_type_ = DemuxerStream::UNKNOWN;
  bool is_suspended_ = false;
  int set_suspended_calls_ = 0;
  int decommit_all_calls_ = 0;
  bool last_include_retained_blocks_ = false;
  int try_decommit_calls_ = 0;
  int pending_decommit_blocks_ = 0;
};

TEST(PartitionedDecoderBufferAllocatorStrategyTest,
     SeparatePoolRoutesAudioAndVideoIndependently) {
  PoolConfig config;
  config.audio_routing = AudioRouting::kSeparatePool;

  auto video_pool = std::make_unique<FakeStrategy>(4096);
  FakeStrategy* video_raw = video_pool.get();
  FakeStrategy* audio_raw = nullptr;
  int audio_factory_calls = 0;

  PartitionedDecoderBufferAllocatorStrategy strategy(
      config, std::move(video_pool),
      base::BindLambdaForTesting(
          [&]() -> std::unique_ptr<DecoderBufferAllocator::Strategy> {
            ++audio_factory_calls;
            auto pool = std::make_unique<FakeStrategy>(0);
            audio_raw = pool.get();
            return pool;
          }));

  EXPECT_EQ(audio_factory_calls, 0);
  EXPECT_EQ(strategy.GetCapacity(), 4096u);
  EXPECT_EQ(strategy.GetAllocated(), 0u);

  // Video and UNKNOWN allocations must not instantiate the lazy audio pool.
  void* video_ptr = strategy.Allocate(DemuxerStream::VIDEO, 1024);
  ASSERT_NE(video_ptr, nullptr);
  EXPECT_EQ(audio_factory_calls, 0);
  EXPECT_EQ(video_raw->allocate_calls(), 1);
  EXPECT_EQ(video_raw->last_allocate_type(), DemuxerStream::VIDEO);

  void* unknown_ptr = strategy.Allocate(DemuxerStream::UNKNOWN, 512);
  ASSERT_NE(unknown_ptr, nullptr);
  EXPECT_EQ(audio_factory_calls, 0);
  EXPECT_EQ(video_raw->allocate_calls(), 2);
  EXPECT_EQ(video_raw->last_allocate_type(), DemuxerStream::UNKNOWN);

  // First audio allocation creates the audio strategy lazily.
  void* audio_ptr = strategy.Allocate(DemuxerStream::AUDIO, 320);
  ASSERT_NE(audio_ptr, nullptr);
  ASSERT_NE(audio_raw, nullptr);
  EXPECT_EQ(audio_factory_calls, 1);
  EXPECT_EQ(audio_raw->allocate_calls(), 1);
  EXPECT_EQ(audio_raw->last_allocate_type(), DemuxerStream::AUDIO);
  EXPECT_EQ(video_raw->allocate_calls(), 2);
  EXPECT_EQ(strategy.GetAllocated(), 320u + 1024u + 512u);
  EXPECT_EQ(strategy.GetCapacity(), 4096u + 320u);

  strategy.Free(DemuxerStream::AUDIO, audio_ptr, 320);
  EXPECT_EQ(audio_raw->free_calls(), 1);
  EXPECT_EQ(audio_raw->last_free_type(), DemuxerStream::AUDIO);
  EXPECT_EQ(video_raw->free_calls(), 0);

  strategy.Free(DemuxerStream::VIDEO, video_ptr, 1024);
  EXPECT_EQ(video_raw->free_calls(), 1);
  EXPECT_EQ(video_raw->last_free_type(), DemuxerStream::VIDEO);

  strategy.Free(DemuxerStream::UNKNOWN, unknown_ptr, 512);
  EXPECT_EQ(video_raw->free_calls(), 2);
  EXPECT_EQ(video_raw->last_free_type(), DemuxerStream::UNKNOWN);
  EXPECT_EQ(strategy.GetAllocated(), 0u);
}

TEST(PartitionedDecoderBufferAllocatorStrategyTest,
     LazyAudioPoolCarriesOverSuspendState) {
  PoolConfig config;
  config.audio_routing = AudioRouting::kSeparatePool;

  auto video_pool = std::make_unique<FakeStrategy>(4096);
  FakeStrategy* video_raw = video_pool.get();
  FakeStrategy* audio_raw = nullptr;

  PartitionedDecoderBufferAllocatorStrategy strategy(
      config, std::move(video_pool),
      base::BindLambdaForTesting(
          [&]() -> std::unique_ptr<DecoderBufferAllocator::Strategy> {
            auto pool = std::make_unique<FakeStrategy>(0);
            audio_raw = pool.get();
            return pool;
          }));

  // Suspending before the first audio allocation must not create the pool.
  strategy.SetSuspended(true);
  EXPECT_TRUE(video_raw->is_suspended());
  EXPECT_EQ(audio_raw, nullptr);

  void* audio_ptr = strategy.Allocate(DemuxerStream::AUDIO, 256);
  ASSERT_NE(audio_ptr, nullptr);
  ASSERT_NE(audio_raw, nullptr);
  EXPECT_TRUE(audio_raw->is_suspended());
  EXPECT_EQ(audio_raw->set_suspended_calls(), 1);

  strategy.SetSuspended(false);
  EXPECT_FALSE(video_raw->is_suspended());
  EXPECT_FALSE(audio_raw->is_suspended());
  EXPECT_EQ(audio_raw->set_suspended_calls(), 2);

  strategy.Free(DemuxerStream::AUDIO, audio_ptr, 256);
}

TEST(PartitionedDecoderBufferAllocatorStrategyTest,
     FreeNullPointerIsNoOpOnHeapAndLazyAudioPool) {
  {
    PoolConfig config;
    config.audio_routing = AudioRouting::kDefaultHeap;
    PartitionedDecoderBufferAllocatorStrategy strategy(
        config, std::make_unique<FakeStrategy>(4096));
    strategy.Free(DemuxerStream::AUDIO, nullptr, 0);
    EXPECT_EQ(strategy.GetAllocated(), 0u);
    EXPECT_EQ(strategy.GetCapacity(), 4096u);
  }

  {
    PoolConfig config;
    config.audio_routing = AudioRouting::kSeparatePool;
    int audio_factory_calls = 0;
    PartitionedDecoderBufferAllocatorStrategy strategy(
        config, std::make_unique<FakeStrategy>(4096),
        base::BindLambdaForTesting(
            [&]() -> std::unique_ptr<DecoderBufferAllocator::Strategy> {
              ++audio_factory_calls;
              return std::make_unique<FakeStrategy>(0);
            }));
    strategy.Free(DemuxerStream::AUDIO, nullptr, 0);
    EXPECT_EQ(audio_factory_calls, 0);
  }
}

TEST(PartitionedDecoderBufferAllocatorStrategyTest,
     AudioDefaultHeapDelegatesOnlyAudioToHeap) {
  PoolConfig config;
  config.audio_routing = AudioRouting::kDefaultHeap;

  auto video_pool = std::make_unique<FakeStrategy>(4096);
  FakeStrategy* video_raw = video_pool.get();

  PartitionedDecoderBufferAllocatorStrategy strategy(config,
                                                     std::move(video_pool));

  void* audio_ptr = strategy.Allocate(DemuxerStream::AUDIO, 400);
  ASSERT_NE(audio_ptr, nullptr);
  std::memset(audio_ptr, 0x5A, 400);
  EXPECT_EQ(video_raw->allocate_calls(), 0);
  EXPECT_EQ(strategy.GetAllocated(), 400u);
  EXPECT_EQ(strategy.GetCapacity(), 4096u + 400u);

  void* zero_audio_ptr = strategy.Allocate(DemuxerStream::AUDIO, 0);
  ASSERT_NE(zero_audio_ptr, nullptr);
  EXPECT_EQ(strategy.GetAllocated(), 401u);

  void* video_ptr = strategy.Allocate(DemuxerStream::VIDEO, 1024);
  ASSERT_NE(video_ptr, nullptr);
  EXPECT_EQ(video_raw->allocate_calls(), 1);
  EXPECT_EQ(strategy.GetAllocated(), 1425u);

  strategy.Free(DemuxerStream::AUDIO, zero_audio_ptr, 0);
  strategy.Free(DemuxerStream::AUDIO, audio_ptr, 400);
  EXPECT_EQ(video_raw->free_calls(), 0);
  EXPECT_EQ(strategy.GetAllocated(), 1024u);
  EXPECT_EQ(strategy.GetCapacity(), 4096u);

  strategy.Free(DemuxerStream::VIDEO, video_ptr, 1024);
  EXPECT_EQ(video_raw->free_calls(), 1);
  EXPECT_EQ(strategy.GetAllocated(), 0u);
}

TEST(PartitionedDecoderBufferAllocatorStrategyTest,
     SizeRangeDelegatesOutOfRangeToDefaultHeap) {
  constexpr size_t kMinPoolSize = 4 * 1024;
  constexpr size_t kMaxPoolSize = 4 * 1024 * 1024;

  PoolConfig config;
  config.audio_routing = AudioRouting::kSharedPool;
  config.min_pool_allocation_size = kMinPoolSize;
  config.max_pool_allocation_size = kMaxPoolSize;

  auto video_pool = std::make_unique<FakeStrategy>(0);
  FakeStrategy* video_raw = video_pool.get();

  PartitionedDecoderBufferAllocatorStrategy strategy(config,
                                                     std::move(video_pool));

  // At or below min_pool_allocation_size -> default heap.
  void* small_ptr = strategy.Allocate(DemuxerStream::VIDEO, kMinPoolSize);
  ASSERT_NE(small_ptr, nullptr);
  EXPECT_EQ(video_raw->allocate_calls(), 0);
  EXPECT_EQ(strategy.GetAllocated(), kMinPoolSize);

  // Above max_pool_allocation_size -> default heap.
  void* oversized_ptr =
      strategy.Allocate(DemuxerStream::VIDEO, kMaxPoolSize + 1);
  ASSERT_NE(oversized_ptr, nullptr);
  EXPECT_EQ(video_raw->allocate_calls(), 0);

  // Strictly above min and at or below max -> pool.
  void* in_range_low =
      strategy.Allocate(DemuxerStream::AUDIO, kMinPoolSize + 1);
  void* in_range_high = strategy.Allocate(DemuxerStream::VIDEO, kMaxPoolSize);
  ASSERT_NE(in_range_low, nullptr);
  ASSERT_NE(in_range_high, nullptr);
  EXPECT_EQ(video_raw->allocate_calls(), 2);

  strategy.Free(DemuxerStream::VIDEO, small_ptr, kMinPoolSize);
  strategy.Free(DemuxerStream::VIDEO, oversized_ptr, kMaxPoolSize + 1);
  EXPECT_EQ(video_raw->free_calls(), 0);

  strategy.Free(DemuxerStream::AUDIO, in_range_low, kMinPoolSize + 1);
  strategy.Free(DemuxerStream::VIDEO, in_range_high, kMaxPoolSize);
  EXPECT_EQ(video_raw->free_calls(), 2);
  EXPECT_EQ(strategy.GetAllocated(), 0u);
}

TEST(PartitionedDecoderBufferAllocatorStrategyTest,
     LifecycleAndDecommitForwardedToBothPools) {
  PoolConfig config;
  config.audio_routing = AudioRouting::kSeparatePool;

  auto video_pool = std::make_unique<FakeStrategy>();
  FakeStrategy* video_raw = video_pool.get();
  FakeStrategy* audio_raw = nullptr;

  PartitionedDecoderBufferAllocatorStrategy strategy(
      config, std::move(video_pool),
      base::BindLambdaForTesting(
          [&]() -> std::unique_ptr<DecoderBufferAllocator::Strategy> {
            auto pool = std::make_unique<FakeStrategy>();
            audio_raw = pool.get();
            return pool;
          }));

  // Trigger lazy audio pool creation so lifecycle and decommit forwarding are
  // observed on both pools.
  void* audio_ptr = strategy.Allocate(DemuxerStream::AUDIO, 64);
  ASSERT_NE(audio_ptr, nullptr);
  ASSERT_NE(audio_raw, nullptr);
  strategy.Free(DemuxerStream::AUDIO, audio_ptr, 64);

  strategy.SetSuspended(true);
  EXPECT_TRUE(video_raw->is_suspended());
  EXPECT_TRUE(audio_raw->is_suspended());
  EXPECT_EQ(video_raw->set_suspended_calls(), 1);
  EXPECT_EQ(audio_raw->set_suspended_calls(), 1);

  strategy.DecommitAllDecommitableBlocks(/*include_retained_blocks=*/true);
  EXPECT_EQ(video_raw->decommit_all_calls(), 1);
  EXPECT_EQ(audio_raw->decommit_all_calls(), 1);
  EXPECT_TRUE(video_raw->last_include_retained_blocks());
  EXPECT_TRUE(audio_raw->last_include_retained_blocks());

  // Video pool is decommitted first; audio pool is only touched once video has
  // no remaining pending blocks.
  video_raw->set_pending_decommit_blocks(1);
  audio_raw->set_pending_decommit_blocks(1);

  EXPECT_TRUE(strategy.TryToDecommitOneBlock());
  EXPECT_EQ(video_raw->try_decommit_calls(), 1);
  EXPECT_EQ(audio_raw->try_decommit_calls(), 0);

  EXPECT_TRUE(strategy.TryToDecommitOneBlock());
  EXPECT_EQ(video_raw->try_decommit_calls(), 2);
  EXPECT_EQ(audio_raw->try_decommit_calls(), 1);

  EXPECT_FALSE(strategy.TryToDecommitOneBlock());
  EXPECT_EQ(video_raw->try_decommit_calls(), 3);
  EXPECT_EQ(audio_raw->try_decommit_calls(), 2);
}

}  // namespace
}  // namespace media
