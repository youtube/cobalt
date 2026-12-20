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

#include "starboard/common/reuse_allocator_base.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <utility>

#include "starboard/common/check_op.h"
#include "starboard/common/log.h"
#include "starboard/common/memory.h"
#include "starboard/common/time.h"

namespace starboard {

void ReuseAllocatorBase::SetSuspended(bool is_suspended) {
  if (is_suspended_ == is_suspended) {
    return;
  }
  is_suspended_ = is_suspended;
  if (is_suspended_) {
    DecommitAllDecommitableBlocks();
  }
}

ReuseAllocatorBase::ReuseAllocatorBase(Allocator* fallback_allocator,
                                       size_t max_capacity,
                                       size_t retain_blocks,
                                       size_t conservative_decommit_blocks,
                                       bool aggressive_decommit_on_suspend,
                                       bool memset_on_reclaim,
                                       bool mark_as_cold_on_reclaim,
                                       int64_t decommit_grace_delay_us)
    : fallback_allocator_(fallback_allocator),
      max_capacity_(max_capacity),
      retain_blocks_(retain_blocks),
      conservative_decommit_blocks_(conservative_decommit_blocks),
      aggressive_decommit_on_suspend_(aggressive_decommit_on_suspend),
      memset_on_reclaim_(memset_on_reclaim),
      mark_as_cold_on_reclaim_(mark_as_cold_on_reclaim),
      decommit_grace_delay_us_(std::max<int64_t>(0, decommit_grace_delay_us)) {
  SB_DCHECK(fallback_allocator_);
}

ReuseAllocatorBase::~ReuseAllocatorBase() {
  for (const auto& fallback_allocation : fallback_allocations_) {
    fallback_allocator_->Free(fallback_allocation.address);
  }
}

void ReuseAllocatorBase::DecommitAllDecommitableBlocks(
    bool include_retained_blocks) {
  if ((is_suspended_ && aggressive_decommit_on_suspend_) ||
      include_retained_blocks) {
    // Aggressively decommit all idle blocks (including retained and
    // lazily-freed blocks) with MADV_DONTNEED (kAggressive). This
    // instantly drops the process RSS to prevent the OS Out-Of-Memory killer
    // from terminating the app in background/suspended states.
    for (auto& fallback_block : fallback_allocations_) {
      if (fallback_block.state != kActiveInUse &&
          fallback_block.state != kIdleDecommitted) {
        fallback_allocator_->Decommit(fallback_block.address,
                                      fallback_block.size,
                                      DecommitMode::kAggressive);
        fallback_block.state = kIdleDecommitted;
      }
    }
    has_pending_decommits_ = false;
  } else {
    if (!has_pending_decommits_) {
      return;
    }
    for (auto it = fallback_allocations_.rbegin();
         it != fallback_allocations_.rend(); ++it) {
      if (it->state == kIdlePendingDecommit) {
        fallback_allocator_->Decommit(it->address, it->size,
                                      DecommitMode::kAggressive);
        it->state = kIdleDecommitted;
      } else if (it->state == kIdlePendingFree) {
        fallback_allocator_->Decommit(it->address, it->size,
                                      DecommitMode::kConservative);
        it->state = kIdleFreed;
      }
    }
    has_pending_decommits_ = false;
  }
}

std::pair<void*, intptr_t> ReuseAllocatorBase::AllocateFallbackBlock(
    size_t* size_to_try,
    size_t alignment) {
  SB_DCHECK(size_to_try);
  SB_DCHECK_GT(*size_to_try, 0U);

  for (size_t i = 0; i < fallback_allocations_.size(); ++i) {
    auto& fallback_block = fallback_allocations_[i];
    if (fallback_block.state != kActiveInUse &&
        fallback_block.size >= *size_to_try &&
        MemoryIsAligned(fallback_block.address, alignment)) {
      fallback_block.state = kActiveInUse;
      decommit_grace_end_us_ =
          CurrentMonotonicTime() + decommit_grace_delay_us_;
      *size_to_try = fallback_block.size;
      return {fallback_block.address, static_cast<intptr_t>(i)};
    }
  }

  if (max_capacity_ && capacity_ + *size_to_try > max_capacity_) {
    return {nullptr, -1};
  }

  void* ptr = fallback_allocator_->AllocateForAlignment(size_to_try, alignment);
  if (ptr != nullptr) {
    intptr_t index = static_cast<intptr_t>(fallback_allocations_.size());
    fallback_allocations_.emplace_back(ptr, *size_to_try);
    capacity_ += *size_to_try;
    decommit_grace_end_us_ = CurrentMonotonicTime() + decommit_grace_delay_us_;
    return {ptr, index};
  }
  return {nullptr, -1};
}

void ReuseAllocatorBase::ReclaimFallbackBlocks() {
  SB_LOG(INFO) << "Allocator reached idle state, reclaiming "
               << fallback_allocations_.size() << " fallback allocations.";
  decommit_grace_end_us_ = CurrentMonotonicTime() + decommit_grace_delay_us_;
  has_pending_decommits_ = false;
  for (size_t i = 0; i < fallback_allocations_.size(); ++i) {
    auto& fallback_block = fallback_allocations_[i];

    // Do nothing if the block has already been decommitted or freed.
    if (fallback_block.state == kIdleDecommitted ||
        fallback_block.state == kIdleFreed) {
      continue;
    }

    // Skip zeroing or marking cold if `DecommitAllDecommitableBlocks()` below
    // is about to discard the block immediately with MADV_DONTNEED.
    const bool will_aggressively_decommit_now =
        is_suspended_ && (aggressive_decommit_on_suspend_ ||
                          i >= retain_blocks_ + conservative_decommit_blocks_);
    if (fallback_block.state == kActiveInUse &&
        !will_aggressively_decommit_now) {
      if (memset_on_reclaim_) {
        memset(fallback_block.address, 0, fallback_block.size);
      }
      if (mark_as_cold_on_reclaim_) {
        fallback_allocator_->Decommit(fallback_block.address,
                                      fallback_block.size, DecommitMode::kCold);
      }
    }
    if (i < retain_blocks_) {
      fallback_block.state = kIdleRetained;
    } else if (i < retain_blocks_ + conservative_decommit_blocks_) {
      fallback_block.state = kIdlePendingFree;
      has_pending_decommits_ = true;
    } else {
      fallback_block.state = kIdlePendingDecommit;
      has_pending_decommits_ = true;
    }
  }
  if (is_suspended_) {
    DecommitAllDecommitableBlocks();
  }
}

// TODO(b/454441375): Move this to be in sync with the declaration order.
void ReuseAllocatorBase::TryToDecommitOneBlock(int64_t now_us) {
  if (!has_pending_decommits_ || now_us < decommit_grace_end_us_) {
    return;
  }
  for (auto it = fallback_allocations_.rbegin();
       it != fallback_allocations_.rend(); ++it) {
    if (it->state == kIdlePendingDecommit) {
      fallback_allocator_->Decommit(it->address, it->size,
                                    DecommitMode::kAggressive);
      it->state = kIdleDecommitted;
      return;
    }
    if (it->state == kIdlePendingFree) {
      fallback_allocator_->Decommit(it->address, it->size,
                                    DecommitMode::kConservative);
      it->state = kIdleFreed;
      return;
    }
  }
  has_pending_decommits_ = false;
}

void ReuseAllocatorBase::DecommitFreeSpans(size_t /*retain_bytes*/,
                                           size_t /*min_span_bytes*/,
                                           bool /*ignore_grace_delay*/,
                                           int64_t /*now_us*/) {}

void ReuseAllocatorBase::DecommitMemoryRange(void* address,
                                             size_t size,
                                             DecommitMode mode) {
  if (!address || size == 0) {
    return;
  }
  const uintptr_t range_start = reinterpret_cast<uintptr_t>(address);
  const uintptr_t range_end = range_start + size;
  for (const auto& fallback_block : fallback_allocations_) {
    if (fallback_block.state != kActiveInUse) {
      continue;
    }
    const uintptr_t block_start =
        reinterpret_cast<uintptr_t>(fallback_block.address);
    const uintptr_t block_end = block_start + fallback_block.size;
    const uintptr_t sub_start = std::max(range_start, block_start);
    const uintptr_t sub_end = std::min(range_end, block_end);
    if (sub_start < sub_end) {
      fallback_allocator_->Decommit(reinterpret_cast<void*>(sub_start),
                                    static_cast<size_t>(sub_end - sub_start),
                                    mode);
    }
  }
}

}  // namespace starboard
