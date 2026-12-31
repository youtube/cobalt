/*
 * Copyright 2017 Google Inc. All Rights Reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include "starboard/common/bidirectional_fit_reuse_allocator.h"

#include <sys/mman.h>
#include <unistd.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

#include "starboard/common/embedded_metadata_reuse_allocator_base.h"
#include "starboard/common/external_metadata_reuse_allocator_base.h"
#include "starboard/common/fixed_no_free_allocator.h"
#include "starboard/common/pointer_arithmetic.h"
#include "starboard/common/time.h"
#include "starboard/configuration.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace starboard {

struct AlignedMemoryDeleter {
  void operator()(uint8_t* p) { free(p); }
};

static constexpr int kBufferSize = 8 * 1024 * 1024;

template <typename ReuseAllocatorBase>
class BidirectionalFitReuseAllocatorTest : public ::testing::Test {
 public:
  BidirectionalFitReuseAllocatorTest() { ResetAllocator(); }

 protected:
  class MockDecommitAllocator : public FixedNoFreeAllocator {
   public:
    MockDecommitAllocator(void* memory_start, size_t memory_size)
        : FixedNoFreeAllocator(memory_start, memory_size), decommit_count(0) {}

    void* Allocate(size_t size) override {
      void* ptr = FixedNoFreeAllocator::Allocate(size);
      if (ptr) {
        active_allocations_[ptr] = size;
      }
      return ptr;
    }

    void* Allocate(size_t size, size_t alignment) override {
      void* ptr = FixedNoFreeAllocator::Allocate(size, alignment);
      if (ptr) {
        active_allocations_[ptr] = size;
      }
      return ptr;
    }

    void* AllocateForAlignment(size_t* size, size_t alignment) override {
      void* ptr = FixedNoFreeAllocator::AllocateForAlignment(size, alignment);
      if (ptr) {
        active_allocations_[ptr] = *size;
      }
      return ptr;
    }

    void Free(void* memory) override {
      auto it = active_allocations_.find(memory);
      EXPECT_NE(it, active_allocations_.end())
          << "Freeing a pointer not allocated by this fallback allocator, or "
             "already freed.";
      if (it != active_allocations_.end()) {
        active_allocations_.erase(it);
      }
      FixedNoFreeAllocator::Free(memory);
    }

    void FreeWithSize(void* memory, size_t size) override {
      auto it = active_allocations_.find(memory);
      EXPECT_NE(it, active_allocations_.end())
          << "Freeing a pointer not allocated by this fallback allocator, or "
             "already freed.";
      if (it != active_allocations_.end()) {
        EXPECT_EQ(it->second, size)
            << "Free size does not exactly match the allocated size.";
        active_allocations_.erase(it);
      }
      FixedNoFreeAllocator::FreeWithSize(memory, size);
    }

    void Decommit(void* memory,
                  size_t size,
                  Allocator::DecommitMode mode) override {
      if (allow_subrange_decommit) {
        const uintptr_t start = reinterpret_cast<uintptr_t>(memory);
        const uintptr_t end = start + size;
        bool contained = false;
        for (const auto& [alloc_ptr, alloc_size] : active_allocations_) {
          const uintptr_t alloc_start = reinterpret_cast<uintptr_t>(alloc_ptr);
          const uintptr_t alloc_end = alloc_start + alloc_size;
          if (start >= alloc_start && end <= alloc_end) {
            contained = true;
            break;
          }
        }
        EXPECT_TRUE(contained)
            << "Decommitting a range outside any active fallback allocation.";
        EXPECT_GT(size, 0U);
      } else {
        auto it = active_allocations_.find(memory);
        EXPECT_NE(it, active_allocations_.end())
            << "Decommitting a pointer not allocated by this fallback "
               "allocator.";
        if (it != active_allocations_.end()) {
          EXPECT_EQ(it->second, size)
              << "Decommit size does not exactly match the allocated size.";
        }
      }

      decommits.push_back({memory, size, mode});
      decommit_count++;
    }

    struct DecommitRecord {
      void* memory;
      size_t size;
      Allocator::DecommitMode mode;
    };

    bool allow_subrange_decommit = false;
    int decommit_count;
    std::vector<DecommitRecord> decommits;
    std::map<void*, size_t> active_allocations_;
  };

  void ResetAllocator(size_t initial_capacity = 0,
                      size_t small_allocation_threshold = 0,
                      size_t allocation_increment = 0) {
    void* tmp = nullptr;
    std::ignore = posix_memalign(&tmp, Allocator::kMinAlignment, kBufferSize);
    buffer_.reset(static_cast<uint8_t*>(tmp));

    auto fallback_allocator =
        std::make_unique<FixedNoFreeAllocator>(buffer_.get(), kBufferSize);
    allocator_ =
        std::make_unique<BidirectionalFitReuseAllocator<ReuseAllocatorBase>>(
            fallback_allocator.get(), initial_capacity,
            small_allocation_threshold, allocation_increment);

    fallback_allocator_.swap(fallback_allocator);
  }
  void ResetAllocatorWithDecommitSupport() {
    void* tmp = nullptr;
    std::ignore = posix_memalign(&tmp, Allocator::kMinAlignment, kBufferSize);
    buffer_.reset(static_cast<uint8_t*>(tmp));

    auto fallback_allocator =
        std::make_unique<MockDecommitAllocator>(buffer_.get(), kBufferSize);

    // Store pointer before move/swap
    mock_fallback_allocator_ = fallback_allocator.get();

    allocator_ =
        std::make_unique<BidirectionalFitReuseAllocator<ReuseAllocatorBase>>(
            mock_fallback_allocator_, 0, 0, 0, true,
            /*retain_blocks=*/0,
            /*conservative_decommit_blocks=*/0,
            /*aggressive_decommit_on_suspend=*/false,
            /*memset_on_reclaim=*/false,
            /*mark_as_cold_on_reclaim=*/false);

    fallback_allocator_.reset(fallback_allocator.release());
  }

  void ResetAllocatorWithTieredDecommitSupport(
      size_t retain_blocks,
      size_t conservative_decommit_blocks,
      bool aggressive_decommit_on_suspend = false,
      bool memset_on_reclaim = false,
      bool mark_as_cold_on_reclaim = false) {
    void* tmp = nullptr;
    std::ignore = posix_memalign(&tmp, Allocator::kMinAlignment, kBufferSize);
    buffer_.reset(static_cast<uint8_t*>(tmp));

    auto fallback_allocator =
        std::make_unique<MockDecommitAllocator>(buffer_.get(), kBufferSize);

    // Store pointer before move/swap
    mock_fallback_allocator_ = fallback_allocator.get();

    allocator_ =
        std::make_unique<BidirectionalFitReuseAllocator<ReuseAllocatorBase>>(
            mock_fallback_allocator_, 0, 0, 0, true, retain_blocks,
            conservative_decommit_blocks, aggressive_decommit_on_suspend,
            memset_on_reclaim, mark_as_cold_on_reclaim);

    fallback_allocator_.reset(fallback_allocator.release());
  }

  void ResetAllocatorWithFreeSpanDecommitSupport(
      size_t initial_capacity = 0,
      size_t allocation_increment = 0,
      int64_t grace_delay_us = ReuseAllocatorBase::kDecommitGraceDelayUs) {
    void* tmp = nullptr;
    std::ignore = posix_memalign(&tmp, Allocator::kMinAlignment, kBufferSize);
    buffer_.reset(static_cast<uint8_t*>(tmp));

    auto fallback_allocator =
        std::make_unique<MockDecommitAllocator>(buffer_.get(), kBufferSize);
    fallback_allocator->allow_subrange_decommit = true;
    mock_fallback_allocator_ = fallback_allocator.get();

    allocator_ =
        std::make_unique<BidirectionalFitReuseAllocator<ReuseAllocatorBase>>(
            mock_fallback_allocator_, initial_capacity,
            /*small_allocation_threshold=*/0, allocation_increment,
            /*enable_decommit_on_idle=*/true,
            /*retain_blocks=*/0,
            /*conservative_decommit_blocks=*/0,
            /*aggressive_decommit_on_suspend=*/false,
            /*memset_on_reclaim=*/false,
            /*mark_as_cold_on_reclaim=*/false,
            /*enable_decommit_only_on_memory_pressure=*/false, grace_delay_us);

    fallback_allocator_.reset(fallback_allocator.release());
  }

  std::unique_ptr<uint8_t, AlignedMemoryDeleter> buffer_;
  std::unique_ptr<FixedNoFreeAllocator> fallback_allocator_;
  MockDecommitAllocator* mock_fallback_allocator_ = nullptr;
  std::unique_ptr<BidirectionalFitReuseAllocator<ReuseAllocatorBase>>
      allocator_;
};

