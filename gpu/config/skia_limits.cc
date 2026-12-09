// Copyright 2020 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "gpu/config/skia_limits.h"

#include <inttypes.h>

#include "base/byte_size.h"
#include "base/system/sys_info.h"
#include "build/build_config.h"

#if BUILDFLAG(IS_COBALT)
#include <algorithm>

#include "base/feature_list.h"
#include "gpu/config/gpu_finch_features.h"
#endif  // BUILDFLAG(IS_COBALT)

namespace gpu {

namespace {

<<<<<<< ours
BASE_FEATURE(kGrCacheLimitsFeature, base::FEATURE_ENABLED_BY_DEFAULT);
=======
#if BUILDFLAG(IS_COBALT)
// Returns the Ganesh resource cache budget that Cobalt uses in low-end device
// mode: 2 MB, or the features::kCobaltGaneshResourceCacheLimitMb value while
// features::kCobaltGaneshResourceCacheLimit is enabled.
size_t GetCobaltLowEndGaneshResourceCacheBytes() {
  constexpr size_t kOneMb = 1024 * 1024;
  constexpr size_t kLowEndCobaltMaxResourceCacheBytes = 2 * kOneMb;
  if (base::FeatureList::IsEnabled(
          ::features::kCobaltGaneshResourceCacheLimit)) {
    const int limit_mb = ::features::kCobaltGaneshResourceCacheLimitMb.Get();
    if (limit_mb > 0) {
      // Values above 256 MB, the upstream high-end default, are capped. This
      // also keeps the byte count within a 32-bit size_t.
      constexpr int kMaxLimitMb = 256;
      return static_cast<size_t>(std::min(limit_mb, kMaxLimitMb)) * kOneMb;
    }
  }
  return kLowEndCobaltMaxResourceCacheBytes;
}
#endif  // BUILDFLAG(IS_COBALT)

BASE_FEATURE(kGrCacheLimitsFeature,
             "GrCacheLimitsFeature",
             base::FEATURE_ENABLED_BY_DEFAULT);

MIRACLE_PARAMETER_FOR_INT(GetMaxGaneshResourceCacheBytes,
                          kGrCacheLimitsFeature,
                          "MaxGaneshResourceCacheBytes",
                          96 * 1024 * 1024)

MIRACLE_PARAMETER_FOR_INT(GetMaxDefaultGlyphCacheTextureBytes,
                          kGrCacheLimitsFeature,
                          "MaxDefaultGlyphCacheTextureBytes",
                          2048 * 1024 * 4)

#if !BUILDFLAG(IS_NACL)
// The limit of the bytes allocated toward GPU resources in the GrContext's
// GPU cache.
[[maybe_unused]] MIRACLE_PARAMETER_FOR_INT(
    GetMaxLowEndGaneshResourceCacheBytes,
    kGrCacheLimitsFeature,
    "MaxLowEndGaneshResourceCacheBytes",
    48 * 1024 * 1024)

MIRACLE_PARAMETER_FOR_INT(GetMaxHighEndGaneshResourceCacheBytes,
                          kGrCacheLimitsFeature,
                          "MaxHighEndGaneshResourceCacheBytes",
                          256 * 1024 * 1024)

// Limits for glyph cache textures.
MIRACLE_PARAMETER_FOR_INT(GetMaxLowEndGlyphCacheTextureBytes,
                          kGrCacheLimitsFeature,
                          "MaxLowEndGlyphCacheTextureBytes",
                          1024 * 512 * 4)

// High-end / low-end memory cutoffs.
MIRACLE_PARAMETER_FOR_INT(GetHighEndMemoryThresholdMB,
                          kGrCacheLimitsFeature,
                          "HighEndMemoryThresholdMB",
                          4096)
#endif
>>>>>>> theirs

// Limits for the Graphite client image provider which is responsible for
// uploading non-GPU backed images (e.g. raster, lazy/generated) to Graphite.
// The limits are smallish since only a small number of images take this path
// instead of being uploaded via the transfer cache.
BASE_FEATURE_PARAM(size_t, kMaxGpuMainGraphiteImageProviderBytes,
                    &kGrCacheLimitsFeature,
                    "MaxGpuMainGraphiteImageProviderBytes",
                    16 * 1024 * 1024);

// The limits for the Viz compositor's image provider are even smaller since
// the only time we encounter such images is via reference image filters on
// composited layers which is a pretty uncommon case.
BASE_FEATURE_PARAM(size_t, kMaxVizCompositorGraphiteImageProviderBytes,
                    &kGrCacheLimitsFeature,
                    "MaxVizCompositorGraphiteImageProviderBytes",
                    4 * 1024 * 1024);

}  // namespace

void DetermineGraphiteImageProviderCacheLimits(
    size_t* max_gpu_main_image_provider_cache_bytes,
    size_t* max_viz_compositor_image_provider_cache_bytes) {
  *max_gpu_main_image_provider_cache_bytes =
      kMaxGpuMainGraphiteImageProviderBytes.Get();
  *max_viz_compositor_image_provider_cache_bytes =
      kMaxVizCompositorGraphiteImageProviderBytes.Get();
}

void DetermineGrCacheLimitsFromAvailableMemory(
    size_t* max_resource_cache_bytes,
    size_t* max_glyph_cache_texture_bytes) {
  constexpr size_t kMaxGaneshResourceCacheBytes = 96 * 1024 * 1024;
  constexpr size_t kMaxDefaultGlyphCacheTextureBytes = 2048 * 1024 * 4;
  // Default limits.
  *max_resource_cache_bytes = kMaxGaneshResourceCacheBytes;
  *max_glyph_cache_texture_bytes = kMaxDefaultGlyphCacheTextureBytes;

  // The limit of the bytes allocated toward GPU resources in the GrContext's
  // GPU cache. Low-end Cobalt devices use a smaller 2 MB override.
#if BUILDFLAG(IS_COBALT)
<<<<<<< ours
  constexpr size_t kMaxLowEndGaneshResourceCacheBytes = 2 * 1024 * 1024;
=======
    *max_resource_cache_bytes = GetCobaltLowEndGaneshResourceCacheBytes();
>>>>>>> theirs
#else
  constexpr size_t kMaxLowEndGaneshResourceCacheBytes = 48 * 1024 * 1024;
#endif
  constexpr size_t kMaxHighEndGaneshResourceCacheBytes = 256 * 1024 * 1024;
  // Limits for glyph cache textures.
  constexpr size_t kMaxLowEndGlyphCacheTextureBytes = 1024 * 512 * 4;
  // High-end / low-end memory cutoffs.
  constexpr int64_t kHighEndMemoryThresholdInMB = 4096;
  if (base::SysInfo::IsLowEndDevice()) {
    *max_resource_cache_bytes = kMaxLowEndGaneshResourceCacheBytes;
    *max_glyph_cache_texture_bytes = kMaxLowEndGlyphCacheTextureBytes;
  } else if (base::SysInfo::AmountOfTotalPhysicalMemory().InMiB() >=
             kHighEndMemoryThresholdInMB) {
    *max_resource_cache_bytes = kMaxHighEndGaneshResourceCacheBytes;
  }
}

void DefaultGrCacheLimitsForTests(size_t* max_resource_cache_bytes,
                                  size_t* max_glyph_cache_texture_bytes) {
  constexpr size_t kDefaultGlyphCacheTextureBytes = 2048 * 1024 * 4;
  constexpr size_t kDefaultGaneshResourceCacheBytes = 96 * 1024 * 1024;
  *max_resource_cache_bytes = kDefaultGaneshResourceCacheBytes;
  *max_glyph_cache_texture_bytes = kDefaultGlyphCacheTextureBytes;
}

}  // namespace gpu
