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

#ifndef MEDIA_STARBOARD_BIDIRECTIONAL_FIT_DECODER_BUFFER_ALLOCATOR_STRATEGY_H_
#define MEDIA_STARBOARD_BIDIRECTIONAL_FIT_DECODER_BUFFER_ALLOCATOR_STRATEGY_H_

#include <algorithm>
#include <cstddef>
#include <cstdlib>

#include "base/check_op.h"
#include "media/base/demuxer_stream.h"
#include "media/starboard/decoder_buffer_allocator.h"
#include "media/starboard/starboard_memory_allocator.h"
#include "starboard/common/bidirectional_fit_reuse_allocator.h"
#include "starboard/configuration.h"

namespace media {

template <typename ReuseAllocatorBase>
class BidirectionalFitDecoderBufferAllocatorStrategy
    : public DecoderBufferAllocator::Strategy {
 public:
  BidirectionalFitDecoderBufferAllocatorStrategy(size_t initial_capacity,
                                                 size_t allocation_increment)
      : is_partitioned_(false),
        primary_pool_(initial_capacity, allocation_increment),
        audio_pool_(/*initial_capacity=*/0, /*allocation_increment=*/0) {}

  // Constructs a strategy with explicit decommit, threshold, and pool
  // partitioning configurations.
  explicit BidirectionalFitDecoderBufferAllocatorStrategy(
      const ExperimentConfig& config)
      : config_(config),
        is_partitioned_(IsPartitioned(config.pool_config)),
        primary_pool_(config),
        audio_pool_(MakeAudioPoolConfig(config)) {}

  ~BidirectionalFitDecoderBufferAllocatorStrategy() override {
    DCHECK_EQ(heap_allocated_bytes_, 0u);
  }

  void* Allocate(DemuxerStream::Type type, size_t size) override {
    if (!is_partitioned_) {
      return primary_pool_.reuse_allocator.Allocate(size);
    }

    switch (ResolveTarget(type, size)) {
      case TargetPool::kDefaultHeap: {
        // Reserve at least 1 byte so 0-byte requests return a non-null pointer
        // and keep GetAllocated() > 0 while any heap allocation is live.
        const size_t allocation_size = std::max<size_t>(size, 1u);
        void* memory = std::malloc(allocation_size);
        if (memory) {
          heap_allocated_bytes_ += allocation_size;
        }
        return memory;
      }
      case TargetPool::kAudioPool:
        return audio_pool_.reuse_allocator.Allocate(size);
      case TargetPool::kPrimaryPool:
        return primary_pool_.reuse_allocator.Allocate(size);
    }
  }

  void Free(DemuxerStream::Type type, void* p, size_t size) override {
    if (!p) {
      DCHECK_EQ(size, 0u);
      return;
    }

    if (!is_partitioned_) {
      primary_pool_.reuse_allocator.Free(p);
      return;
    }

    switch (ResolveTarget(type, size)) {
      case TargetPool::kDefaultHeap: {
        const size_t allocation_size = std::max<size_t>(size, 1u);
        DCHECK_GE(heap_allocated_bytes_, allocation_size);
        heap_allocated_bytes_ -= allocation_size;
        std::free(p);
        return;
      }
      case TargetPool::kAudioPool:
        audio_pool_.reuse_allocator.Free(p);
        return;
      case TargetPool::kPrimaryPool:
        primary_pool_.reuse_allocator.Free(p);
        return;
    }
  }

  size_t GetCapacity() const override {
    return primary_pool_.reuse_allocator.GetCapacity() +
           audio_pool_.reuse_allocator.GetCapacity() + heap_allocated_bytes_;
  }

  size_t GetAllocated() const override {
    return primary_pool_.reuse_allocator.GetAllocated() +
           audio_pool_.reuse_allocator.GetAllocated() + heap_allocated_bytes_;
  }

  void SetSuspended(bool is_suspended) override {
    primary_pool_.reuse_allocator.SetSuspended(is_suspended);
    audio_pool_.reuse_allocator.SetSuspended(is_suspended);
  }

  void DecommitAllDecommitableBlocks(bool include_retained_blocks) override {
    primary_pool_.reuse_allocator.DecommitAllDecommitableBlocks(
        include_retained_blocks);
    audio_pool_.reuse_allocator.DecommitAllDecommitableBlocks(
        include_retained_blocks);
  }

  bool TryToDecommitOneBlock() override {
    return primary_pool_.reuse_allocator.TryToDecommitOneBlock() ||
           audio_pool_.reuse_allocator.TryToDecommitOneBlock();
  }

 private:
  struct Pool {
    Pool(size_t initial_capacity, size_t allocation_increment)
        : fallback_allocator(/*enable_decommit=*/false,
                             /*enable_page_alignment=*/false),
          reuse_allocator(&fallback_allocator,
                          initial_capacity,
                          kDefaultSmallAllocationThreshold,
                          allocation_increment) {}

    explicit Pool(const ExperimentConfig& config)
        : fallback_allocator(config.enable_decommit_on_idle ||
                                 config.enable_decommit_only_on_memory_pressure,
                             config.allocate_with_page_alignment),
          reuse_allocator(&fallback_allocator,
                          config.initial_capacity,
                          config.small_allocation_threshold,
                          config.allocation_increment,
                          config.enable_decommit_on_idle,
                          config.retain_blocks,
                          config.conservative_decommit_blocks,
                          config.aggressive_decommit_on_suspend,
                          config.memset_on_reclaim,
                          config.mark_as_cold_on_reclaim,
                          config.enable_decommit_only_on_memory_pressure) {}

    // `fallback_allocator` must be declared before `reuse_allocator` so it
    // outlives the reuse allocator during teardown.
    StarboardMemoryAllocator fallback_allocator;
    starboard::BidirectionalFitReuseAllocator<ReuseAllocatorBase>
        reuse_allocator;
  };

  enum class TargetPool {
    kPrimaryPool,
    kAudioPool,
    kDefaultHeap,
  };

  static bool IsPartitioned(const PoolConfig& pool_config) {
    return pool_config.audio_routing != AudioRouting::kSharedPool ||
           pool_config.min_pool_allocation_size > 0 ||
           pool_config.max_pool_allocation_size > 0;
  }

  static ExperimentConfig MakeAudioPoolConfig(const ExperimentConfig& config) {
    ExperimentConfig audio_config = config;
    // Start with zero initial capacity so Home/idle RSS does not increase
    // before audio playback starts.
    audio_config.initial_capacity = 0;
    audio_config.allocation_increment =
        config.pool_config.audio_allocation_unit;
    // Cap audio retain/conservative windows so decommit retention is not
    // doubled across pools.
    audio_config.retain_blocks = std::min<size_t>(config.retain_blocks, 1u);
    audio_config.conservative_decommit_blocks =
        std::min<size_t>(config.conservative_decommit_blocks, 1u);
    return audio_config;
  }

  TargetPool ResolveTarget(DemuxerStream::Type type, size_t size) const {
    const PoolConfig& pool_config = config_.pool_config;
    if (pool_config.audio_routing == AudioRouting::kDefaultHeap &&
        type == DemuxerStream::AUDIO) {
      return TargetPool::kDefaultHeap;
    }
    if (pool_config.min_pool_allocation_size > 0 &&
        size <= pool_config.min_pool_allocation_size) {
      return TargetPool::kDefaultHeap;
    }
    if (pool_config.max_pool_allocation_size > 0 &&
        size > pool_config.max_pool_allocation_size) {
      return TargetPool::kDefaultHeap;
    }
    if (pool_config.audio_routing == AudioRouting::kSeparatePool &&
        type == DemuxerStream::AUDIO) {
      return TargetPool::kAudioPool;
    }
    return TargetPool::kPrimaryPool;
  }

  const ExperimentConfig config_;
  const bool is_partitioned_;
  size_t heap_allocated_bytes_ = 0;
  Pool primary_pool_;
  // Keep `audio_pool_` below `primary_pool_` to minimize cache impact when
  // unused.
  Pool audio_pool_;
};

}  // namespace media

#endif  // MEDIA_STARBOARD_BIDIRECTIONAL_FIT_DECODER_BUFFER_ALLOCATOR_STRATEGY_H_