typedef ::testing::Types<starboard::EmbeddedMetadataReuseAllocatorBase,
                         starboard::ExternalMetadataReuseAllocatorBase>
    Implementations;

class ClassNameGenerator {
 public:
  template <typename T>
  static std::string GetName(int) {
    if constexpr (std::is_same_v<
                      T, starboard::EmbeddedMetadataReuseAllocatorBase>) {
      return "EmbeddedMetadataReuseAllocatorBase";
    }
    if constexpr (std::is_same_v<
                      T, starboard::ExternalMetadataReuseAllocatorBase>) {
      return "ExternalMetadataReuseAllocatorBase";
    }
  }
};

TYPED_TEST_SUITE(BidirectionalFitReuseAllocatorTest,
                 Implementations,
                 ClassNameGenerator);

TYPED_TEST(BidirectionalFitReuseAllocatorTest, SunnyDay) {
  const size_t kAlignment = sizeof(void*);
  const size_t kBlockSizes[] = {4, 97, 256, 65201};

  for (size_t j = 0; j < SB_ARRAY_SIZE(kBlockSizes); ++j) {
    void* p = this->allocator_->Allocate(kBlockSizes[j], kAlignment);
    EXPECT_TRUE(p != NULL);
    EXPECT_EQ(starboard::IsAligned(p, kAlignment), true);
    this->allocator_->Free(p);
  }
}

TYPED_TEST(BidirectionalFitReuseAllocatorTest, FreeFromFront) {
  const size_t kAlignment = sizeof(void*);

  for (int loop = 0; loop < 2; ++loop) {
    void* p[3];
    for (size_t i = 0; i < sizeof(p) / sizeof(*p); ++i) {
      p[i] = this->allocator_->Allocate(128, kAlignment);
      EXPECT_TRUE(p[i] != NULL);
    }

    for (size_t i = 0; i < sizeof(p) / sizeof(*p); ++i) {
      this->allocator_->Free(p[i]);
    }
  }
}

TYPED_TEST(BidirectionalFitReuseAllocatorTest, FreeFromBack) {
  const size_t kAlignment = sizeof(void*);

  for (int loop = 0; loop < 2; ++loop) {
    void* p[3];
    for (size_t i = 0; i < sizeof(p) / sizeof(*p); ++i) {
      p[i] = this->allocator_->Allocate(128, kAlignment);
      EXPECT_TRUE(p[i] != NULL);
    }

    // free in reverse order
    for (int i = sizeof(p) / sizeof(*p) - 1; i >= 0; --i) {
      this->allocator_->Free(p[i]);
    }
  }
}

TYPED_TEST(BidirectionalFitReuseAllocatorTest, FreeFromMiddle) {
  const size_t kAlignment = sizeof(void*);

  for (int loop = 0; loop < 2; ++loop) {
    void* p[3];
    for (size_t i = 0; i < sizeof(p) / sizeof(*p); ++i) {
      p[i] = this->allocator_->Allocate(128, kAlignment);
      EXPECT_TRUE(p[i] != NULL);
    }

    this->allocator_->Free(p[1]);  // middle first
    this->allocator_->Free(p[2]);
    this->allocator_->Free(p[0]);
  }
}

// Check that the reuse allocator actually merges adjacent free blocks.
TYPED_TEST(BidirectionalFitReuseAllocatorTest, FreeBlockMergingLeft) {
  const size_t kBlockSizes[] = {156, 16475};
  const size_t kAlignment = sizeof(void*);
  void* blocks[] = {NULL, NULL};
  blocks[0] = this->allocator_->Allocate(kBlockSizes[0], kAlignment);
  blocks[1] = this->allocator_->Allocate(kBlockSizes[1], kAlignment);
  // In an empty allocator we expect first alloc to be < second.
  EXPECT_LT(reinterpret_cast<uintptr_t>(blocks[0]),
            reinterpret_cast<uintptr_t>(blocks[1]));
  this->allocator_->Free(blocks[0]);
  this->allocator_->Free(blocks[1]);
  // Should have merged blocks 1 with block 0.
  void* test_p =
      this->allocator_->Allocate(kBlockSizes[0] + kBlockSizes[1], kAlignment);
  EXPECT_EQ(test_p, blocks[0]);
  this->allocator_->Free(test_p);
}

