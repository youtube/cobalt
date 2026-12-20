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

#ifndef STARBOARD_COMMON_EMBEDDED_METADATA_REUSE_ALLOCATOR_BASE_H_
#define STARBOARD_COMMON_EMBEDDED_METADATA_REUSE_ALLOCATOR_BASE_H_

#include <cstddef>
#include <cstdint>
#include <limits>
#include <set>
#include <vector>

#include "starboard/common/allocator.h"
#include "starboard/common/check_op.h"
#include "starboard/common/reuse_allocator_base.h"

namespace starboard {

// TODO: b/369245553 - Cobalt: Add unit tests once Starboard unittests are
//                             enabled.

// Base class for memory-pool based allocators with embedded metadata.
//
// Reason for existence: Accommodates cases where the underlying memory pool can
// be efficiently and safely accessed by the CPU, allowing allocation
// bookkeeping metadata to be stored directly in-place alongside the allocated
// memory buffers.
//
// Expected lifetime and ownership: Typically instantiated and owned by media
// pipeline strategies (such as DecoderBufferAllocator), and held for the entire
// app lifetime across multiple playback sessions.
//
// Threading model: Not thread-safe. Callers must provide external
// synchronization if methods are called from concurrent threads.
class EmbeddedMetadataReuseAllocatorBase : public ReuseAllocatorBase {
 public:
  void* Allocate(size_t size) override;
  void* Allocate(size_t size, size_t alignment) override;

  // Marks the memory block as being free and it will then become recyclable
  void Free(void* memory) override;

  size_t GetAllocated() const override { return total_allocated_in_bytes_; }

  void PrintAllocations(bool align_allocated_size,
                        int max_allocations_to_print) const override;

  bool TryFree(void* memory);

  void DecommitFreeSpans(size_t retain_bytes,
                         size_t min_span_bytes,
                         bool ignore_grace_delay,
                         int64_t now_us = CurrentMonotonicTime()) override;

 protected:
  class MemoryBlock {
   public:
    MemoryBlock() = default;
    MemoryBlock(intptr_t fallback_allocation_index, void* address, size_t size)
        : fallback_allocation_index_(fallback_allocation_index),
          address_(address),
          size_(size) {}
    ~MemoryBlock() { SB_DCHECK_GE(fallback_allocation_index_, 0); }

    intptr_t fallback_allocation_index() const {
      return fallback_allocation_index_;
    }
    void* address() const {
      SB_DCHECK_GE(fallback_allocation_index_, 0);
      return address_;
    }
    size_t size() const {
      SB_DCHECK_GE(fallback_allocation_index_, 0);
      return size_;
    }

    bool operator<(const MemoryBlock& other) const {
      SB_DCHECK_GE(fallback_allocation_index_, 0);
      SB_DCHECK_GE(other.fallback_allocation_index_, 0);

      if (fallback_allocation_index_ < other.fallback_allocation_index_) {
        return true;
      }
      if (fallback_allocation_index_ > other.fallback_allocation_index_) {
        return false;
      }
      return address_ < other.address_;
    }

    // If the current block and |other| can be combined into a continuous memory
    // block, store the conmbined block in the current block and return true.
    // Otherwise return false.
    bool Merge(const MemoryBlock& other);
    // Return true if the current block can be used to fulfill an allocation
    // with the given size and alignment.
    bool CanFulfill(size_t request_size, size_t alignment) const;
    // Allocate a block from this block with the given size and alignment.
    // Store the allocated block in |allocated|.  If the rest space is large
    // enough to form a block, it will be stored into |free|.  Otherwise the
    // whole block is stored into |allocated|.
    // Note that the call of this function has to ensure that CanFulfill() is
    // already called on this block and returns true.
    void Allocate(size_t request_size,
                  size_t alignment,
                  bool allocate_from_front,
                  MemoryBlock* allocated,
                  MemoryBlock* free) const;

   private:
    intptr_t fallback_allocation_index_ = -1;
    void* address_ = nullptr;
    size_t size_ = 0;
  };

