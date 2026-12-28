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

#ifndef MEDIA_STARBOARD_PARTITIONED_DECODER_BUFFER_ALLOCATOR_STRATEGY_H_
#define MEDIA_STARBOARD_PARTITIONED_DECODER_BUFFER_ALLOCATOR_STRATEGY_H_

#include <cstddef>
#include <memory>

#include "base/dcheck_is_on.h"
#include "base/functional/callback.h"
#include "media/base/demuxer_stream.h"
#include "media/starboard/decoder_buffer_allocator.h"

namespace media {

// Routes DecoderBuffer allocations across a primary reuse pool (video and
// unclassified streams), an optional lazy-initialized audio reuse pool, and
// the default process heap.
//
// Reason for existence: Reduces audio/video buffer interleaving and pool
// fragmentation by isolating audio buffers or out-of-range sizes from the
// primary pool. DecoderBufferAllocator instantiates this strategy only when
// partitioning (separate audio pool, audio-on-heap, or size-range bounds) is
// configured; default single-pool behavior routes directly to
// DefaultReuseAllocatorStrategy.
//
// Expected lifetime and ownership: Instantiated and owned by
// DecoderBufferAllocator as its active Strategy, and destroyed when the
// allocator tears down or switches strategies after all allocations drain.
//
// Threading model: Not thread-safe. Callers must serialize all accesses
// externally (DecoderBufferAllocator guards calls with its internal lock).
class PartitionedDecoderBufferAllocatorStrategy
    : public DecoderBufferAllocator::Strategy {
 public:
  using StrategyFactory =
      base::OnceCallback<std::unique_ptr<DecoderBufferAllocator::Strategy>()>;

  PartitionedDecoderBufferAllocatorStrategy(
      const DecoderBufferAllocator::Strategy::PoolConfig& pool_config,
      std::unique_ptr<DecoderBufferAllocator::Strategy> video_strategy,
      StrategyFactory audio_strategy_factory = {});
  ~PartitionedDecoderBufferAllocatorStrategy() override;

  PartitionedDecoderBufferAllocatorStrategy(
      const PartitionedDecoderBufferAllocatorStrategy&) = delete;
  PartitionedDecoderBufferAllocatorStrategy& operator=(
      const PartitionedDecoderBufferAllocatorStrategy&) = delete;

  // DecoderBufferAllocator::Strategy overrides.
  void* Allocate(DemuxerStream::Type type, size_t size) override;
  void Free(DemuxerStream::Type type, void* memory, size_t size) override;
  size_t GetCapacity() const override;
  size_t GetAllocated() const override;
  void SetSuspended(bool is_suspended) override;
  void DecommitAllDecommitableBlocks(bool include_retained_blocks) override;
  bool TryToDecommitOneBlock() override;

 private:
  enum class TargetPool {
    kVideoPool,
    kAudioPool,
    kDefaultHeap,
  };

  TargetPool ResolveTarget(DemuxerStream::Type type, size_t size) const;
  void EnsureAudioStrategyCreated();

  const DecoderBufferAllocator::Strategy::PoolConfig pool_config_;
  std::unique_ptr<DecoderBufferAllocator::Strategy> video_strategy_;
  StrategyFactory audio_strategy_factory_;
  std::unique_ptr<DecoderBufferAllocator::Strategy> audio_strategy_;
  bool is_suspended_ = false;
  size_t heap_allocated_bytes_ = 0;
#if DCHECK_IS_ON()
  size_t heap_allocation_count_ = 0;
#endif  // DCHECK_IS_ON()
};

}  // namespace media

#endif  // MEDIA_STARBOARD_PARTITIONED_DECODER_BUFFER_ALLOCATOR_STRATEGY_H_
