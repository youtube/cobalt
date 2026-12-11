// Copyright 2019 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "third_party/blink/renderer/platform/wtf/allocator/partitions.h"

#include <vector>

#include "build/build_config.h"
#include "partition_alloc/memory_reclaimer.h"
#include "testing/gtest/include/gtest/gtest.h"

#if BUILDFLAG(IS_COBALT)
#include "base/allocator/partition_alloc_features.h"
#include "base/feature_list.h"
#include "base/test/scoped_feature_list.h"
#include "partition_alloc/buildflags.h"
#include "partition_alloc/partition_root.h"
#endif  // BUILDFLAG(IS_COBALT)

namespace WTF {

// Otherwise, PartitionAlloc doesn't allocate any memory, and the tests are
// meaningless.
#if !defined(MEMORY_TOOL_REPLACES_ALLOCATOR)

class PartitionsTest : public ::testing::Test {
 protected:
  void TearDown() override {
    ::partition_alloc::MemoryReclaimer::Instance()->ReclaimAll();
  }
};

TEST_F(PartitionsTest, MemoryIsInitiallyCommitted) {
  // std::vector to explicitly not use PartitionAlloc.
  std::vector<void*> allocated_pointers;

  size_t committed_before = Partitions::TotalSizeOfCommittedPages();
  // Need to allocate enough memory to require a new super page. Unless nothing
  // else in the process has allocated anything, this can be after several
  // iterations.
  while (Partitions::TotalSizeOfCommittedPages() == committed_before) {
    void* data = Partitions::BufferMalloc(100, "");
    ASSERT_TRUE(data);
    allocated_pointers.push_back(data);
  }
  size_t committed_after = Partitions::TotalSizeOfCommittedPages();

  // No buffer data committed initially, hence committed size increases.
  EXPECT_GT(committed_after, committed_before);
  // Increase is larger than the allocation.
  EXPECT_GT(committed_after, committed_before + allocated_pointers.size());

  for (void* data : allocated_pointers)
    Partitions::BufferFree(data);

  // Decommit is not triggered by deallocation.
  size_t committed_after_free = Partitions::TotalSizeOfCommittedPages();
  // >0 rather than equal to |committed_after|, since total waste in empty slot
  // spans is capped.
  EXPECT_GT(committed_after_free, 0u);
}

TEST_F(PartitionsTest, Decommit) {
  std::vector<void*> allocated_pointers;

  size_t committed_before = Partitions::TotalSizeOfCommittedPages();
  while (Partitions::TotalSizeOfCommittedPages() == committed_before) {
    void* data = Partitions::BufferMalloc(100, "");
    ASSERT_TRUE(data);
    allocated_pointers.push_back(data);
  }
  size_t committed_after = Partitions::TotalSizeOfCommittedPages();

  for (void* data : allocated_pointers)
    Partitions::BufferFree(data);

  // Decommit is not triggered by deallocation.
  EXPECT_GT(committed_after, committed_before);
  // Decommit works.
  ::partition_alloc::MemoryReclaimer::Instance()->ReclaimAll();
  EXPECT_LT(Partitions::TotalSizeOfCommittedPages(), committed_after);
}

#if BUILDFLAG(IS_COBALT)
// Covers Cobalt video streaming and browsing sessions where Blink's buffer and
// array_buffer partitions allocate non-PartitionPage-aligned chunks (for
// example under QUIC or low-latency Live) and must honor
// CobaltBlinkFewerMemoryRegions independently of malloc so 2 MiB superpages
// are not split by interior PROT_NONE tail-guard VMAs.
TEST_F(PartitionsTest, FewerMemoryRegionsMatchesFeatureForBlinkPartitions) {
  const bool expected = base::FeatureList::IsEnabled(
      base::features::kCobaltBlinkFewerMemoryRegions);
  EXPECT_EQ(expected,
            Partitions::BufferPartition()->settings.fewer_memory_regions);

  if (!Partitions::ArrayBufferPartitionInitialized()) {
    Partitions::InitializeArrayBufferPartition();
  }
  EXPECT_EQ(expected,
            Partitions::ArrayBufferPartition()->settings.fewer_memory_regions);
}

// Covers Cobalt Kimono experiment rollouts where CobaltBlinkFewerMemoryRegions
// is toggled independently of PartitionAllocFewerMemoryRegions; Blink's buffer
// and array_buffer partition options must follow only the Blink feature flag so
// experiments can isolate or roll back Blink without altering malloc.
TEST_F(PartitionsTest, FewerMemoryRegionsOptionsFollowBlinkFeatureOnly) {
  for (const bool blink_enabled : {false, true}) {
    for (const bool malloc_enabled : {false, true}) {
      SCOPED_TRACE(testing::Message()
                   << "blink_enabled=" << blink_enabled
                   << " malloc_enabled=" << malloc_enabled);
      base::test::ScopedFeatureList scoped_features;
      std::vector<base::test::FeatureRef> enabled;
      std::vector<base::test::FeatureRef> disabled;
      (blink_enabled ? enabled : disabled)
          .push_back(base::features::kCobaltBlinkFewerMemoryRegions);
#if PA_BUILDFLAG(USE_PARTITION_ALLOC_AS_MALLOC)
      (malloc_enabled ? enabled : disabled)
          .push_back(base::features::kPartitionAllocFewerMemoryRegions);
#else
      if (malloc_enabled) {
        continue;
      }
#endif  // PA_BUILDFLAG(USE_PARTITION_ALLOC_AS_MALLOC)
      scoped_features.InitWithFeatures(enabled, disabled);

      const auto expected = blink_enabled
                                ? partition_alloc::PartitionOptions::kEnabled
                                : partition_alloc::PartitionOptions::kDisabled;
      EXPECT_EQ(expected,
                Partitions::BufferPartitionOptionsForTesting()
                    .fewer_memory_regions);
      EXPECT_EQ(expected,
                Partitions::ArrayBufferPartitionOptionsForTesting()
                    .fewer_memory_regions);
    }
  }
}
#endif  // BUILDFLAG(IS_COBALT)

#endif  // !defined(MEMORY_TOOL_REPLACES_ALLOCATOR)

}  // namespace WTF