TYPED_TEST(BidirectionalFitReuseAllocatorTest, FreeBlockMergingRight) {
  const size_t kBlockSizes[] = {156, 202, 354};
  const size_t kAlignment = sizeof(void*);
  void* blocks[] = {NULL, NULL, NULL};
  blocks[0] = this->allocator_->Allocate(kBlockSizes[0], kAlignment);
  blocks[1] = this->allocator_->Allocate(kBlockSizes[1], kAlignment);
  blocks[2] = this->allocator_->Allocate(kBlockSizes[2], kAlignment);
  // In an empty allocator we expect first alloc to be < second.
  EXPECT_LT(reinterpret_cast<uintptr_t>(blocks[1]),
            reinterpret_cast<uintptr_t>(blocks[2]));
  this->allocator_->Free(blocks[2]);
  this->allocator_->Free(blocks[1]);
  // Should have merged block 1 with block 2.
  void* test_p =
      this->allocator_->Allocate(kBlockSizes[1] + kBlockSizes[2], kAlignment);
  EXPECT_EQ(test_p, blocks[1]);
  this->allocator_->Free(test_p);
  this->allocator_->Free(blocks[0]);
}

TYPED_TEST(BidirectionalFitReuseAllocatorTest, InitialCapacity) {
  const size_t kInitialCapacity = kBufferSize / 2;
  this->ResetAllocator(kInitialCapacity);
  EXPECT_GE(this->fallback_allocator_->GetAllocated(), kInitialCapacity);
}

TYPED_TEST(BidirectionalFitReuseAllocatorTest, AllocationIncrement) {
  const size_t kAllocationIncrement = kBufferSize / 2;
  const size_t kAlignment = sizeof(void*);
  this->ResetAllocator(0, 0, kAllocationIncrement);
  void* p = this->allocator_->Allocate(1, kAlignment);
  EXPECT_TRUE(p != NULL);
  this->allocator_->Free(p);
  EXPECT_GE(this->fallback_allocator_->GetAllocated(), kAllocationIncrement);
}

TYPED_TEST(BidirectionalFitReuseAllocatorTest, FallbackBlockMerge) {
  const size_t kAlignment = sizeof(void*);
  void* p = this->allocator_->Allocate(kBufferSize / 2, kAlignment);
  EXPECT_TRUE(p != NULL);
  this->allocator_->Free(p);

  this->ResetAllocator();

  p = this->allocator_->Allocate(kBufferSize / 2, kAlignment);
  EXPECT_TRUE(p != NULL);
  this->allocator_->Free(p);

  p = this->allocator_->Allocate(kBufferSize / 4 * 3, kAlignment);
  EXPECT_TRUE(p != NULL);
  this->allocator_->Free(p);
}

TYPED_TEST(BidirectionalFitReuseAllocatorTest, AllocationsWithThreshold) {
  const size_t kSmallAllocationThreshold = 1024;
  const size_t kAlignment = sizeof(void*);

  this->ResetAllocator(kBufferSize, kSmallAllocationThreshold, 0);

  void* small_allocation_1 =
      this->allocator_->Allocate(kSmallAllocationThreshold - 256, kAlignment);
  EXPECT_TRUE(small_allocation_1 != NULL);

  void* large_allocation_1 =
      this->allocator_->Allocate(kSmallAllocationThreshold + 1, kAlignment);
  EXPECT_TRUE(large_allocation_1 != NULL);

  void* small_allocation_2 =
      this->allocator_->Allocate(kSmallAllocationThreshold - 128, kAlignment);
  EXPECT_TRUE(small_allocation_2 != NULL);

  void* small_allocation_3 = this->allocator_->Allocate(1, kAlignment);
  EXPECT_TRUE(small_allocation_3 != NULL);

  // Large allocations are allocated from the front, small allocations are
  // allocated from the back.
  EXPECT_LT(reinterpret_cast<uintptr_t>(large_allocation_1),
            reinterpret_cast<uintptr_t>(small_allocation_3));
  EXPECT_LT(reinterpret_cast<uintptr_t>(small_allocation_3),
            reinterpret_cast<uintptr_t>(small_allocation_2));
  EXPECT_LT(reinterpret_cast<uintptr_t>(small_allocation_2),
            reinterpret_cast<uintptr_t>(small_allocation_1));

  this->allocator_->Free(small_allocation_2);
  this->allocator_->Free(large_allocation_1);
  this->allocator_->Free(small_allocation_1);
  this->allocator_->Free(small_allocation_3);
}

TYPED_TEST(BidirectionalFitReuseAllocatorTest, DecommitExactFallbackBlocks) {
  const size_t kAlignment = sizeof(void*);

  this->ResetAllocatorWithDecommitSupport();

  // Make two allocations. Because the initial capacity is 0, each allocate call
  // will force the reuse allocator to expand and grab a distinct block from the
  // fallback allocator. We use sizes large enough (multiples of 64KB) to ensure
  // that even if the fallback allocator aligns the allocated size up to a page
  // boundary, the second allocation will not fit in any leftover space.
  const size_t size1 = 64 * 1024;
  const size_t size2 = 128 * 1024;
  void* block1 = this->allocator_->Allocate(size1, kAlignment);
  void* block2 = this->allocator_->Allocate(size2, kAlignment);

  EXPECT_TRUE(block1 != nullptr);
  EXPECT_TRUE(block2 != nullptr);
  EXPECT_EQ(this->mock_fallback_allocator_->decommits.size(), 0U);

  // Free them. The allocator may merge the free blocks internally,
  // but it must still decommit the original exact fallback blocks.
  this->allocator_->Free(block1);
  this->allocator_->Free(block2);
  this->allocator_->DecommitAllDecommitableBlocks();

  // We should have exactly 2 decommits matching the original blocks.
  EXPECT_EQ(this->mock_fallback_allocator_->decommits.size(), 2U);

  // They might be decommitted in any order, so check if both exist.
  // Note: For EmbeddedMetadataReuseAllocatorBase, `block1` and `block2` are
  // offset from the raw fallback memory pointer by `sizeof(BlockMetadata)`.
  // Thus, we check if the original fallback block `contains` the user pointer,
  // rather than checking for exact pointer equality.
  bool found_block1 = false;
  bool found_block2 = false;
  for (const auto& decommit : this->mock_fallback_allocator_->decommits) {
    uint8_t* fallback_ptr = static_cast<uint8_t*>(decommit.memory);
    size_t fallback_size = decommit.size;
    uint8_t* ptr1 = static_cast<uint8_t*>(block1);
    uint8_t* ptr2 = static_cast<uint8_t*>(block2);

    if (ptr1 >= fallback_ptr && ptr1 < fallback_ptr + fallback_size &&
        fallback_size >= size1) {
      found_block1 = true;
    }
    if (ptr2 >= fallback_ptr && ptr2 < fallback_ptr + fallback_size &&
        fallback_size >= size2) {
      found_block2 = true;
    }
  }

  EXPECT_TRUE(found_block1);
  EXPECT_TRUE(found_block2);
}

