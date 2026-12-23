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

#ifndef STARBOARD_COMMON_REUSE_ALLOCATOR_BASE_H_
#define STARBOARD_COMMON_REUSE_ALLOCATOR_BASE_H_

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include "starboard/common/allocator.h"
#include "starboard/common/time.h"
#include "starboard/configuration.h"

namespace starboard {

// Abstract base class for memory reuse allocators.
//
// Reason for existence: Manages the lifetime of backing memory blocks
// sub-allocated from a fallback Allocator and enforces overall memory pool
// capacity constraints.
//
// Expected lifetime and ownership: Owned by concrete reuse allocator subclasses
// or memory pool strategies. Backing fallback blocks remain owned by this class
// until its destruction.
//
// Threading model: Not thread-safe. External synchronization is required when
// accessing or allocating memory concurrently across multiple threads.
class ReuseAllocatorBase : public Allocator {
 public:
  // Minimum monotonic delay (15 seconds) after idle reclaim or fallback block
  // activation before decommitting idle blocks.
  static constexpr int64_t kDecommitGraceDelayUs = 15'000'000;

  // Allocator methods.
  // TODO(b/520141273): Subtract aggressively decommitted bytes from capacity.
  size_t GetCapacity() const override { return capacity_; }

  // Updates whether the application is currently suspended. When
  // |is_suspended| transitions to true, any currently decommitable idle blocks
  // are decommitted immediately, and any subsequent ReclaimFallbackBlocks()
  // call while suspended will also decommit reclaimed blocks immediately.
  void SetSuspended(bool is_suspended);

  // Immediately decommit all remaining decommitable blocks (e.g. on app
  // suspend). Retained blocks are included if the allocator is currently
  // suspended and was constructed with |aggressive_decommit_on_suspend|, or if
  // |include_retained_blocks| is true for this call (e.g. on critical memory
  // pressure). In that case all idle blocks, including lazily freed ones, are
  // released immediately (e.g. MADV_DONTNEED). Blocks in use are never
  // affected.
  void DecommitAllDecommitableBlocks(bool include_retained_blocks = false);

  // Decommits one pending idle block once the grace delay has elapsed. When
  // per-block release is enabled, also flushes deferred frees and releases all
  // staged empty blocks whose grace delay has elapsed.
  void TryToDecommitOneBlock(int64_t now_us = CurrentMonotonicTime());

  // Enables or disables returning empty fallback blocks to
  // |fallback_allocator_| during active playback. When enabled, empty blocks
  // beyond |retain_blocks_| are staged and released (Decommit(kAggressive) +
  // Free) after |grace_delay_us| (0 = immediately).
  void SetReleaseEmptyFallbackBlocks(bool release_empty_fallback_blocks,
                                     int64_t grace_delay_us = 0) {
    release_empty_fallback_blocks_ = release_empty_fallback_blocks;
    per_block_release_grace_us_ = grace_delay_us > 0 ? grace_delay_us : 0;
  }

 protected:
  // TODO(b/454441375): Refactor positional boolean parameters into an Options
  // struct to prevent argument ordering mistakes.
  ReuseAllocatorBase(Allocator* fallback_allocator,
                     size_t max_capacity,
                     size_t retain_blocks,
                     size_t conservative_decommit_blocks,
                     bool aggressive_decommit_on_suspend,
                     bool memset_on_reclaim,
                     bool mark_as_cold_on_reclaim);
  ~ReuseAllocatorBase() override;

  bool CapacityExceeded() const {
    return max_capacity_ && (capacity_ > max_capacity_);
  }

  bool IsValidFallbackIndex(intptr_t fallback_index) const {
    return fallback_index >= 0 &&
           static_cast<size_t>(fallback_index) < fallback_allocations_.size();
  }

  // Request a new backing buffer from the fallback allocator with capacity and
  // alignment constraints, and register it for ownership tracking.
  // Returns pair of {backing_address, fallback_index} to allow caller unpacking
  // via structured binding. Returns {nullptr, -1} on failure or if pool
  // capacity is exceeded.
  std::pair<void*, intptr_t> AllocateFallbackBlock(size_t* size_to_try,
                                                   size_t alignment);

  // Reclaims all backing allocations to the base idle pool (subclass-driven).
  void ReclaimFallbackBlocks();

  // Returns true if |[address, address + size)| spans the entire active
  // fallback block at |fallback_index|.
  bool IsFullFallbackBlock(intptr_t fallback_index,
                           const void* address,
                           size_t size) const;

  // Returns the highest fully-free fallback block in |free_blocks| if more than
  // |retain_blocks_| of its blocks are fully free, and |free_blocks.end()|
  // otherwise. Idle blocks kept by ReleaseIdleFallbackBlocks() are not in
  // |free_blocks| and are not counted: later allocations reuse them before
  // requesting new blocks, unless they are too small or misaligned for the
  // block being requested. Until the pool next drains, up to |retain_blocks_|
  // such idle blocks can therefore be held on top of the |retain_blocks_|
  // fully-free blocks.
  template <typename FreeBlockSet>
  typename FreeBlockSet::iterator FindFullFreeBlockToRelease(
      FreeBlockSet& free_blocks) const {
    size_t full_free_blocks = 0;
    auto highest_full_free_it = free_blocks.end();
    for (auto it = free_blocks.begin(); it != free_blocks.end(); ++it) {
      if (IsFullFallbackBlock(it->fallback_allocation_index(), it->address(),
                              it->size())) {
        ++full_free_blocks;
        highest_full_free_it = it;
      }
    }
    return full_free_blocks > retain_blocks_ ? highest_full_free_it
                                             : free_blocks.end();
  }

