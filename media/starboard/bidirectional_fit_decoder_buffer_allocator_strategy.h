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
#include <memory>

#include "base/check.h"
#include "base/check_op.h"
#include "base/dcheck_is_on.h"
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
        video_pool_(initial_capacity, allocation_increment) {}

  // Constructs a strategy with explicit decommit, threshold, and pool
  // partitioning configurations.
  explicit BidirectionalFitDecoderBufferAllocatorStrategy(
      const ExperimentConfig& config)
      : config_(config),
        is_partitioned_(IsPartitioned(config.pool_config)),
        video_pool_(config) {}

  ~BidirectionalFitDecoderBufferAllocatorStrategy() override {
    DCHECK_EQ(heap_allocated_bytes_, 0u);
#if DCHECK_IS_ON()
    DCHECK_EQ(heap_allocation_count_, 0u);
#endif  // DCHECK_IS_ON()
  }

  void* Allocate(DemuxerStream::Type type, size_t size) override {
    if (!is_partitioned_) {
      return video_pool_.reuse_allocator.Allocate(size);
    }

    switch (ResolveTarget(type, size)) {
      case TargetPool::kDefaultHeap: {
        // Reserve at least 1 byte so 0-byte requests return a non-null pointer
        // and keep GetAllocated() > 0 while any heap allocation is live.
        const size_t allocation_size = std::max<size_t>(size, 1u);
        void* memory = std::malloc(allocation_size);
        if (memory) {
          heap_allocated_bytes_ += allocation_size;
#if DCHECK_IS_ON()
          ++heap_allocation_count_;
#endif  // DCHECK_IS_ON()
        }
        return memory;
      }
      case TargetPool::kAudioPool:
        EnsureAudioPoolCreated();
        return audio_pool_->reuse_allocator.Allocate(size);
      case TargetPool::kVideoPool:
        return video_pool_.reuse_allocator.Allocate(size);
    }
  }

  void Free(DemuxerStream::Type type, void* p, size_t size) override {
    if (!p) {
      DCHECK_EQ(size, 0u);
      return;
    }

    if (!is_partitioned_) {
      video_pool_.reuse_allocator.Free(p);
      return;
    }

    switch (ResolveTarget(type, size)) {
      case TargetPool::kDefaultHeap: {
        const size_t allocation_size = std::max<size_t>(size, 1u);
        DCHECK_GE(heap_allocated_bytes_, allocation_size);
        heap_allocated_bytes_ -= allocation_size;
#if DCHECK_IS_ON()
        DCHECK_GT(heap_allocation_count_, 0u);
        --heap_allocation_count_;
#endif  // DCHECK_IS_ON()
        std::free(p);
        return;
      }
      case TargetPool::kAudioPool:
        CHECK(audio_pool_);
        audio_pool_->reuse_allocator.Free(p);
        return;
      case TargetPool::kVideoPool:
        video_pool_.reuse_allocator.Free(p);
        return;
    }
  }

  size_t GetCapacity() const override {
    return video_pool_.reuse_allocator.GetCapacity() +
           (audio_pool_ ? audio_pool_->reuse_allocator.GetCapacity() : 0) +
           heap_allocated_bytes_;
  }

  size_t GetAllocated() const override {
    return video_pool_.reuse_allocator.GetAllocated() +
           (audio_pool_ ? audio_pool_->reuse_allocator.GetAllocated() : 0) +
           heap_allocated_bytes_;
  }

  void SetSuspended(bool is_suspended) override {
    is_suspended_ = is_suspended;
    video_pool_.reuse_allocator.SetSuspended(is_suspended);
    if (audio_pool_) {
      audio_pool_->reuse_allocator.SetSuspended(is_suspended);
    }
  }

  void DecommitAllDecommitableBlocks(bool include_retained_blocks) override {
    video_pool_.reuse_allocator.DecommitAllDecommitableBlocks(
        include_retained_blocks);
    if (audio_pool_) {
      audio_pool_->reuse_allocator.DecommitAllDecommitableBlocks(
          include_retained_blocks);
    }
  }

  bool TryToDecommitOneBlock() override {
    if (video_pool_.reuse_allocator.TryToDecommitOneBlock()) {
      return true;
    }
    return audio_pool_ && audio_pool_->reuse_allocator.TryToDecommitOneBlock();
  }

  bool HasAudioPoolForTesting() const { return audio_pool_ != nullptr; }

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
    kVideoPool,
    kAudioPool,
    kDefaultHeap,
  };

  static bool IsPartitioned(const PoolConfig& pool_config) {
    return pool_config.audio_routing != AudioRouting::kSharedPool ||
           pool_config.min_pool_allocation_size > 0 ||
           pool_config.max_pool_allocation_size > 0;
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
    return TargetPool::kVideoPool;
  }

  void EnsureAudioPoolCreated() {
    if (audio_pool_) {
      return;
    }
    ExperimentConfig audio_config = config_;
    // Allocate the audio pool and its bookkeeping lazily on the first audio
    // buffer so Home/idle RSS does not increase before playback starts.
    audio_config.initial_capacity = 0;
    audio_config.allocation_increment =
        config_.pool_config.audio_allocation_unit;
    // Cap audio retain/conservative windows so decommit retention is not
    // doubled across pools.
    audio_config.retain_blocks = std::min<size_t>(config_.retain_blocks, 1u);
    audio_config.conservative_decommit_blocks =
        std::min<size_t>(config_.conservative_decommit_blocks, 1u);
    audio_pool_ = std::make_unique<Pool>(audio_config);
    if (is_suspended_) {
      audio_pool_->reuse_allocator.SetSuspended(true);
    }
  }

  const ExperimentConfig config_;
  const bool is_partitioned_;
  Pool video_pool_;
  std::unique_ptr<Pool> audio_pool_;
  bool is_suspended_ = false;
  size_t heap_allocated_bytes_ = 0;
#if DCHECK_IS_ON()
  size_t heap_allocation_count_ = 0;
#endif  // DCHECK_IS_ON()
};

}  // namespace media

#endif  // MEDIA_STARBOARD_BIDIRECTIONAL_FIT_DECODER_BUFFER_ALLOCATOR_STRATEGY_H_
