// Copyright 2018 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "gpu/command_buffer/service/service_transfer_cache.h"

#include "base/test/bind.h"
#include "base/test/metrics/histogram_tester.h"
#include "base/test/scoped_feature_list.h"
#include "base/test/task_environment.h"
#include "base/time/time_override.h"
#include "build/build_config.h"
#include "cc/paint/raw_memory_transfer_cache_entry.h"
#include "gpu/config/gpu_finch_features.h"
#include "gpu/config/gpu_preferences.h"
#include "testing/gtest/include/gtest/gtest.h"

#if BUILDFLAG(IS_COBALT)
#include "base/features.h"
#include "base/test/scoped_command_line.h"
#include "cc/paint/cobalt_in_process_image_registry.h"
#include "cc/paint/image_transfer_cache_entry.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "third_party/skia/include/core/SkColor.h"
#include "third_party/skia/include/core/SkPixmap.h"
#endif

namespace gpu {

constexpr int kDecoderId = 2;
constexpr auto kEntryType = cc::TransferCacheEntryType::kRawMemory;

std::unique_ptr<cc::ServiceTransferCacheEntry> CreateEntry(size_t size) {
  auto entry = std::make_unique<cc::ServiceRawMemoryTransferCacheEntry>();
  std::vector<uint8_t> data(size, 0u);
  entry->Deserialize(/*gr_context=*/nullptr, /*graphite_recorder=*/nullptr,
                     data);
  return entry;
}

TEST(ServiceTransferCacheTest, EnforcesOnPurgeMemory) {
  ServiceTransferCache cache{GpuPreferences(), base::RepeatingClosure()};
  uint32_t entry_id = 0u;
  size_t entry_size = 1024u;
  uint32_t number_of_entry = 4u;

  cache.CreateLocalEntry(
      ServiceTransferCache::EntryKey(kDecoderId, kEntryType, ++entry_id),
      CreateEntry(entry_size));
  EXPECT_EQ(cache.cache_size_for_testing(), entry_size);
  cache.PurgeMemory(
      base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_CRITICAL);
  EXPECT_EQ(cache.cache_size_for_testing(), 0u);

  cache.SetCacheSizeLimitForTesting(entry_size * number_of_entry);
  // Create 4 entries, all in the cache.
  for (uint32_t i = 0; i < number_of_entry; i++) {
    cache.CreateLocalEntry(
        ServiceTransferCache::EntryKey(kDecoderId, kEntryType, ++entry_id),
        CreateEntry(entry_size));
    EXPECT_EQ(cache.cache_size_for_testing(), entry_size * (i + 1));
  }

  // The 5th entry creates successfully. But the 1st entry will be purged due to
  // cache limits.
  cache.CreateLocalEntry(
      ServiceTransferCache::EntryKey(kDecoderId, kEntryType, ++entry_id),
      CreateEntry(entry_size));
  EXPECT_EQ(cache.cache_size_for_testing(), entry_size * 4);

  cache.PurgeMemory(
      base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_MODERATE);
  // Only 1/4 of cache limits remains.
  EXPECT_EQ(cache.cache_size_for_testing(), entry_size);
}

TEST(ServiceTransferCache, MultipleDecoderUse) {
  ServiceTransferCache cache{GpuPreferences(), base::RepeatingClosure()};
  const uint32_t entry_id = 0u;
  const size_t entry_size = 1024u;

  // Decoder 1 entry.
  int decoder1 = 1;
  auto decoder_1_entry = CreateEntry(entry_size);
  auto* decoder_1_entry_ptr = decoder_1_entry.get();
  cache.CreateLocalEntry(
      ServiceTransferCache::EntryKey(decoder1, kEntryType, entry_id),
      std::move(decoder_1_entry));

  // Decoder 2 entry.
  int decoder2 = 2;
  auto decoder_2_entry = CreateEntry(entry_size);
  auto* decoder_2_entry_ptr = decoder_2_entry.get();
  cache.CreateLocalEntry(
      ServiceTransferCache::EntryKey(decoder2, kEntryType, entry_id),
      std::move(decoder_2_entry));

  EXPECT_EQ(decoder_1_entry_ptr, cache.GetEntry(ServiceTransferCache::EntryKey(
                                     decoder1, kEntryType, entry_id)));
  EXPECT_EQ(decoder_2_entry_ptr, cache.GetEntry(ServiceTransferCache::EntryKey(
                                     decoder2, kEntryType, entry_id)));
}

TEST(ServiceTransferCache, DeleteEntriesForDecoder) {
  ServiceTransferCache cache{GpuPreferences(), base::RepeatingClosure()};
  const size_t entry_size = 1024u;
  const size_t cache_size = 4 * entry_size;
  cache.SetCacheSizeLimitForTesting(cache_size);

  // Add 2 entries for decoder 1.
  cache.CreateLocalEntry(ServiceTransferCache::EntryKey(1, kEntryType, 1),
                         CreateEntry(entry_size));
  cache.CreateLocalEntry(ServiceTransferCache::EntryKey(1, kEntryType, 2),
                         CreateEntry(entry_size));

  // Add 2 entries for decoder 2.
  cache.CreateLocalEntry(ServiceTransferCache::EntryKey(2, kEntryType, 1),
                         CreateEntry(entry_size));
  cache.CreateLocalEntry(ServiceTransferCache::EntryKey(2, kEntryType, 2),
                         CreateEntry(entry_size));

  // Erase all entries for decoder 1.
  EXPECT_EQ(cache.entries_count_for_testing(), 4u);
  cache.DeleteAllEntriesForDecoder(1);
  EXPECT_EQ(cache.entries_count_for_testing(), 2u);
  EXPECT_NE(cache.GetEntry(ServiceTransferCache::EntryKey(2, kEntryType, 1)),
            nullptr);
  EXPECT_NE(cache.GetEntry(ServiceTransferCache::EntryKey(2, kEntryType, 2)),
            nullptr);
}

TEST(ServiceTransferCacheTest, PurgeEntryOnTimer) {
  static base::TimeTicks now_value = base::TimeTicks::Now();
  base::subtle::ScopedTimeClockOverrides time_override(
      nullptr, []() { return now_value; }, nullptr);

  bool flush_called = false;
  ServiceTransferCache cache{
      GpuPreferences(),
      base::BindLambdaForTesting([&]() { flush_called = true; })};

  uint32_t entry_id = 0u;
  size_t entry_size = 1024u;
  cache.CreateLocalEntry(
      ServiceTransferCache::EntryKey(kDecoderId, kEntryType, ++entry_id),
      CreateEntry(entry_size));
  EXPECT_EQ(cache.entries_count_for_testing(), 1u);

  now_value = now_value + base::Minutes(1);
  cache.PruneOldEntries();
  EXPECT_EQ(cache.entries_count_for_testing(), 0u);
  EXPECT_TRUE(flush_called);
}

#if BUILDFLAG(IS_COBALT)
// PurgeEntryOnTimer above calls PruneOldEntries() directly, so it never runs
// through MaybePostPruneOldEntries() and never sees the feature check. The two
// tests below go through the public CreateLocalEntry() path and let the real
// timer fire, which is the only way the gating itself gets covered.

// Control arm of the A/B: with the feature off no timer is ever started, so an
// unlocked entry stays resident no matter how long the cache idles.
TEST(ServiceTransferCacheTest, IdleEntryIsKeptWhenPruneFeatureDisabled) {
  base::test::ScopedFeatureList scoped_features;
  scoped_features.InitAndDisableFeature(
      features::kPruneOldTransferCacheEntries);
  base::test::TaskEnvironment task_environment{
      base::test::TaskEnvironment::TimeSource::MOCK_TIME};

  bool flush_called = false;
  ServiceTransferCache cache{
      GpuPreferences(),
      base::BindLambdaForTesting([&]() { flush_called = true; })};

  cache.CreateLocalEntry(
      ServiceTransferCache::EntryKey(kDecoderId, kEntryType, 1u),
      CreateEntry(1024u));
  ASSERT_EQ(cache.entries_count_for_testing(), 1u);

  // Well past kOldEntryPruneInterval (30s) and kOldEntryCutoffTimeDelta (25s).
  task_environment.FastForwardBy(base::Minutes(1));

  EXPECT_EQ(cache.entries_count_for_testing(), 1u);
  EXPECT_FALSE(flush_called);
}

// Treatment arm: the same idle entry is reclaimed, and the cache asks its owner
// to flush so the GPU-side memory releases.
TEST(ServiceTransferCacheTest, IdleEntryIsReclaimedWhenPruneFeatureEnabled) {
  base::test::ScopedFeatureList scoped_features;
  scoped_features.InitAndEnableFeature(features::kPruneOldTransferCacheEntries);
  base::test::TaskEnvironment task_environment{
      base::test::TaskEnvironment::TimeSource::MOCK_TIME};

  bool flush_called = false;
  ServiceTransferCache cache{
      GpuPreferences(),
      base::BindLambdaForTesting([&]() { flush_called = true; })};

  cache.CreateLocalEntry(
      ServiceTransferCache::EntryKey(kDecoderId, kEntryType, 1u),
      CreateEntry(1024u));
  ASSERT_EQ(cache.entries_count_for_testing(), 1u);

  task_environment.FastForwardBy(base::Minutes(1));

  EXPECT_EQ(cache.entries_count_for_testing(), 0u);
  EXPECT_TRUE(flush_called);
}

class TestImageTransferCacheEntry
    : public cc::TransferCacheEntryBase<cc::ServiceTransferCacheEntry,
                                        cc::TransferCacheEntryType::kImage> {
 public:
  explicit TestImageTransferCacheEntry(size_t size) : size_(size) {}
  size_t CachedSize() const override { return size_; }
  bool Deserialize(GrDirectContext* gr_context,
                   skgpu::graphite::Recorder* graphite_recorder,
                   base::span<const uint8_t> data) override {
    return true;
  }

 private:
  size_t size_;
};

std::unique_ptr<cc::ServiceTransferCacheEntry> CreateImageEntry(size_t size) {
  return std::make_unique<TestImageTransferCacheEntry>(size);
}

TEST(ServiceTransferCacheTest, DecodedImagesAndPeakMetrics) {
  base::test::TaskEnvironment task_environment(
      base::test::TaskEnvironment::TimeSource::MOCK_TIME);
  base::HistogramTester histogram_tester;

  constexpr size_t kMiB = 1024 * 1024;
  constexpr size_t kImage1Size = 4 * kMiB;
  constexpr size_t kImage2Size = 8 * kMiB;
  ServiceTransferCache cache{GpuPreferences(), base::RepeatingClosure()};
  cache.SetCacheSizeLimitForTesting(16 * kMiB);
  uint32_t entry_id = 0u;

  EXPECT_EQ(0u, ServiceTransferCache::GetPeakImageMemoryUsageBytes());
  EXPECT_EQ(0u, ServiceTransferCache::GetTotalImageMemoryUsageBytes());

  // Add first image entry.
  cache.CreateLocalEntry(
      ServiceTransferCache::EntryKey(kDecoderId,
                                     cc::TransferCacheEntryType::kImage,
                                     ++entry_id),
      CreateImageEntry(kImage1Size));
  EXPECT_EQ(kImage1Size, ServiceTransferCache::GetPeakImageMemoryUsageBytes());
  EXPECT_EQ(kImage1Size, ServiceTransferCache::GetTotalImageMemoryUsageBytes());

  // Add second image entry.
  cache.CreateLocalEntry(
      ServiceTransferCache::EntryKey(kDecoderId,
                                     cc::TransferCacheEntryType::kImage,
                                     ++entry_id),
      CreateImageEntry(kImage2Size));
  EXPECT_EQ(kImage1Size + kImage2Size,
            ServiceTransferCache::GetPeakImageMemoryUsageBytes());
  EXPECT_EQ(kImage1Size + kImage2Size,
            ServiceTransferCache::GetTotalImageMemoryUsageBytes());

  // Delete first image entry.
  cache.DeleteEntry(ServiceTransferCache::EntryKey(
      kDecoderId, cc::TransferCacheEntryType::kImage, 1));
  // Peak should retain total of both images (12 MB), while current is 8 MB.
  EXPECT_EQ(kImage1Size + kImage2Size,
            ServiceTransferCache::GetPeakImageMemoryUsageBytes());
  EXPECT_EQ(kImage2Size, ServiceTransferCache::GetTotalImageMemoryUsageBytes());

  // Fast forward by default interval (1 minute).
  task_environment.FastForwardBy(
      features::kCobaltDecodedImagesMetricsInterval.Get());

  histogram_tester.ExpectUniqueSample("Memory.GPU.DecodedImages", 8, 1);
  histogram_tester.ExpectUniqueSample("Memory.GPU.DecodedImages.Peak", 12, 1);

  // Fast forward another minute with no changes.
  task_environment.FastForwardBy(
      features::kCobaltDecodedImagesMetricsInterval.Get());

  histogram_tester.ExpectUniqueSample("Memory.GPU.DecodedImages", 8, 2);
  histogram_tester.ExpectBucketCount("Memory.GPU.DecodedImages.Peak", 12, 1);
  histogram_tester.ExpectBucketCount("Memory.GPU.DecodedImages.Peak", 8, 1);
  histogram_tester.ExpectTotalCount("Memory.GPU.DecodedImages.Peak", 2);
}

TEST(ServiceTransferCacheTest, DecodedImagesMetricsFeatureDisabled) {
  base::test::TaskEnvironment task_environment(
      base::test::TaskEnvironment::TimeSource::MOCK_TIME);
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndDisableFeature(
      features::kCobaltDecodedImagesMetrics);

  constexpr size_t kMiB = 1024 * 1024;
  base::HistogramTester histogram_tester;
  ServiceTransferCache cache{GpuPreferences(), base::RepeatingClosure()};
  cache.SetCacheSizeLimitForTesting(16 * kMiB);

  cache.CreateLocalEntry(
      ServiceTransferCache::EntryKey(kDecoderId,
                                     cc::TransferCacheEntryType::kImage, 1),
      CreateImageEntry(4 * kMiB));

  task_environment.FastForwardBy(base::Minutes(5));

  histogram_tester.ExpectTotalCount("Memory.GPU.DecodedImages", 0);
  histogram_tester.ExpectTotalCount("Memory.GPU.DecodedImages.Peak", 0);
}

TEST(ServiceTransferCacheTest, DecodedImagesMetricsCustomInterval) {
  base::test::TaskEnvironment task_environment(
      base::test::TaskEnvironment::TimeSource::MOCK_TIME);
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndEnableFeatureWithParameters(
      features::kCobaltDecodedImagesMetrics, {{"interval", "30s"}});

  constexpr size_t kMiB = 1024 * 1024;
  base::HistogramTester histogram_tester;
  ServiceTransferCache cache{GpuPreferences(), base::RepeatingClosure()};
  cache.SetCacheSizeLimitForTesting(16 * kMiB);

  cache.CreateLocalEntry(
      ServiceTransferCache::EntryKey(kDecoderId,
                                     cc::TransferCacheEntryType::kImage, 1),
      CreateImageEntry(4 * kMiB));

  task_environment.FastForwardBy(base::Seconds(30));

  histogram_tester.ExpectUniqueSample("Memory.GPU.DecodedImages", 4, 1);
  histogram_tester.ExpectUniqueSample("Memory.GPU.DecodedImages.Peak", 4, 1);
}

std::unique_ptr<cc::ServiceImageTransferCacheEntry> CreateRealImageEntry(
    SkColor color) {
  SkBitmap bitmap;
  bitmap.allocN32Pixels(4, 4);
  bitmap.eraseColor(color);
  SkPixmap pixmap;
  EXPECT_TRUE(bitmap.peekPixels(&pixmap));
  cc::ClientImageTransferCacheEntry::Image client_image(&pixmap);
  cc::ClientImageTransferCacheEntry client_entry(client_image,
                                                 /*needs_mips=*/false);
  std::vector<uint8_t> data(client_entry.SerializedSize());
  EXPECT_TRUE(client_entry.Serialize(data));

  auto service_entry = std::make_unique<cc::ServiceImageTransferCacheEntry>();
  EXPECT_TRUE(service_entry->Deserialize(/*gr_context=*/nullptr,
                                         /*graphite_recorder=*/nullptr, data));
  return service_entry;
}

// Verifies that with CobaltDirectTiling at its default OFF state, inserting
// image entries into ServiceTransferCache performs zero in-process registry
// writes.
TEST(ServiceTransferCacheTest, InProcessImageRegistryDisabledByDefault) {
  base::test::ScopedCommandLine scoped_command_line;
  scoped_command_line.GetProcessCommandLine()->AppendSwitch("single-process");
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndDisableFeature(
      base::features::kCobaltDirectTiling);

  auto& registry = cc::CobaltInProcessImageRegistry::GetInstance();
  const size_t initial_size = registry.size_for_testing();
  constexpr uint32_t kEntryId = 6001u;

  ServiceTransferCache cache{GpuPreferences(), base::RepeatingClosure()};
  cache.CreateLocalEntry(
      ServiceTransferCache::EntryKey(kDecoderId,
                                     cc::TransferCacheEntryType::kImage,
                                     kEntryId),
      CreateRealImageEntry(SK_ColorRED));

  EXPECT_FALSE(registry.Contains(kEntryId));
  EXPECT_EQ(initial_size, registry.size_for_testing());
}

// Verifies that enabling CobaltDirectTiling without --single-process never
// registers images into the process-local registry.
TEST(ServiceTransferCacheTest,
     InProcessImageRegistrySkippedWithoutSingleProcess) {
  base::test::ScopedCommandLine scoped_command_line;
  scoped_command_line.GetProcessCommandLine()->InitFromArgv(
      {"gpu_unittests"});
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndEnableFeature(
      base::features::kCobaltDirectTiling);

  auto& registry = cc::CobaltInProcessImageRegistry::GetInstance();
  const size_t initial_size = registry.size_for_testing();
  constexpr uint32_t kEntryId = 6002u;

  ServiceTransferCache cache{GpuPreferences(), base::RepeatingClosure()};
  cache.CreateLocalEntry(
      ServiceTransferCache::EntryKey(kDecoderId,
                                     cc::TransferCacheEntryType::kImage,
                                     kEntryId),
      CreateRealImageEntry(SK_ColorGREEN));

  EXPECT_FALSE(registry.Contains(kEntryId));
  EXPECT_EQ(initial_size, registry.size_for_testing());
}

// Verifies that when CobaltDirectTiling and --single-process are both active,
// ServiceTransferCache registers uploaded images for direct PictureDrawQuad
// replay and automatically unregisters them via RAII on delete, eviction, and
// cache teardown.
TEST(ServiceTransferCacheTest,
     InProcessImageRegistryRegistersAndUnregistersViaRaii) {
  base::test::SingleThreadTaskEnvironment task_environment;
  base::test::ScopedCommandLine scoped_command_line;
  scoped_command_line.GetProcessCommandLine()->AppendSwitch("single-process");
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndEnableFeature(
      base::features::kCobaltDirectTiling);

  auto& registry = cc::CobaltInProcessImageRegistry::GetInstance();
  const size_t initial_size = registry.size_for_testing();
  constexpr uint32_t kEntryId1 = 6003u;
  constexpr uint32_t kEntryId2 = 6004u;
  constexpr uint32_t kEntryId3 = 6005u;

  {
    ServiceTransferCache cache{GpuPreferences(), base::RepeatingClosure()};
    cache.CreateLocalEntry(
        ServiceTransferCache::EntryKey(kDecoderId,
                                       cc::TransferCacheEntryType::kImage,
                                       kEntryId1),
        CreateRealImageEntry(SK_ColorRED));
    cache.CreateLocalEntry(
        ServiceTransferCache::EntryKey(kDecoderId,
                                       cc::TransferCacheEntryType::kImage,
                                       kEntryId2),
        CreateRealImageEntry(SK_ColorBLUE));
    cache.CreateLocalEntry(
        ServiceTransferCache::EntryKey(kDecoderId,
                                       cc::TransferCacheEntryType::kImage,
                                       kEntryId3),
        CreateRealImageEntry(SK_ColorYELLOW));

    EXPECT_TRUE(registry.Contains(kEntryId1));
    EXPECT_TRUE(registry.Contains(kEntryId2));
    EXPECT_TRUE(registry.Contains(kEntryId3));

    // Explicit delete unregisters kEntryId1.
    EXPECT_TRUE(cache.DeleteEntry(ServiceTransferCache::EntryKey(
        kDecoderId, cc::TransferCacheEntryType::kImage, kEntryId1)));
    EXPECT_FALSE(registry.Contains(kEntryId1));
    EXPECT_TRUE(registry.Contains(kEntryId2));

    // Cache limit eviction unregisters kEntryId2 (LRU) while keeping kEntryId3.
    cache.SetMaxCacheEntriesForTesting(1u);
    EXPECT_FALSE(registry.Contains(kEntryId2));
    EXPECT_TRUE(registry.Contains(kEntryId3));
  }

  // ServiceTransferCache destruction unregisters remaining kEntryId3 via RAII.
  EXPECT_FALSE(registry.Contains(kEntryId3));
  EXPECT_EQ(initial_size, registry.size_for_testing());
}
#endif  // BUILDFLAG(IS_COBALT)

}  // namespace gpu