  // Freelist sorted by address.
  typedef std::set<MemoryBlock> FreeBlockSet;

  EmbeddedMetadataReuseAllocatorBase(Allocator* fallback_allocator,
                                     size_t initial_capacity,
                                     size_t allocation_increment,
                                     size_t max_capacity);
  EmbeddedMetadataReuseAllocatorBase(
      Allocator* fallback_allocator,
      size_t initial_capacity,
      size_t allocation_increment,
      size_t max_capacity,
      bool enable_decommit_on_idle,
      size_t retain_blocks,
      size_t conservative_decommit_blocks,
      bool aggressive_decommit_on_suspend,
      bool memset_on_reclaim,
      bool mark_as_cold_on_reclaim,
      bool enable_decommit_only_on_memory_pressure = false,
      int64_t decommit_grace_delay_us = kDecommitGraceDelayUs);
  ~EmbeddedMetadataReuseAllocatorBase() override;

  // The inherited class should implement this function to inform the base
  // class which free block to take.  It returns |end| if no suitable free
  // block is found.  When |allocate_from_front| is set to true, the allocation
  // will take place in the front of a free block if the free block is big
  // enough to fulfill this allocation and produce another free block.
  // Otherwise the allocation will take place from the back.
  virtual FreeBlockSet::iterator FindFreeBlock(size_t size,
                                               size_t alignment,
                                               FreeBlockSet::iterator begin,
                                               FreeBlockSet::iterator end,
                                               bool* allocate_from_front) = 0;

 private:
  // The metadata of an allocated block stored at the very beginning of the
  // block when it's allocated.  It natually maintains a double linked list to
  // allow traverse through all allocated blocks.
  struct BlockMetadata {
    const EmbeddedMetadataReuseAllocatorBase* signature;
    intptr_t fallback_index;
    intptr_t size;
    BlockMetadata* previous;
    BlockMetadata* next;
  };

  FreeBlockSet::iterator ExpandToFit(size_t size, size_t alignment);

  void AddAllocatedBlock(const MemoryBlock& block);
  FreeBlockSet::iterator AddFreeBlock(MemoryBlock block_to_add);
  void RemoveFreeBlock(FreeBlockSet::iterator it);
  void FlushPendingFrees();

  BlockMetadata* allocated_block_head_ = nullptr;
  FreeBlockSet free_blocks_;

  // The free operations are batched, so it can be freed by discarding all
  // allocated blocks (i.e. setting `allocated_block_head_` to nullptr) when all
  // blocks are freed.  This is much faster than individually freeing thousands
  // of blocks.
  std::vector<void*> pending_frees_;

  const size_t allocation_increment_;

  // Whether to decommit memory when the pool becomes idle.
  const bool enable_decommit_on_idle_;

  // When true, idle blocks are tracked (retained/pending) when the pool becomes
  // idle, like |enable_decommit_on_idle_|, but are never decommitted
  // incrementally on allocation. They are released only by an explicit
  // DecommitAllDecommitableBlocks() call (e.g. on memory pressure).
  const bool enable_decommit_only_on_memory_pressure_;

  // How many bytes has been allocated from us.
  size_t total_allocated_in_bytes_ = 0;

  // How many allocations has been allocated from us.
  size_t total_allocated_blocks_ = 0;

  // Monotonic timestamp (in microseconds) of the most recent Allocate/Free.
  int64_t last_activity_us_ = 0;

  // True when new or modified free spans may contain committed physical pages.
  bool has_dirty_free_spans_ = false;

  // Parameters of the most recent completed DecommitFreeSpans() pass while no
  // new dirty free spans have appeared. Reset when spans become dirty so a
  // stricter pass (e.g. retain_bytes = 0 on CRITICAL pressure) runs even if no
  // new Free() occurred.
  size_t last_decommitted_retain_bytes_ = std::numeric_limits<size_t>::max();
  size_t last_decommitted_min_span_bytes_ = 0;
};

}  // namespace starboard

#endif  // STARBOARD_COMMON_EMBEDDED_METADATA_REUSE_ALLOCATOR_BASE_H_
