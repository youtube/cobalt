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
                                       bool mark_as_cold_on_reclaim)
    : fallback_allocator_(fallback_allocator),
      max_capacity_(max_capacity),
      retain_blocks_(retain_blocks),
      conservative_decommit_blocks_(conservative_decommit_blocks),
      aggressive_decommit_on_suspend_(aggressive_decommit_on_suspend),
      memset_on_reclaim_(memset_on_reclaim),
      mark_as_cold_on_reclaim_(mark_as_cold_on_reclaim) {
  SB_DCHECK(fallback_allocator_);
}

ReuseAllocatorBase::~ReuseAllocatorBase() {
  for (const auto& fallback_allocation : fallback_allocations_) {
    if (fallback_allocation.address != nullptr) {
      fallback_allocator_->Free(fallback_allocation.address);
    }
  }
}

void ReuseAllocatorBase::DecommitAllDecommitableBlocks(
    bool include_retained_blocks) {
  if (release_empty_fallback_blocks_) {
    FlushPendingFrees(CurrentMonotonicTime());
    if (has_pending_releases_) {
      for (size_t i = fallback_allocations_.size(); i > 0; --i) {
        if (fallback_allocations_[i - 1].state == kIdlePendingRelease) {
          ReleaseFallbackBlock(static_cast<intptr_t>(i - 1));
        }
      }
      has_pending_releases_ = false;
    }
  }

  if ((is_suspended_ && aggressive_decommit_on_suspend_) ||
      include_retained_blocks) {
    // Aggressively decommit all idle blocks (including retained and
    // lazily-freed blocks) with MADV_DONTNEED (kAggressive). This
    // instantly drops the process RSS to prevent the OS Out-Of-Memory killer
    // from terminating the app in background/suspended states.
    for (auto& fallback_block : fallback_allocations_) {
      if (fallback_block.address != nullptr &&
          fallback_block.state != kActiveInUse &&
          fallback_block.state != kIdleDecommitted &&
          fallback_block.state != kReleased) {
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
      if (it->address == nullptr) {
        continue;
      }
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

  // Prefer reusing an idle block that is still committed in RAM (zero page
  // faults) before reusing a decommitted block or allocating from the OS.
  size_t decommitted_candidate = fallback_allocations_.size();
  for (size_t i = 0; i < fallback_allocations_.size(); ++i) {
    auto& fallback_block = fallback_allocations_[i];
    if (fallback_block.address == nullptr ||
        fallback_block.state == kActiveInUse ||
        fallback_block.state == kReleased ||
        fallback_block.size < *size_to_try ||
        !MemoryIsAligned(fallback_block.address, alignment)) {
      continue;
    }
    if (fallback_block.state == kIdleFreed ||
        fallback_block.state == kIdleDecommitted) {
      if (decommitted_candidate == fallback_allocations_.size()) {
        decommitted_candidate = i;
      }
      continue;
    }
    fallback_block.state = kActiveInUse;
    fallback_block.idle_since_us = 0;
    decommit_grace_end_us_ = CurrentMonotonicTime() + kDecommitGraceDelayUs;
    *size_to_try = fallback_block.size;
    return {fallback_block.address, static_cast<intptr_t>(i)};
  }

  if (decommitted_candidate < fallback_allocations_.size()) {
    auto& fallback_block = fallback_allocations_[decommitted_candidate];
    fallback_block.state = kActiveInUse;
    fallback_block.idle_since_us = 0;
    decommit_grace_end_us_ = CurrentMonotonicTime() + kDecommitGraceDelayUs;
    *size_to_try = fallback_block.size;
    return {fallback_block.address,
            static_cast<intptr_t>(decommitted_candidate)};
  }

  if (max_capacity_ && capacity_ + *size_to_try > max_capacity_) {
    return {nullptr, -1};
  }

  void* ptr = fallback_allocator_->AllocateForAlignment(size_to_try, alignment);
  if (ptr != nullptr) {
    capacity_ += *size_to_try;
    decommit_grace_end_us_ = CurrentMonotonicTime() + kDecommitGraceDelayUs;
    for (size_t i = 0; i < fallback_allocations_.size(); ++i) {
      if (fallback_allocations_[i].address == nullptr) {
        fallback_allocations_[i].address = ptr;
        fallback_allocations_[i].size = *size_to_try;
        fallback_allocations_[i].state = kActiveInUse;
        fallback_allocations_[i].idle_since_us = 0;
        return {ptr, static_cast<intptr_t>(i)};
      }
    }
    intptr_t index = static_cast<intptr_t>(fallback_allocations_.size());
    fallback_allocations_.emplace_back(ptr, *size_to_try);
    return {ptr, index};
  }
  return {nullptr, -1};
}

void ReuseAllocatorBase::ReclaimFallbackBlocks() {
  SB_LOG(INFO) << "Allocator reached idle state, reclaiming "
               << fallback_allocations_.size() << " fallback allocations.";
  decommit_grace_end_us_ = CurrentMonotonicTime() + kDecommitGraceDelayUs;
  has_pending_decommits_ = false;
  size_t seen_non_null = 0;
  for (size_t i = 0; i < fallback_allocations_.size(); ++i) {
    auto& fallback_block = fallback_allocations_[i];
    if (fallback_block.address == nullptr ||
        fallback_block.state == kReleased) {
      continue;
    }
    const size_t slot_rank = seen_non_null++;

    // Do nothing if the block has already been decommitted or freed.
    if (fallback_block.state == kIdleDecommitted ||
        fallback_block.state == kIdleFreed) {
      continue;
    }

    // Skip zeroing or marking cold if `DecommitAllDecommitableBlocks()` below
    // is about to discard the block immediately with MADV_DONTNEED.
    const bool will_aggressively_decommit_now =
        is_suspended_ &&
        (aggressive_decommit_on_suspend_ ||
         slot_rank >= retain_blocks_ + conservative_decommit_blocks_);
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
    if (slot_rank < retain_blocks_) {
      fallback_block.state = kIdleRetained;
    } else if (slot_rank < retain_blocks_ + conservative_decommit_blocks_) {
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

bool ReuseAllocatorBase::IsFullFallbackBlock(intptr_t fallback_index,
                                             const void* address,
                                             size_t size) const {
  if (!IsValidFallbackIndex(fallback_index)) {
    return false;
  }
  const auto& fb = fallback_allocations_[static_cast<size_t>(fallback_index)];
  return fb.address != nullptr && fb.state == kActiveInUse &&
         fb.address == address && fb.size == size;
}

void ReuseAllocatorBase::ReleaseFallbackBlock(intptr_t fallback_index) {
  if (!IsValidFallbackIndex(fallback_index)) {
    return;
  }
  auto& fb = fallback_allocations_[static_cast<size_t>(fallback_index)];
  if (fb.address == nullptr || fb.state == kReleased) {
    return;
  }
  fallback_allocator_->Decommit(fb.address, fb.size, DecommitMode::kAggressive);
  fallback_allocator_->Free(fb.address);
  SB_DCHECK_LE(fb.size, capacity_);
  capacity_ -= fb.size;
  fb.address = nullptr;
  fb.size = 0;
  fb.state = kReleased;
  fb.idle_since_us = 0;
}

void ReuseAllocatorBase::StageFallbackBlockForRelease(intptr_t fallback_index,
                                                      int64_t now_us) {
  if (!IsValidFallbackIndex(fallback_index)) {
    return;
  }
  auto& fb = fallback_allocations_[static_cast<size_t>(fallback_index)];
  if (fb.address == nullptr || fb.state == kReleased) {
    return;
  }
  if (per_block_release_grace_us_ <= 0 || is_suspended_) {
    ReleaseFallbackBlock(fallback_index);
    return;
  }
  fb.state = kIdlePendingRelease;
  fb.idle_since_us = now_us;
  has_pending_releases_ = true;
}

size_t ReuseAllocatorBase::ReleaseExpiredFallbackBlocks(int64_t now_us) {
  if (!has_pending_releases_) {
    return 0;
  }
  bool any_remaining = false;
  size_t released = 0;
  for (size_t i = fallback_allocations_.size(); i > 0; --i) {
    auto& fb = fallback_allocations_[i - 1];
    if (fb.address == nullptr || fb.state != kIdlePendingRelease) {
      continue;
    }
    if (now_us >= fb.idle_since_us &&
        now_us - fb.idle_since_us >= per_block_release_grace_us_) {
      ReleaseFallbackBlock(static_cast<intptr_t>(i - 1));
      ++released;
    } else {
      any_remaining = true;
    }
  }
  has_pending_releases_ = any_remaining;
  return released;
}

void ReuseAllocatorBase::ReleaseIdleFallbackBlocks(int64_t now_us) {
  decommit_grace_end_us_ = now_us + kDecommitGraceDelayUs;
  has_pending_decommits_ = false;
  bool any_pending_releases = false;
  size_t retained = 0;
  for (size_t i = 0; i < fallback_allocations_.size(); ++i) {
    auto& fb = fallback_allocations_[i];
    if (fb.address == nullptr || fb.state == kReleased) {
      continue;
    }
    if (retained < retain_blocks_) {
      if (is_suspended_ && aggressive_decommit_on_suspend_ &&
          fb.state != kIdleDecommitted) {
        fallback_allocator_->Decommit(fb.address, fb.size,
                                      DecommitMode::kAggressive);
        fb.state = kIdleDecommitted;
      } else if (fb.state != kIdleDecommitted) {
        fb.state = kIdleRetained;
      }
      fb.idle_since_us = 0;
      ++retained;
    } else if (per_block_release_grace_us_ <= 0 || is_suspended_) {
      ReleaseFallbackBlock(static_cast<intptr_t>(i));
    } else if (fb.state == kIdlePendingRelease) {
      if (now_us >= fb.idle_since_us &&
          now_us - fb.idle_since_us >= per_block_release_grace_us_) {
        ReleaseFallbackBlock(static_cast<intptr_t>(i));
      } else {
        any_pending_releases = true;
      }
    } else {
      fb.state = kIdlePendingRelease;
      fb.idle_since_us = now_us;
      any_pending_releases = true;
    }
  }
  has_pending_releases_ = any_pending_releases;
}

// TODO(b/454441375): Move this to be in sync with the declaration order.
void ReuseAllocatorBase::TryToDecommitOneBlock(int64_t now_us) {
  if (release_empty_fallback_blocks_) {
    FlushPendingFrees(now_us);
    ReleaseExpiredFallbackBlocks(now_us);
  }
  if (!has_pending_decommits_ || now_us < decommit_grace_end_us_) {
    return;
  }
  for (auto it = fallback_allocations_.rbegin();
       it != fallback_allocations_.rend(); ++it) {
    if (it->address == nullptr) {
      continue;
    }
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

}  // namespace starboard
