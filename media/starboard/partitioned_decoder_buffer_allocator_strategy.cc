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

#include <algorithm>
#include <cstdlib>
#include <utility>

#include "base/check.h"
#include "base/check_op.h"

namespace media {

using AudioRouting = DecoderBufferAllocator::Strategy::AudioRouting;

PartitionedDecoderBufferAllocatorStrategy::
    PartitionedDecoderBufferAllocatorStrategy(
        const DecoderBufferAllocator::Strategy::PoolConfig& pool_config,
        std::unique_ptr<DecoderBufferAllocator::Strategy> video_strategy,
        StrategyFactory audio_strategy_factory)
    : pool_config_(pool_config),
      video_strategy_(std::move(video_strategy)),
      audio_strategy_factory_(std::move(audio_strategy_factory)) {
  CHECK(video_strategy_);
  DCHECK(pool_config_.audio_routing != AudioRouting::kSharedPool ||
         pool_config_.min_pool_allocation_size > 0 ||
         pool_config_.max_pool_allocation_size > 0);
  if (pool_config_.audio_routing == AudioRouting::kSeparatePool) {
    CHECK(audio_strategy_factory_);
  }
}

PartitionedDecoderBufferAllocatorStrategy::
    ~PartitionedDecoderBufferAllocatorStrategy() {
  DCHECK_EQ(heap_allocated_bytes_, 0u);
#if DCHECK_IS_ON()
  DCHECK_EQ(heap_allocation_count_, 0u);
#endif  // DCHECK_IS_ON()
}

void* PartitionedDecoderBufferAllocatorStrategy::Allocate(
    DemuxerStream::Type type,
    size_t size) {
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
      EnsureAudioStrategyCreated();
      return audio_strategy_->Allocate(type, size);
    case TargetPool::kVideoPool:
      return video_strategy_->Allocate(type, size);
  }
}

void PartitionedDecoderBufferAllocatorStrategy::Free(DemuxerStream::Type type,
                                                     void* memory,
                                                     size_t size) {
  if (!memory) {
    DCHECK_EQ(size, 0u);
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
      std::free(memory);
      return;
    }
    case TargetPool::kAudioPool:
      CHECK(audio_strategy_);
      audio_strategy_->Free(type, memory, size);
      return;
    case TargetPool::kVideoPool:
      video_strategy_->Free(type, memory, size);
      return;
  }
}

size_t PartitionedDecoderBufferAllocatorStrategy::GetCapacity() const {
  return video_strategy_->GetCapacity() +
         (audio_strategy_ ? audio_strategy_->GetCapacity() : 0) +
         heap_allocated_bytes_;
}

size_t PartitionedDecoderBufferAllocatorStrategy::GetAllocated() const {
  return video_strategy_->GetAllocated() +
         (audio_strategy_ ? audio_strategy_->GetAllocated() : 0) +
         heap_allocated_bytes_;
}

void PartitionedDecoderBufferAllocatorStrategy::SetSuspended(
    bool is_suspended) {
  is_suspended_ = is_suspended;
  video_strategy_->SetSuspended(is_suspended);
  if (audio_strategy_) {
    audio_strategy_->SetSuspended(is_suspended);
  }
}

void PartitionedDecoderBufferAllocatorStrategy::DecommitAllDecommitableBlocks(
    bool include_retained_blocks) {
  video_strategy_->DecommitAllDecommitableBlocks(include_retained_blocks);
  if (audio_strategy_) {
    audio_strategy_->DecommitAllDecommitableBlocks(include_retained_blocks);
  }
}

bool PartitionedDecoderBufferAllocatorStrategy::TryToDecommitOneBlock() {
  if (video_strategy_->TryToDecommitOneBlock()) {
    return true;
  }
  return audio_strategy_ && audio_strategy_->TryToDecommitOneBlock();
}

PartitionedDecoderBufferAllocatorStrategy::TargetPool
PartitionedDecoderBufferAllocatorStrategy::ResolveTarget(
    DemuxerStream::Type type,
    size_t size) const {
  if (pool_config_.audio_routing == AudioRouting::kDefaultHeap &&
      type == DemuxerStream::AUDIO) {
    return TargetPool::kDefaultHeap;
  }
  if (pool_config_.min_pool_allocation_size > 0 &&
      size <= pool_config_.min_pool_allocation_size) {
    return TargetPool::kDefaultHeap;
  }
  if (pool_config_.max_pool_allocation_size > 0 &&
      size > pool_config_.max_pool_allocation_size) {
    return TargetPool::kDefaultHeap;
  }
  if (pool_config_.audio_routing == AudioRouting::kSeparatePool &&
      type == DemuxerStream::AUDIO) {
    return TargetPool::kAudioPool;
  }
  return TargetPool::kVideoPool;
}

void PartitionedDecoderBufferAllocatorStrategy::EnsureAudioStrategyCreated() {
  if (audio_strategy_) {
    return;
  }
  CHECK(audio_strategy_factory_);
  audio_strategy_ = std::move(audio_strategy_factory_).Run();
  CHECK(audio_strategy_);
  if (is_suspended_) {
    audio_strategy_->SetSuspended(true);
  }
}

}  // namespace media