TYPED_TEST(BidirectionalFitReuseAllocatorTest, DecommitOnBatchedFree) {
  const size_t kAlignment = sizeof(void*);
  const size_t kBlockSize = 1024;
  const int kNumBlocks = 4096;

  this->ResetAllocatorWithDecommitSupport();

  std::vector<void*> blocks;
  // Allocate a large number of blocks to trigger the batched free threshold
  // (the class currently requires > 32).
  for (int i = 0; i < kNumBlocks; ++i) {
    void* block = this->allocator_->Allocate(kBlockSize, kAlignment);
    EXPECT_TRUE(block != nullptr);
    blocks.push_back(block);
  }

  EXPECT_EQ(this->mock_fallback_allocator_->decommits.size(), 0U);

  for (void* block : blocks) {
    this->allocator_->Free(block);
  }
  this->allocator_->DecommitAllDecommitableBlocks();

  // EmbeddedMetadataReuseAllocatorBase batches frees and processes them all at
  // once when idle.
  EXPECT_GT(this->mock_fallback_allocator_->decommits.size(), 0U);

  size_t total_decommitted_size = 0;
  for (const auto& decommit : this->mock_fallback_allocator_->decommits) {
    total_decommitted_size += decommit.size;
    EXPECT_EQ(decommit.mode, Allocator::DecommitMode::kAggressive);
  }
  EXPECT_GE(total_decommitted_size, kBlockSize * kNumBlocks);
}

TYPED_TEST(BidirectionalFitReuseAllocatorTest, TieredDecommit) {
  const size_t kAlignment = sizeof(void*);

  // In this test, each allocate call will allocate a block of size 64KB (+
  // metadata for InPlace). Since allocation_increment is 0, each will trigger a
  // fallback allocation. So we pass blocks directly: 1 block retained, 2 blocks
  // conservatively decommitted.
  this->ResetAllocatorWithTieredDecommitSupport(/*retain_blocks=*/1,
                                                /*conservative_blocks=*/2);

  // Allocate 4 blocks of 64KB each.
  // Block 1 (0 - 64KB) fits entirely in the retain window.
  // Block 2 (64KB - 128KB) falls in the conservative window.
  // Block 3 (128KB - 192KB) falls in the conservative window (starts at 128KB,
  // bytes_past_retain=64KB < 128KB). Block 4 (192KB - 256KB) falls in the
  // aggressive window (starts at 192KB, bytes_past_retain=128KB >= 128KB).
  const size_t kBlockSize = 64 * 1024;
  void* block1 = this->allocator_->Allocate(kBlockSize, kAlignment);
  void* block2 = this->allocator_->Allocate(kBlockSize, kAlignment);
  void* block3 = this->allocator_->Allocate(kBlockSize, kAlignment);
  void* block4 = this->allocator_->Allocate(kBlockSize, kAlignment);

  EXPECT_TRUE(block1 != nullptr);
  EXPECT_TRUE(block2 != nullptr);
  EXPECT_TRUE(block3 != nullptr);
  EXPECT_TRUE(block4 != nullptr);
  EXPECT_EQ(this->mock_fallback_allocator_->decommits.size(), 0U);

  // Free them. The allocator should batch them and process when idle.
  this->allocator_->Free(block1);
  this->allocator_->Free(block2);
  this->allocator_->Free(block3);
  this->allocator_->Free(block4);
  this->allocator_->DecommitAllDecommitableBlocks();

  // Block 1 (retain) is skipped. Block 2, 3, 4 should be decommitted.
  EXPECT_EQ(this->mock_fallback_allocator_->decommits.size(), 3U);

  bool found_block2 = false;
  bool found_block3 = false;
  bool found_block4 = false;
  for (const auto& decommit : this->mock_fallback_allocator_->decommits) {
    uint8_t* fallback_ptr = static_cast<uint8_t*>(decommit.memory);
    size_t fallback_size = decommit.size;
    uint8_t* ptr2 = static_cast<uint8_t*>(block2);
    uint8_t* ptr3 = static_cast<uint8_t*>(block3);
    uint8_t* ptr4 = static_cast<uint8_t*>(block4);

    if (ptr2 >= fallback_ptr && ptr2 < fallback_ptr + fallback_size) {
      found_block2 = true;
      EXPECT_EQ(decommit.mode, Allocator::DecommitMode::kConservative);
    }
    if (ptr3 >= fallback_ptr && ptr3 < fallback_ptr + fallback_size) {
      found_block3 = true;
      EXPECT_EQ(decommit.mode, Allocator::DecommitMode::kConservative);
    }
    if (ptr4 >= fallback_ptr && ptr4 < fallback_ptr + fallback_size) {
      found_block4 = true;
      EXPECT_EQ(decommit.mode, Allocator::DecommitMode::kAggressive);
    }
  }

  EXPECT_TRUE(found_block2);
  EXPECT_TRUE(found_block3);
  EXPECT_TRUE(found_block4);
}

TYPED_TEST(BidirectionalFitReuseAllocatorTest,
           TryToDecommitOneBlockGraceDelay) {
  constexpr size_t kAlignment = sizeof(void*);
  constexpr size_t kBlockSize = 64 * 1024;

  this->ResetAllocatorWithTieredDecommitSupport(
      /*retain_blocks=*/1,
      /*conservative_decommit_blocks=*/0);

  void* block1 = this->allocator_->Allocate(kBlockSize, kAlignment);
  void* block2 = this->allocator_->Allocate(kBlockSize, kAlignment);
  ASSERT_NE(block1, nullptr);
  ASSERT_NE(block2, nullptr);

  // Freeing both blocks reaches idle and reclaims fallback blocks.
  const int64_t before_reclaim_us = CurrentMonotonicTime();
  this->allocator_->Free(block1);
  this->allocator_->Free(block2);
  const int64_t after_reclaim_us = CurrentMonotonicTime();
  EXPECT_EQ(this->mock_fallback_allocator_->decommits.size(), 0U);

  // Before the grace delay elapses, TryToDecommitOneBlock() should not
  // decommit any blocks.
  this->allocator_->TryToDecommitOneBlock();
  this->allocator_->TryToDecommitOneBlock(
      before_reclaim_us + ReuseAllocatorBase::kDecommitGraceDelayUs - 1);
  EXPECT_EQ(this->mock_fallback_allocator_->decommits.size(), 0U);

  // Once the grace delay has elapsed, the non-retained block is decommitted.
  this->allocator_->TryToDecommitOneBlock(
      after_reclaim_us + ReuseAllocatorBase::kDecommitGraceDelayUs);
  EXPECT_EQ(this->mock_fallback_allocator_->decommits.size(), 1U);

  // Re-allocating both blocks re-activates the decommitted block cleanly.
  block1 = this->allocator_->Allocate(kBlockSize, kAlignment);
  block2 = this->allocator_->Allocate(kBlockSize, kAlignment);
  ASSERT_NE(block1, nullptr);
  ASSERT_NE(block2, nullptr);

  this->allocator_->Free(block1);
  this->allocator_->Free(block2);
}