  bool release_empty_fallback_blocks() const {
    return release_empty_fallback_blocks_;
  }

  int64_t per_block_release_grace_us() const {
    return per_block_release_grace_us_;
  }

  bool has_pending_releases() const { return has_pending_releases_; }

  // Stages an empty fallback block for release (or releases it immediately if
  // |per_block_release_grace_us_| is 0 or the app is suspended).
  void StageFallbackBlockForRelease(intptr_t fallback_index, int64_t now_us);

  // Releases staged empty fallback blocks whose grace delay has elapsed.
  // Returns the number of blocks released.
  size_t ReleaseExpiredFallbackBlocks(int64_t now_us);

  // Handles whole-pool drain to zero allocated bytes when per-block release is
  // enabled, retaining up to |retain_blocks_| blocks and staging/releasing the
  // rest.
  void ReleaseIdleFallbackBlocks(int64_t now_us);

  // Subclass hook to flush deferred frees before checking/releasing empty
  // blocks (e.g. during periodic decommit or suspend).
  virtual void FlushPendingFrees(int64_t now_us) {}

  // Enumerates fallback backing allocations. Templated to allow zero-cost
  // compiler inlining for capturing lambdas and avoid std::function overhead.
  template <typename Func>
  void EnumerateFallbackAllocations(Func callback) const {
    for (size_t i = 0; i < fallback_allocations_.size(); ++i) {
      if (fallback_allocations_[i].address != nullptr) {
        callback(static_cast<intptr_t>(i), fallback_allocations_[i].address,
                 fallback_allocations_[i].size);
      }
    }
  }

 private:
  enum BlockState {
    // Actively allocated and managed by subclass.
    kActiveInUse,
    // Reclaimed to base pool, retained fully committed in memory.
    kIdleRetained,
    // Reclaimed to base pool, pending MADV_FREE decommit.
    kIdlePendingFree,
    // Reclaimed to base pool, pending MADV_DONTNEED decommit.
    kIdlePendingDecommit,
    // Reclaimed to base pool, successfully decommitted via MADV_FREE.
    kIdleFreed,
    // Reclaimed to base pool, successfully decommitted via MADV_DONTNEED.
    kIdleDecommitted,
    // Empty during playback, awaiting per-block release grace delay before
    // Decommit(kAggressive) + Free. Still committed in RAM for zero-fault
    // reuse if needed before grace expires.
    kIdlePendingRelease,
    // Freed back to fallback_allocator_; slot may be reused.
    kReleased,
  };

  struct FallbackAllocation {
    void* address;
    size_t size;
    BlockState state = kActiveInUse;
    int64_t idle_since_us = 0;

    FallbackAllocation(void* init_address, size_t init_size)
        : address(init_address), size(init_size) {}
  };

  // Returns true if |fb|'s per-block release grace period has elapsed at
  // |now_us|.
  bool HasPerBlockReleaseGraceExpired(const FallbackAllocation& fb,
                                      int64_t now_us) const {
    return now_us >= fb.idle_since_us &&
           now_us - fb.idle_since_us >= per_block_release_grace_us_;
  }

  // Immediately decommits and frees a single fallback block back to
  // |fallback_allocator_| and decrements |capacity_|.
  void ReleaseFallbackBlock(intptr_t fallback_index);

  // We will allocate from the given allocator whenever we can't find pre-used
  // memory to allocate.
  Allocator* const fallback_allocator_;

  // If non-zero, this is an upper bound on how large we will let the total
  // memory pool capacity expand.
  const size_t max_capacity_;

  // How many blocks to retain (not decommit) when the pool becomes idle.
  const size_t retain_blocks_ = 0;

  // How many blocks to decommit with MADV_FREE after retaining.
  const size_t conservative_decommit_blocks_ = 0;

  // Whether to aggressively decommit all idle blocks on app suspend.
  const bool aggressive_decommit_on_suspend_ = false;

  // Whether to memset fallback memory blocks to 0 when reclaimed.
  const bool memset_on_reclaim_ = false;

  // Whether to mark fallback memory blocks cold (MADV_COLD) when reclaimed.
  const bool mark_as_cold_on_reclaim_ = false;

  // A list of all backing memory blocks allocated from the fallback allocator.
  // We keep track of this so we can decommit on idle and free them upon
  // destruction.
  std::vector<FallbackAllocation> fallback_allocations_;

  // How many total bytes we currently have allocated from the fallback
  // allocator.
  size_t capacity_ = 0;

  // Earliest monotonic timestamp (in microseconds) at which pending idle
  // blocks may be decommitted.
  int64_t decommit_grace_end_us_ = 0;

  // Set to true when idle reclamation stages blocks for decommit.
  bool has_pending_decommits_ = false;

  // Whether the application is currently suspended.
  bool is_suspended_ = false;

  // Per-block release of empty fallback blocks during active playback.
  bool release_empty_fallback_blocks_ = false;
  int64_t per_block_release_grace_us_ = 0;
  bool has_pending_releases_ = false;
};

}  // namespace starboard

#endif  // STARBOARD_COMMON_REUSE_ALLOCATOR_BASE_H_
