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

#include <cstddef>
#include <cstdint>
#include <memory>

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
      auto it = active_allocations_.find(memory);
      EXPECT_NE(it, active_allocations_.end())
          << "Decommitting a pointer not allocated by this fallback allocator.";
      if (it != active_allocations_.end()) {
        EXPECT_EQ(it->second, size)
            << "Decommit size does not exactly match the allocated size.";
      }

      decommits.push_back({memory, size, mode});
      decommit_count++;
    }

    struct DecommitRecord {
      void* memory;
      size_t size;
      Allocator::DecommitMode mode;
    };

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

  void ResetAllocatorWithPerBlockRelease(size_t allocation_increment,
                                         size_t retain_blocks,
                                         int64_t grace_delay_us) {
    void* tmp = nullptr;
    std::ignore = posix_memalign(&tmp, Allocator::kMinAlignment, kBufferSize);
    buffer_.reset(static_cast<uint8_t*>(tmp));

    auto fallback_allocator =
        std::make_unique<MockDecommitAllocator>(buffer_.get(), kBufferSize);
    mock_fallback_allocator_ = fallback_allocator.get();

    allocator_ =
        std::make_unique<BidirectionalFitReuseAllocator<ReuseAllocatorBase>>(
            mock_fallback_allocator_, /*initial_capacity=*/0,
            /*small_allocation_threshold=*/512, allocation_increment,
            /*enable_decommit_on_idle=*/false, retain_blocks,
            /*conservative_decommit_blocks=*/0,
            /*aggressive_decommit_on_suspend=*/false,
            /*memset_on_reclaim=*/false, /*mark_as_cold_on_reclaim=*/false);
    allocator_->SetReleaseEmptyFallbackBlocks(true, grace_delay_us);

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

TYPED_TEST(BidirectionalFitReuseAllocatorTest,
           PerBlockReleaseImmediateRespectsRetainBlocks) {
  constexpr size_t kSlabSize = 256 * 1024;
  constexpr size_t kAllocSize = 200 * 1024;

  this->ResetAllocatorWithPerBlockRelease(kSlabSize, /*retain_blocks=*/1,
                                          /*grace_delay_us=*/0);

  void* b0 = this->allocator_->Allocate(kAllocSize);
  void* b1 = this->allocator_->Allocate(kAllocSize);
  void* b2 = this->allocator_->Allocate(kAllocSize);
  void* b3 = this->allocator_->Allocate(kAllocSize);
  ASSERT_NE(b0, nullptr);
  ASSERT_NE(b1, nullptr);
  ASSERT_NE(b2, nullptr);
  ASSERT_NE(b3, nullptr);
  EXPECT_EQ(this->allocator_->GetCapacity(), 4 * kSlabSize);

  // Keep b0 live while emptying slabs 1, 2, 3 during active playback.
  // Slab 1 stays retained (1 <= retain_blocks=1).
  this->allocator_->Free(b1);
  EXPECT_EQ(this->allocator_->GetCapacity(), 4 * kSlabSize);
  EXPECT_EQ(this->mock_fallback_allocator_->decommits.size(), 0U);

  // Slabs 2 and 3 exceed retain_blocks=1 and release immediately (Decommit +
  // Free), even though FixedNoFreeAllocator backed them at contiguous
  // addresses (confirming cross-slab merging is prevented).
  this->allocator_->Free(b2);
  EXPECT_EQ(this->allocator_->GetCapacity(), 3 * kSlabSize);
  EXPECT_EQ(this->mock_fallback_allocator_->decommits.size(), 1U);
  EXPECT_EQ(this->mock_fallback_allocator_->decommits[0].mode,
            Allocator::DecommitMode::kAggressive);

  this->allocator_->Free(b3);
  EXPECT_EQ(this->allocator_->GetCapacity(), 2 * kSlabSize);
  EXPECT_EQ(this->mock_fallback_allocator_->decommits.size(), 2U);

  // Re-allocating reuses the retained empty slab without growing capacity.
  void* b4 = this->allocator_->Allocate(kAllocSize);
  ASSERT_NE(b4, nullptr);
  EXPECT_EQ(this->allocator_->GetCapacity(), 2 * kSlabSize);
  EXPECT_EQ(this->mock_fallback_allocator_->decommits.size(), 2U);

  // Draining to zero retains 1 slab and releases the other.
  this->allocator_->Free(b4);
  this->allocator_->Free(b0);
  EXPECT_EQ(this->allocator_->GetCapacity(), 1 * kSlabSize);
  EXPECT_EQ(this->mock_fallback_allocator_->decommits.size(), 3U);
}

TYPED_TEST(BidirectionalFitReuseAllocatorTest,
           PerBlockReleaseGraceDelayReusesBeforeExpiryAndReleasesAfter) {
  constexpr size_t kSlabSize = 256 * 1024;
  constexpr size_t kAllocSize = 200 * 1024;
  constexpr int64_t kGraceUs = 60'000'000;  // 60 s (immune to test jitter).

  this->ResetAllocatorWithPerBlockRelease(kSlabSize, /*retain_blocks=*/1,
                                          kGraceUs);

  void* b0 = this->allocator_->Allocate(kAllocSize);
  void* b1 = this->allocator_->Allocate(kAllocSize);
  void* b2 = this->allocator_->Allocate(kAllocSize);
  void* b3 = this->allocator_->Allocate(kAllocSize);
  ASSERT_NE(b0, nullptr);
  ASSERT_NE(b1, nullptr);
  ASSERT_NE(b2, nullptr);
  ASSERT_NE(b3, nullptr);
  EXPECT_EQ(this->allocator_->GetCapacity(), 4 * kSlabSize);

  const int64_t before_free_us = CurrentMonotonicTime();
  this->allocator_->Free(b1);
  this->allocator_->Free(b2);
  this->allocator_->Free(b3);
  // Flush deferred frees and stage excess slabs 2 & 3 at |before_free_us|.
  this->allocator_->TryToDecommitOneBlock(before_free_us);
  const int64_t after_stage_us = CurrentMonotonicTime();

  // Before grace delay expires: nothing released yet.
  this->allocator_->TryToDecommitOneBlock(before_free_us + kGraceUs - 1);
  EXPECT_EQ(this->allocator_->GetCapacity(), 4 * kSlabSize);
  EXPECT_EQ(this->mock_fallback_allocator_->decommits.size(), 0U);

  // Re-allocating 2 slabs before grace expires reuses retained slab 1 and
  // staged hot slab 2 with zero decommits and zero capacity growth.
  void* r1 = this->allocator_->Allocate(kAllocSize);
  void* r2 = this->allocator_->Allocate(kAllocSize);
  ASSERT_NE(r1, nullptr);
  ASSERT_NE(r2, nullptr);
  EXPECT_EQ(this->allocator_->GetCapacity(), 4 * kSlabSize);
  EXPECT_EQ(this->mock_fallback_allocator_->decommits.size(), 0U);

  // Once grace delay expires, the remaining unused staged slab (slab 3) is
  // released back to the fallback allocator.
  this->allocator_->TryToDecommitOneBlock(after_stage_us + kGraceUs);
  EXPECT_EQ(this->allocator_->GetCapacity(), 3 * kSlabSize);
  EXPECT_EQ(this->mock_fallback_allocator_->decommits.size(), 1U);

  this->allocator_->Free(r2);
  this->allocator_->Free(r1);
  this->allocator_->Free(b0);
}

TYPED_TEST(BidirectionalFitReuseAllocatorTest,
           PerBlockReleaseSuspendImmediatelyReleasesStagedBlocks) {
  constexpr size_t kSlabSize = 256 * 1024;
  constexpr size_t kAllocSize = 200 * 1024;
  constexpr int64_t kGraceUs = 60'000'000;

  this->ResetAllocatorWithPerBlockRelease(kSlabSize, /*retain_blocks=*/1,
                                          kGraceUs);

  void* b0 = this->allocator_->Allocate(kAllocSize);
  void* b1 = this->allocator_->Allocate(kAllocSize);
  void* b2 = this->allocator_->Allocate(kAllocSize);
  ASSERT_NE(b0, nullptr);
  ASSERT_NE(b1, nullptr);
  ASSERT_NE(b2, nullptr);
  EXPECT_EQ(this->allocator_->GetCapacity(), 3 * kSlabSize);

  this->allocator_->Free(b1);
  this->allocator_->Free(b2);
  this->allocator_->TryToDecommitOneBlock(CurrentMonotonicTime());
  // Slab 2 is staged with a 60 s grace delay, so capacity is still 3 slabs.
  EXPECT_EQ(this->allocator_->GetCapacity(), 3 * kSlabSize);

  // Suspending flushes & releases staged pending-release blocks immediately.
  this->allocator_->SetSuspended(true);
  EXPECT_EQ(this->allocator_->GetCapacity(), 2 * kSlabSize);
  EXPECT_EQ(this->mock_fallback_allocator_->decommits.size(), 1U);

  this->allocator_->Free(b0);
}

}  // namespace starboard