TYPED_TEST(BidirectionalFitReuseAllocatorTest,
           GraceDelayRestartsOnBlockReuseAndNoDecommitOnAllocate) {
  constexpr size_t kAlignment = sizeof(void*);
  constexpr size_t kBlockSize = 64 * 1024;

  this->ResetAllocatorWithTieredDecommitSupport(
      /*retain_blocks=*/1,
      /*conservative_decommit_blocks=*/0);

  void* block1 = this->allocator_->Allocate(kBlockSize, kAlignment);
  void* block2 = this->allocator_->Allocate(kBlockSize, kAlignment);
  ASSERT_NE(block1, nullptr);
  ASSERT_NE(block2, nullptr);

  this->allocator_->Free(block1);
  this->allocator_->Free(block2);
  const int64_t after_reclaim_us = CurrentMonotonicTime();
  EXPECT_EQ(this->mock_fallback_allocator_->decommits.size(), 0U);

  // Advance partway through the grace delay, then ensure the monotonic clock
  // advances by at least 1 us before reactivating block 0 via Allocate().
  this->allocator_->TryToDecommitOneBlock(
      after_reclaim_us + ReuseAllocatorBase::kDecommitGraceDelayUs / 2);
  EXPECT_EQ(this->mock_fallback_allocator_->decommits.size(), 0U);

  int64_t before_reactivate_us = CurrentMonotonicTime();
  while (before_reactivate_us <= after_reclaim_us) {
    before_reactivate_us = CurrentMonotonicTime();
  }

  // Perform > 100 Allocate()/Free() cycles on the retained block without
  // background ticks to confirm Allocate() never decommits on the hot path and
  // that reactivating block 0 restarted the grace delay for the idle tail
  // block.
  void* active = this->allocator_->Allocate(512, kAlignment);
  const int64_t after_reactivate_us = CurrentMonotonicTime();
  ASSERT_NE(active, nullptr);
  for (int i = 0; i < 120; ++i) {
    void* temp = this->allocator_->Allocate(256, kAlignment);
    ASSERT_NE(temp, nullptr);
    this->allocator_->Free(temp);
  }
  EXPECT_EQ(this->mock_fallback_allocator_->decommits.size(), 0U);

  // Because reactivating block 0 restarted the grace delay, the original
  // deadline and any timestamp before the new deadline must not decommit.
  this->allocator_->TryToDecommitOneBlock(
      after_reclaim_us + ReuseAllocatorBase::kDecommitGraceDelayUs);
  this->allocator_->TryToDecommitOneBlock(
      before_reactivate_us + ReuseAllocatorBase::kDecommitGraceDelayUs - 1);
  EXPECT_EQ(this->mock_fallback_allocator_->decommits.size(), 0U);

  this->allocator_->TryToDecommitOneBlock(
      after_reactivate_us + ReuseAllocatorBase::kDecommitGraceDelayUs);
  EXPECT_EQ(this->mock_fallback_allocator_->decommits.size(), 1U);

  this->allocator_->Free(active);
}

TYPED_TEST(BidirectionalFitReuseAllocatorTest,
           SuspendAndResumeImmediateDecommit) {
  constexpr size_t kAlignment = sizeof(void*);
  constexpr size_t kBlockSize = 64 * 1024;

  this->ResetAllocatorWithTieredDecommitSupport(
      /*retain_blocks=*/1,
      /*conservative_decommit_blocks=*/0);

  void* block1 = this->allocator_->Allocate(kBlockSize, kAlignment);
  void* block2 = this->allocator_->Allocate(kBlockSize, kAlignment);
  ASSERT_NE(block1, nullptr);
  ASSERT_NE(block2, nullptr);

  // Case 1: Pool is already idle inside the grace period when
  // SetSuspended(true) arrives -> non-retained block is decommitted
  // immediately.
  this->allocator_->Free(block1);
  this->allocator_->Free(block2);
  EXPECT_EQ(this->mock_fallback_allocator_->decommits.size(), 0U);

  this->allocator_->SetSuspended(true);
  EXPECT_EQ(this->mock_fallback_allocator_->decommits.size(), 1U);

  // Resume and reactivate both blocks.
  this->allocator_->SetSuspended(false);
  block1 = this->allocator_->Allocate(kBlockSize, kAlignment);
  block2 = this->allocator_->Allocate(kBlockSize, kAlignment);
  ASSERT_NE(block1, nullptr);
  ASSERT_NE(block2, nullptr);

  // Case 2: App suspends while playback is still active; active blocks are
  // untouched at SetSuspended(true), and decommit happens immediately as soon
  // as the last block is freed.
  this->allocator_->SetSuspended(true);
  EXPECT_EQ(this->mock_fallback_allocator_->decommits.size(), 1U);

  this->allocator_->Free(block1);
  EXPECT_EQ(this->mock_fallback_allocator_->decommits.size(), 1U);
  this->allocator_->Free(block2);
  EXPECT_EQ(this->mock_fallback_allocator_->decommits.size(), 2U);

  // Case 3: Resuming restores normal foreground grace-period deferral.
  this->allocator_->SetSuspended(false);
  block1 = this->allocator_->Allocate(kBlockSize, kAlignment);
  block2 = this->allocator_->Allocate(kBlockSize, kAlignment);
  ASSERT_NE(block1, nullptr);
  ASSERT_NE(block2, nullptr);

  this->allocator_->Free(block1);
  this->allocator_->Free(block2);
  EXPECT_EQ(this->mock_fallback_allocator_->decommits.size(), 2U);
}

