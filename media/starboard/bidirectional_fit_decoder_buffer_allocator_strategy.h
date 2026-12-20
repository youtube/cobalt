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

#include <cstddef>
#include <cstdint>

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
      : fallback_allocator_(/*enable_decommit_on_idle=*/false,
                            /*enable_page_alignment=*/false),
        bidirectional_fit_allocator_(&fallback_allocator_,
                                     initial_capacity,
                                     kSmallAllocationThreshold,
                                     allocation_increment) {}

  // Constructs a strategy with explicit decommit configurations.
  explicit BidirectionalFitDecoderBufferAllocatorStrategy(
      const DecoderBufferAllocator::Strategy::ExperimentConfig& config)
      : fallback_allocator_(config.enable_decommit_on_idle ||
                                config.enable_decommit_only_on_memory_pressure,
                            config.allocate_with_page_alignment),
        bidirectional_fit_allocator_(
            &fallback_allocator_,
            config.initial_capacity,
            kSmallAllocationThreshold,
            config.allocation_increment,
            config.enable_decommit_on_idle,
            config.retain_blocks,
            config.conservative_decommit_blocks,
            config.aggressive_decommit_on_suspend,
            config.memset_on_reclaim,
            config.mark_as_cold_on_reclaim,
            config.enable_decommit_only_on_memory_pressure,
            config.decommit_grace_delay_us) {}

  void* Allocate(DemuxerStream::Type type, size_t size) override {
    return bidirectional_fit_allocator_.Allocate(size);
  }
  void Free(DemuxerStream::Type type, void* p) override {
    bidirectional_fit_allocator_.Free(p);
  }

  size_t GetCapacity() const override {
    return bidirectional_fit_allocator_.GetCapacity();
  }

  size_t GetAllocated() const override {
    return bidirectional_fit_allocator_.GetAllocated();
  }

  void SetSuspended(bool is_suspended) override {
    bidirectional_fit_allocator_.SetSuspended(is_suspended);
  }

  void DecommitAllDecommitableBlocks(bool include_retained_blocks) override {
    bidirectional_fit_allocator_.DecommitAllDecommitableBlocks(
        include_retained_blocks);
  }

  void TryToDecommitOneBlock() override {
    bidirectional_fit_allocator_.TryToDecommitOneBlock();
  }

  void DecommitFreeSpans(size_t retain_bytes,
                         size_t min_span_bytes,
                         bool ignore_grace_delay,
                         int64_t now_us) override {
    bidirectional_fit_allocator_.DecommitFreeSpans(retain_bytes, min_span_bytes,
                                                   ignore_grace_delay, now_us);
  }

 private:
  // Used to determine if the memory allocated is large. The underlying logic
  // can be different.
  static constexpr size_t kSmallAllocationThreshold = 512;

  StarboardMemoryAllocator fallback_allocator_;
  starboard::BidirectionalFitReuseAllocator<ReuseAllocatorBase>
      bidirectional_fit_allocator_;
};

}  // namespace media

#endif  // MEDIA_STARBOARD_BIDIRECTIONAL_FIT_DECODER_BUFFER_ALLOCATOR_STRATEGY_H_