TYPED_TEST(BidirectionalFitReuseAllocatorTest,
           AggressiveSuspendImmediateDecommit) {
  constexpr size_t kAlignment = sizeof(void*);
  constexpr size_t kBlockSize = 64 * 1024;

  this->ResetAllocatorWithTieredDecommitSupport(
      /*retain_blocks=*/1,
      /*conservative_decommit_blocks=*/0,
      /*aggressive_decommit_on_suspend=*/true,
      /*memset_on_reclaim=*/true,
      /*mark_as_cold_on_reclaim=*/true);

  void* block1 = this->allocator_->Allocate(kBlockSize, kAlignment);
  void* block2 = this->allocator_->Allocate(kBlockSize, kAlignment);
  ASSERT_NE(block1, nullptr);
  ASSERT_NE(block2, nullptr);

  // While not suspended, DecommitAllDecommitableBlocks(false) still honors
  // `retain_blocks=1` even though `aggressive_decommit_on_suspend` is enabled.
  this->allocator_->Free(block1);
  this->allocator_->Free(block2);
  // Both blocks received kCold on foreground reclaim; now clear records and
  // call DecommitAllDecommitableBlocks(false).
  ASSERT_EQ(this->mock_fallback_allocator_->decommits.size(), 2U);
  EXPECT_EQ(this->mock_fallback_allocator_->decommits[0].mode,
            Allocator::DecommitMode::kCold);
  this->mock_fallback_allocator_->decommits.clear();

  this->allocator_->DecommitAllDecommitableBlocks(
      /*include_retained_blocks=*/false);
  EXPECT_EQ(this->mock_fallback_allocator_->decommits.size(), 1U);

  // Reactivate both blocks, enter suspend, and free: both blocks (including
  // retained) are aggressively decommitted immediately without redundant kCold
  // calls.
  this->mock_fallback_allocator_->decommits.clear();
  block1 = this->allocator_->Allocate(kBlockSize, kAlignment);
  block2 = this->allocator_->Allocate(kBlockSize, kAlignment);
  ASSERT_NE(block1, nullptr);
  ASSERT_NE(block2, nullptr);

  this->allocator_->SetSuspended(true);
  this->allocator_->Free(block1);
  this->allocator_->Free(block2);
  ASSERT_EQ(this->mock_fallback_allocator_->decommits.size(), 2U);
  EXPECT_EQ(this->mock_fallback_allocator_->decommits[0].mode,
            Allocator::DecommitMode::kAggressive);
  EXPECT_EQ(this->mock_fallback_allocator_->decommits[1].mode,
            Allocator::DecommitMode::kAggressive);
}

// Covers the user journey where playback pauses or stops while a single
// decoder buffer remains pinned (partial pool occupancy): deferred frees must
// be flushed once the idle grace delay elapses so freed spans are returned to
// the OS without disturbing the live buffer.
TYPED_TEST(BidirectionalFitReuseAllocatorTest,
           DecommitFreeSpansFlushesPendingFreesWithPinnedBuffer) {
  constexpr size_t kAlignment = sizeof(void*);
  constexpr size_t kPinnedSize = 1024;
  constexpr size_t kTransientSize = 64 * 1024;
  constexpr int kTransientCount = 20;

  this->ResetAllocatorWithFreeSpanDecommitSupport(
      /*initial_capacity=*/0, /*allocation_increment=*/512 * 1024);

  void* pinned = this->allocator_->Allocate(kPinnedSize, kAlignment);
  ASSERT_NE(pinned, nullptr);
  memset(pinned, 0xAB, kPinnedSize);
  const size_t pinned_allocated = this->allocator_->GetAllocated();

  std::vector<void*> transients;
  transients.reserve(kTransientCount);
  for (int i = 0; i < kTransientCount; ++i) {
    void* buf = this->allocator_->Allocate(kTransientSize, kAlignment);
    ASSERT_NE(buf, nullptr);
    transients.push_back(buf);
  }
  const size_t total_allocated = this->allocator_->GetAllocated();
  ASSERT_GT(total_allocated, pinned_allocated);

  for (void* buf : transients) {
    this->allocator_->Free(buf);
  }
  const int64_t after_free_us = CurrentMonotonicTime();

  // EmbeddedMetadataReuseAllocatorBase defers frees in pending_frees_ whenever
  // at least one buffer remains live, so GetAllocated() stays elevated until
  // DecommitFreeSpans() flushes pending frees.
  if constexpr (std::is_same_v<TypeParam,
                               starboard::EmbeddedMetadataReuseAllocatorBase>) {
    EXPECT_EQ(this->allocator_->GetAllocated(), total_allocated);
  }
  EXPECT_EQ(this->mock_fallback_allocator_->decommits.size(), 0U);

  this->allocator_->DecommitFreeSpans(
      /*retain_bytes=*/0, /*min_span_bytes=*/64 * 1024,
      /*ignore_grace_delay=*/false,
      after_free_us + ReuseAllocatorBase::kDecommitGraceDelayUs);

  EXPECT_EQ(this->allocator_->GetAllocated(), pinned_allocated);
  ASSERT_GT(this->mock_fallback_allocator_->decommits.size(), 0U);

  size_t total_decommitted = 0;
  const uintptr_t pinned_start = reinterpret_cast<uintptr_t>(pinned);
  const uintptr_t pinned_end = pinned_start + kPinnedSize;
  for (const auto& record : this->mock_fallback_allocator_->decommits) {
    EXPECT_EQ(record.mode, Allocator::DecommitMode::kAggressive);
    const uintptr_t start = reinterpret_cast<uintptr_t>(record.memory);
    const uintptr_t end = start + record.size;
    EXPECT_TRUE(end <= pinned_start || start >= pinned_end)
        << "Decommit range overlapped live pinned buffer.";
    total_decommitted += record.size;
  }
  EXPECT_GE(total_decommitted, kTransientCount * kTransientSize);

  // Repeat call with the same retain budget must be an O(1) no-op.
  const size_t decommits_after_first_pass =
      this->mock_fallback_allocator_->decommits.size();
  this->allocator_->DecommitFreeSpans(
      /*retain_bytes=*/0, /*min_span_bytes=*/64 * 1024,
      /*ignore_grace_delay=*/false,
      after_free_us + 2 * ReuseAllocatorBase::kDecommitGraceDelayUs);
  EXPECT_EQ(this->mock_fallback_allocator_->decommits.size(),
            decommits_after_first_pass);

  // Live pinned buffer payload must remain untouched.
  const uint8_t* pinned_bytes = static_cast<const uint8_t*>(pinned);
  for (size_t i = 0; i < kPinnedSize; ++i) {
    ASSERT_EQ(pinned_bytes[i], 0xAB);
  }

  this->allocator_->Free(pinned);
  EXPECT_EQ(this->allocator_->GetAllocated(), 0U);
}

// Covers the user journey during active playback/seeks (grace delay protects
// hot buffers from premature decommit), steady idle (keeps a retained free
// window committed and avoids redundant madvise passes), and critical memory
// pressure (releases the previously retained window even with no new frees).
TYPED_TEST(BidirectionalFitReuseAllocatorTest,
           DecommitFreeSpansRespectsGraceDelayAndRetainWindow) {
  constexpr size_t kAlignment = sizeof(void*);
  constexpr size_t kPoolSize = 2 * 1024 * 1024;
  constexpr size_t kPinnedSize = 1024;
  constexpr size_t kRetainBytes = 512 * 1024;
  constexpr size_t kMinSpanBytes = 64 * 1024;

  this->ResetAllocatorWithFreeSpanDecommitSupport(
      /*initial_capacity=*/kPoolSize, /*allocation_increment=*/0);

  void* pinned = this->allocator_->Allocate(kPinnedSize, kAlignment);
  ASSERT_NE(pinned, nullptr);
  const size_t pinned_allocated = this->allocator_->GetAllocated();

  void* transient = this->allocator_->Allocate(1024 * 1024, kAlignment);
  ASSERT_NE(transient, nullptr);
  const size_t allocated_both = this->allocator_->GetAllocated();

  const int64_t before_free_us = CurrentMonotonicTime();
  this->allocator_->Free(transient);
  const int64_t after_free_us = CurrentMonotonicTime();

  // Inside the grace delay, periodic decommit must do no work at all.
  this->allocator_->DecommitFreeSpans(
      kRetainBytes, kMinSpanBytes, /*ignore_grace_delay=*/false,
      before_free_us + ReuseAllocatorBase::kDecommitGraceDelayUs - 1);
  EXPECT_EQ(this->mock_fallback_allocator_->decommits.size(), 0U);
  if constexpr (std::is_same_v<TypeParam,
                               starboard::EmbeddedMetadataReuseAllocatorBase>) {
    EXPECT_EQ(this->allocator_->GetAllocated(), allocated_both);
  }

  // Once the grace delay elapses, pending frees flush and only bytes beyond
  // kRetainBytes are decommitted.
  this->allocator_->DecommitFreeSpans(
      kRetainBytes, kMinSpanBytes, /*ignore_grace_delay=*/false,
      after_free_us + ReuseAllocatorBase::kDecommitGraceDelayUs);
  EXPECT_EQ(this->allocator_->GetAllocated(), pinned_allocated);
  ASSERT_EQ(this->mock_fallback_allocator_->decommits.size(), 1U);
  const size_t expected_free_bytes =
      this->allocator_->GetCapacity() - pinned_allocated;
  EXPECT_EQ(this->mock_fallback_allocator_->decommits[0].size,
            expected_free_bytes - kRetainBytes);
  EXPECT_EQ(this->mock_fallback_allocator_->decommits[0].mode,
            Allocator::DecommitMode::kAggressive);

  // Calling again with the same retain window performs no redundant decommits.
  this->allocator_->DecommitFreeSpans(
      kRetainBytes, kMinSpanBytes, /*ignore_grace_delay=*/false,
      after_free_us + 2 * ReuseAllocatorBase::kDecommitGraceDelayUs);
  EXPECT_EQ(this->mock_fallback_allocator_->decommits.size(), 1U);

  // Critical pressure (retain_bytes = 0, ignore_grace_delay = true) releases
  // the previously retained span even though no new Free() occurred.
  this->mock_fallback_allocator_->decommits.clear();
  this->allocator_->DecommitFreeSpans(
      /*retain_bytes=*/0, kMinSpanBytes, /*ignore_grace_delay=*/true,
      after_free_us);
  ASSERT_EQ(this->mock_fallback_allocator_->decommits.size(), 1U);
  EXPECT_EQ(this->mock_fallback_allocator_->decommits[0].size,
            expected_free_bytes);

  // Repeated critical call with no new frees is also an O(1) no-op.
  this->allocator_->DecommitFreeSpans(
      /*retain_bytes=*/0, kMinSpanBytes, /*ignore_grace_delay=*/true,
      after_free_us);
  EXPECT_EQ(this->mock_fallback_allocator_->decommits.size(), 1U);

  this->allocator_->Free(pinned);
  EXPECT_EQ(this->allocator_->GetAllocated(), 0U);
}

// Covers the edge case where a single coalesced free span straddles the
// retain budget: the excess tail must be skipped when below min_span_bytes and
// decommitted starting immediately after the retained prefix when at or above
// min_span_bytes.
TYPED_TEST(BidirectionalFitReuseAllocatorTest,
           DecommitFreeSpansStraddlingRetainBudget) {
  constexpr size_t kAlignment = sizeof(void*);
  constexpr size_t kPoolSize = 2 * 1024 * 1024;
  constexpr size_t kPinnedSize = 1024;
  constexpr size_t kMinSpanBytes = 64 * 1024;

  this->ResetAllocatorWithFreeSpanDecommitSupport(
      /*initial_capacity=*/kPoolSize, /*allocation_increment=*/0);

  void* pinned = this->allocator_->Allocate(kPinnedSize, kAlignment);
  ASSERT_NE(pinned, nullptr);
  const size_t pinned_allocated = this->allocator_->GetAllocated();

  void* transient = this->allocator_->Allocate(1024 * 1024, kAlignment);
  ASSERT_NE(transient, nullptr);
  this->allocator_->Free(transient);

  const size_t exact_free_span_size =
      this->allocator_->GetCapacity() - pinned_allocated;
  ASSERT_GT(exact_free_span_size, 256U * 1024U);

  // Straddling tail of 32 KB is below min_span_bytes (64 KB) -> no decommit.
  const size_t retain_leaving_small_tail = exact_free_span_size - 32 * 1024;
  this->allocator_->DecommitFreeSpans(retain_leaving_small_tail, kMinSpanBytes,
                                      /*ignore_grace_delay=*/true);
  EXPECT_EQ(this->allocator_->GetAllocated(), pinned_allocated);
  EXPECT_EQ(this->mock_fallback_allocator_->decommits.size(), 0U);

  // Lowering retain_bytes so the straddling tail is 128 KB (>= 64 KB) must
  // decommit exactly the 128 KB tail starting after the retained prefix.
  const size_t retain_leaving_large_tail = exact_free_span_size - 128 * 1024;
  this->allocator_->DecommitFreeSpans(retain_leaving_large_tail, kMinSpanBytes,
                                      /*ignore_grace_delay=*/true);
  ASSERT_EQ(this->mock_fallback_allocator_->decommits.size(), 1U);
  EXPECT_EQ(this->mock_fallback_allocator_->decommits[0].size, 128U * 1024U);
  EXPECT_EQ(this->mock_fallback_allocator_->decommits[0].mode,
            Allocator::DecommitMode::kAggressive);

  const uintptr_t decommit_start = reinterpret_cast<uintptr_t>(
      this->mock_fallback_allocator_->decommits[0].memory);
  const uintptr_t expected_start =
      reinterpret_cast<uintptr_t>(this->buffer_.get()) + pinned_allocated +
      retain_leaving_large_tail;
  EXPECT_EQ(decommit_start, expected_start);

  this->allocator_->Free(pinned);
  EXPECT_EQ(this->allocator_->GetAllocated(), 0U);
}

// Covers the user journey where small live decoder buffers share OS memory
// pages with adjacent freed video buffers: free-span decommit must release
// only strictly interior pages via madvise(MADV_DONTNEED) while keeping
// neighboring unaligned live buffers and their embedded metadata intact.
TYPED_TEST(BidirectionalFitReuseAllocatorTest,
           DecommitFreeSpansPreservesAdjacentUnalignedLiveBuffers) {
  class RealMadviseFallbackAllocator : public FixedNoFreeAllocator {
   public:
    RealMadviseFallbackAllocator(void* memory_start,
                                 size_t memory_size,
                                 size_t page_size)
        : FixedNoFreeAllocator(memory_start, memory_size),
          page_size_(page_size) {}

    void Decommit(void* memory,
                  size_t size,
                  Allocator::DecommitMode mode) override {
      uint8_t* start = static_cast<uint8_t*>(memory);
      uint8_t* end = start + size;
      uint8_t* aligned_start = AlignUp(start, page_size_);
      uint8_t* aligned_end = AlignDown(end, page_size_);
      if (aligned_start < aligned_end) {
        size_t aligned_size = static_cast<size_t>(aligned_end - aligned_start);
        ASSERT_EQ(madvise(aligned_start, aligned_size, MADV_DONTNEED), 0);
        decommitted_ranges_.push_back(
            {reinterpret_cast<uintptr_t>(aligned_start), aligned_size});
      }
    }

    struct Range {
      uintptr_t start;
      size_t size;
    };

    const std::vector<Range>& decommitted_ranges() const {
      return decommitted_ranges_;
    }

   private:
    size_t page_size_;
    std::vector<Range> decommitted_ranges_;
  };

  const size_t page_size = static_cast<size_t>(sysconf(_SC_PAGESIZE));
  ASSERT_GT(page_size, 0U);
  const size_t kMappingSize = 1024 * 1024;
  void* mapping = mmap(nullptr, kMappingSize, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  ASSERT_NE(mapping, MAP_FAILED);

  {
    RealMadviseFallbackAllocator fallback(mapping, kMappingSize, page_size);
    BidirectionalFitReuseAllocator<TypeParam> allocator(
        &fallback, /*initial_capacity=*/kMappingSize,
        /*small_allocation_threshold=*/0, /*allocation_increment=*/0,
        /*enable_decommit_on_idle=*/true,
        /*retain_blocks=*/0, /*conservative_decommit_blocks=*/0,
        /*aggressive_decommit_on_suspend=*/false,
        /*memset_on_reclaim=*/false, /*mark_as_cold_on_reclaim=*/false);

    constexpr size_t kAlignment = sizeof(void*);
    constexpr size_t kLiveSize = 1000;
    constexpr size_t kMiddleSize = 256 * 1024;

    void* live_left = allocator.Allocate(kLiveSize, kAlignment);
    void* middle_freed = allocator.Allocate(kMiddleSize, kAlignment);
    void* live_right = allocator.Allocate(kLiveSize, kAlignment);
    ASSERT_NE(live_left, nullptr);
    ASSERT_NE(middle_freed, nullptr);
    ASSERT_NE(live_right, nullptr);

    // Confirm the freed span actually shares unaligned OS pages with both
    // neighboring live buffers.
    const uintptr_t left_end =
        reinterpret_cast<uintptr_t>(live_left) + kLiveSize;
    const uintptr_t middle_start = reinterpret_cast<uintptr_t>(middle_freed);
    const uintptr_t middle_end = middle_start + kMiddleSize;
    const uintptr_t right_start = reinterpret_cast<uintptr_t>(live_right);
    ASSERT_EQ(AlignDown(left_end - 1, page_size),
              AlignDown(middle_start, page_size));
    ASSERT_EQ(AlignDown(middle_end - 1, page_size),
              AlignDown(right_start, page_size));

    memset(live_left, 0xA5, kLiveSize);
    memset(middle_freed, 0x5A, kMiddleSize);
    memset(live_right, 0x3C, kLiveSize);

    allocator.Free(middle_freed);
    allocator.DecommitFreeSpans(/*retain_bytes=*/0,
                                /*min_span_bytes=*/64 * 1024,
                                /*ignore_grace_delay=*/true);

    // Verify at least one aligned interior page range was truly decommitted
    // via MADV_DONTNEED (anonymous pages read back as zero on Linux).
    ASSERT_FALSE(fallback.decommitted_ranges().empty());
    bool observed_middle_decommit = false;
    for (const auto& range : fallback.decommitted_ranges()) {
      const uintptr_t range_start = range.start;
      const uintptr_t range_end = range_start + range.size;
      EXPECT_TRUE(range_end <= reinterpret_cast<uintptr_t>(live_left) ||
                  range_start >= left_end);
      EXPECT_TRUE(range_end <= right_start ||
                  range_start >= right_start + kLiveSize);
      if (range_start >= middle_start && range_end <= middle_end &&
          range.size >= kMiddleSize - 2 * page_size) {
        observed_middle_decommit = true;
        const uint8_t* range_bytes =
            reinterpret_cast<const uint8_t*>(range.start);
        EXPECT_EQ(range_bytes[0], 0);
        EXPECT_EQ(range_bytes[range.size - 1], 0);
      }
    }
    EXPECT_TRUE(observed_middle_decommit);

    // Verify both adjacent live buffers survived completely intact.
    const uint8_t* left_bytes = static_cast<const uint8_t*>(live_left);
    const uint8_t* right_bytes = static_cast<const uint8_t*>(live_right);
    for (size_t i = 0; i < kLiveSize; ++i) {
      ASSERT_EQ(left_bytes[i], 0xA5);
      ASSERT_EQ(right_bytes[i], 0x3C);
    }

    // Freeing both live buffers verifies embedded metadata on the shared
    // boundary pages remained uncorrupted.
    allocator.Free(live_left);
    allocator.Free(live_right);
    EXPECT_EQ(allocator.GetAllocated(), 0U);
  }

  ASSERT_EQ(munmap(mapping, kMappingSize), 0);
}

}  // namespace starboard
