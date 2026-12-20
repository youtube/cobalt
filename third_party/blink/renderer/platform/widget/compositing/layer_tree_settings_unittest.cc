// Copyright 2020 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "third_party/blink/renderer/platform/widget/compositing/layer_tree_settings.h"

#include "build/build_config.h"
#include "testing/gtest/include/gtest/gtest.h"

#if BUILDFLAG(IS_COBALT)
#include <algorithm>
#include <limits>

#include "base/base_switches.h"
#include "base/features.h"
#include "base/system/sys_info.h"
#include "base/test/scoped_amount_of_physical_memory_override.h"
#include "base/test/scoped_command_line.h"
#include "base/test/scoped_feature_list.h"
#include "cc/base/features.h"
#include "third_party/blink/public/common/switches.h"
#endif

namespace blink {

// Verify desktop memory limit calculations.
//
// These tests are disabled on Starboard because GetGpuMemoryPolicy() may
// override |bytes_limit_when_visible| with a Cobalt-specific budget (see
// base::features::kCobaltForceGpuMemAvailable and the 32-bit default cap), so
// the expected values below are not stable across Starboard configurations.
// Cobalt-specific coverage lives in CobaltForceGpuMemAvailableFeature.
#if !BUILDFLAG(IS_ANDROID) && !BUILDFLAG(IS_STARBOARD)
TEST(LayerTreeSettings, IgnoreGivenMemoryPolicy) {
  auto policy =
      GetGpuMemoryPolicy(cc::ManagedMemoryPolicy(256), gfx::Size(), 1.f);
  EXPECT_EQ(512u * 1024u * 1024u, policy.bytes_limit_when_visible);
#if BUILDFLAG(IS_COBALT)
  EXPECT_EQ(gpu::MemoryAllocation::CUTOFF_ALLOW_REQUIRED_ONLY,
#else
  EXPECT_EQ(gpu::MemoryAllocation::CUTOFF_ALLOW_NICE_TO_HAVE,
#endif
            policy.priority_cutoff_when_visible);
}

TEST(LayerTreeSettings, LargeScreensUseMoreMemory) {
  auto policy = GetGpuMemoryPolicy(cc::ManagedMemoryPolicy(256),
                                   gfx::Size(4096, 2160), 1.f);
  EXPECT_EQ(977272832u, policy.bytes_limit_when_visible);
#if BUILDFLAG(IS_COBALT)
  EXPECT_EQ(gpu::MemoryAllocation::CUTOFF_ALLOW_REQUIRED_ONLY,
#else
  EXPECT_EQ(gpu::MemoryAllocation::CUTOFF_ALLOW_NICE_TO_HAVE,
#endif
            policy.priority_cutoff_when_visible);

  policy = GetGpuMemoryPolicy(cc::ManagedMemoryPolicy(256),
                              gfx::Size(2056, 1329), 2.f);
  EXPECT_EQ(1152u * 1024u * 1024u, policy.bytes_limit_when_visible);
#if BUILDFLAG(IS_COBALT)
  EXPECT_EQ(gpu::MemoryAllocation::CUTOFF_ALLOW_REQUIRED_ONLY,
#else
  EXPECT_EQ(gpu::MemoryAllocation::CUTOFF_ALLOW_NICE_TO_HAVE,
#endif
            policy.priority_cutoff_when_visible);
}
#endif

#if BUILDFLAG(IS_COBALT)
TEST(LayerTreeSettings, CobaltForceGpuMemAvailableFeature) {
  base::test::ScopedFeatureList feature_list;
  feature_list.InitAndEnableFeatureWithParameters(
      base::features::kCobaltForceGpuMemAvailable,
      {{"force_gpu_mem_available_mb", "128"}});
  auto policy =
      GetGpuMemoryPolicy(cc::ManagedMemoryPolicy(256), gfx::Size(), 1.f);
  EXPECT_EQ(128u * 1024u * 1024u, policy.bytes_limit_when_visible);
}

TEST(LayerTreeSettings, CobaltDefaultGpuMemoryLimitStepsWithResolution) {
  constexpr int kPhysicalMemoryMB = 2048;
  // Unknown screens and screens up to 1080p get 96 MB.
  EXPECT_EQ(96u, GetCobaltDefaultGpuMemoryLimitMB(gfx::Size(), 1.f,
                                                  kPhysicalMemoryMB));
  EXPECT_EQ(96u, GetCobaltDefaultGpuMemoryLimitMB(gfx::Size(1280, 720), 1.f,
                                                  kPhysicalMemoryMB));
  EXPECT_EQ(96u, GetCobaltDefaultGpuMemoryLimitMB(gfx::Size(1920, 1080), 1.f,
                                                  kPhysicalMemoryMB));
  // Above 1080p and up to 1440p get 128 MB.
  EXPECT_EQ(128u, GetCobaltDefaultGpuMemoryLimitMB(gfx::Size(1921, 1080), 1.f,
                                                   kPhysicalMemoryMB));
  EXPECT_EQ(128u, GetCobaltDefaultGpuMemoryLimitMB(gfx::Size(2560, 1440), 1.f,
                                                   kPhysicalMemoryMB));
  // Above 1440p get 256 MB.
  EXPECT_EQ(256u, GetCobaltDefaultGpuMemoryLimitMB(gfx::Size(2561, 1440), 1.f,
                                                   kPhysicalMemoryMB));
  EXPECT_EQ(256u, GetCobaltDefaultGpuMemoryLimitMB(gfx::Size(3840, 2160), 1.f,
                                                   kPhysicalMemoryMB));
  EXPECT_EQ(256u, GetCobaltDefaultGpuMemoryLimitMB(gfx::Size(7680, 4320), 1.f,
                                                   kPhysicalMemoryMB));
  // The device scale factor is applied to get physical pixels.
  EXPECT_EQ(256u, GetCobaltDefaultGpuMemoryLimitMB(gfx::Size(1920, 1080), 2.f,
                                                   kPhysicalMemoryMB));
}

TEST(LayerTreeSettings, CobaltDefaultGpuMemoryLimitCappedByDeviceMemory) {
  // 1/8 of the physical memory is the cap.
  EXPECT_EQ(128u,
            GetCobaltDefaultGpuMemoryLimitMB(gfx::Size(3840, 2160), 1.f,
                                             /*physical_memory_mb=*/1024));
  EXPECT_EQ(128u,
            GetCobaltDefaultGpuMemoryLimitMB(gfx::Size(2560, 1440), 1.f,
                                             /*physical_memory_mb=*/1024));
  EXPECT_EQ(192u,
            GetCobaltDefaultGpuMemoryLimitMB(gfx::Size(3840, 2160), 1.f,
                                             /*physical_memory_mb=*/1536));
  // The 1080p baseline is kept even on devices with very little memory.
  EXPECT_EQ(96u, GetCobaltDefaultGpuMemoryLimitMB(gfx::Size(3840, 2160), 1.f,
                                                  /*physical_memory_mb=*/256));
  // Unknown device memory does not cap the budget.
  EXPECT_EQ(256u, GetCobaltDefaultGpuMemoryLimitMB(gfx::Size(3840, 2160), 1.f,
                                                   /*physical_memory_mb=*/0));
}

TEST(LayerTreeSettings, CobaltDefaultGpuMemoryLimitInvalidInputs) {
  constexpr int kPhysicalMemoryMB = 2048;
  // Invalid device scale factors fall back to the 1080p budget.
  EXPECT_EQ(96u,
            GetCobaltDefaultGpuMemoryLimitMB(
                gfx::Size(3840, 2160), std::numeric_limits<float>::quiet_NaN(),
                kPhysicalMemoryMB));
  EXPECT_EQ(96u,
            GetCobaltDefaultGpuMemoryLimitMB(
                gfx::Size(3840, 2160), std::numeric_limits<float>::infinity(),
                kPhysicalMemoryMB));
  EXPECT_EQ(96u, GetCobaltDefaultGpuMemoryLimitMB(gfx::Size(3840, 2160), 0.f,
                                                  kPhysicalMemoryMB));
  EXPECT_EQ(96u, GetCobaltDefaultGpuMemoryLimitMB(gfx::Size(3840, 2160), -1.f,
                                                  kPhysicalMemoryMB));
  // So does an empty screen in either dimension.
  EXPECT_EQ(96u, GetCobaltDefaultGpuMemoryLimitMB(gfx::Size(3840, 0), 1.f,
                                                  kPhysicalMemoryMB));
}

// NVIDIA SHIELD devices with a 4K UI, using the RAM they report (b/586564688).
TEST(LayerTreeSettings, CobaltDefaultGpuMemoryLimitShield4k) {
  // darcy_nova: 4 GB.
  EXPECT_EQ(256u,
            GetCobaltDefaultGpuMemoryLimitMB(gfx::Size(3840, 2160), 1.f,
                                             /*physical_memory_mb=*/3808));
  // foster: 3 GB.
  EXPECT_EQ(256u,
            GetCobaltDefaultGpuMemoryLimitMB(gfx::Size(3840, 2160), 1.f,
                                             /*physical_memory_mb=*/2910));
}

// A 4K UI on a 2 GB device (1,984,872 KB reported) gets 1/8 of its RAM.
TEST(LayerTreeSettings, CobaltDefaultGpuMemoryLimit2Gb4k) {
  EXPECT_EQ(242u,
            GetCobaltDefaultGpuMemoryLimitMB(gfx::Size(3840, 2160), 1.f,
                                             /*physical_memory_mb=*/1938));
}

#if BUILDFLAG(IS_ANDROIDTV) || defined(ARCH_CPU_32_BITS)
// Verifies that Android TV and other 32-bit platforms use the resolution-based
// default when Cobalt runs with --enable-low-end-device-mode. That switch caps
// base::SysInfo::AmountOfPhysicalMemoryMB() at 512 MB and, on Android, selects
// Chromium's 96 MB low-end budget.
TEST(LayerTreeSettings, CobaltDefaultGpuMemoryPolicy) {
  base::test::ScopedCommandLine scoped_command_line;
  scoped_command_line.GetProcessCommandLine()->AppendSwitch(
      ::switches::kEnableLowEndDeviceMode);
  {
    // darcy_nova: 4 GB, 4K UI.
    base::test::ScopedAmountOfPhysicalMemoryOverride memory_override(3808);
    auto policy = GetGpuMemoryPolicy(cc::ManagedMemoryPolicy(256),
                                     gfx::Size(3840, 2160), 1.f);
    EXPECT_EQ(256u * 1024u * 1024u, policy.bytes_limit_when_visible);
  }
  {
    // 2 GB, 4K UI: capped at 1/8 of RAM, well above Chromium's 96 MB.
    base::test::ScopedAmountOfPhysicalMemoryOverride memory_override(1938);
    auto policy = GetGpuMemoryPolicy(cc::ManagedMemoryPolicy(256),
                                     gfx::Size(3840, 2160), 1.f);
    EXPECT_EQ(242u * 1024u * 1024u, policy.bytes_limit_when_visible);
  }
  base::test::ScopedAmountOfPhysicalMemoryOverride memory_override(2910);
  // foster: 3 GB, 4K UI.
  auto policy = GetGpuMemoryPolicy(cc::ManagedMemoryPolicy(256),
                                   gfx::Size(3840, 2160), 1.f);
  EXPECT_EQ(256u * 1024u * 1024u, policy.bytes_limit_when_visible);
  // 1440p gets 128 MB.
  policy = GetGpuMemoryPolicy(cc::ManagedMemoryPolicy(256),
                              gfx::Size(2560, 1440), 1.f);
  EXPECT_EQ(128u * 1024u * 1024u, policy.bytes_limit_when_visible);
  // 1080p and unknown screens get 96 MB.
  policy = GetGpuMemoryPolicy(cc::ManagedMemoryPolicy(256),
                              gfx::Size(1920, 1080), 1.f);
  EXPECT_EQ(96u * 1024u * 1024u, policy.bytes_limit_when_visible);
  policy = GetGpuMemoryPolicy(cc::ManagedMemoryPolicy(256), gfx::Size(), 1.f);
  EXPECT_EQ(96u * 1024u * 1024u, policy.bytes_limit_when_visible);

  // The Finch feature overrides the resolution-based default.
  base::test::ScopedFeatureList feature_list;
  feature_list.InitAndEnableFeatureWithParameters(
      base::features::kCobaltForceGpuMemAvailable,
      {{"force_gpu_mem_available_mb", "128"}});
  policy = GetGpuMemoryPolicy(cc::ManagedMemoryPolicy(256),
                              gfx::Size(3840, 2160), 1.f);
  EXPECT_EQ(128u * 1024u * 1024u, policy.bytes_limit_when_visible);
}
#endif  // BUILDFLAG(IS_ANDROIDTV) || defined(ARCH_CPU_32_BITS)

TEST(LayerTreeSettings, CobaltAnimationTileLookaheadSettings) {
  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitWithFeaturesAndParameters(
        {{::features::kSmallerInterestArea, {}},
         {base::features::kCobaltSkewportTargetTime, {}},
         {base::features::kCobaltAnimationTileLookahead,
          {{"max_viewport_fraction", "0.4"}}}},
        {});
    cc::LayerTreeSettings settings_1080p = GenerateLayerTreeSettings(
        /*is_threaded=*/true, /*is_for_embedded_frame=*/false,
        /*is_for_scalable_page=*/false, gfx::Size(1920, 1080), 1.f);
    EXPECT_FLOAT_EQ(0.3f, settings_1080p.skewport_target_time_in_seconds);
    EXPECT_FLOAT_EQ(
        0.3f, settings_1080p.gpu_rasterization_skewport_target_time_in_seconds);
    EXPECT_EQ(432,
              settings_1080p.skewport_extrapolation_limit_in_screen_pixels);
    EXPECT_EQ(500, settings_1080p.tiling_interest_area_padding);

    cc::LayerTreeSettings settings_4k = GenerateLayerTreeSettings(
        /*is_threaded=*/true, /*is_for_embedded_frame=*/false,
        /*is_for_scalable_page=*/false, gfx::Size(3840, 2160), 1.f);
    EXPECT_EQ(864, settings_4k.skewport_extrapolation_limit_in_screen_pixels);
    EXPECT_EQ(994, settings_4k.tiling_interest_area_padding);
  }
  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitWithFeaturesAndParameters(
        {{base::features::kCobaltSkewportTargetTime,
          {{"skewport_target_time_in_seconds", "0.6"},
           {"gpu_rasterization_skewport_target_time_in_seconds", "0.5"}}},
         {base::features::kCobaltAnimationTileLookahead, {}}},
        {});
    cc::LayerTreeSettings settings = GenerateLayerTreeSettings(
        /*is_threaded=*/true, /*is_for_embedded_frame=*/false,
        /*is_for_scalable_page=*/false, gfx::Size(1920, 1080), 1.f);
    EXPECT_FLOAT_EQ(0.6f, settings.skewport_target_time_in_seconds);
    EXPECT_FLOAT_EQ(0.5f,
                    settings.gpu_rasterization_skewport_target_time_in_seconds);
  }
  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitWithFeatures(
        {base::features::kCobaltSkewportTargetTime},
        {base::features::kCobaltAnimationTileLookahead});
    cc::LayerTreeSettings settings_disabled = GenerateLayerTreeSettings(
        /*is_threaded=*/true, /*is_for_embedded_frame=*/false,
        /*is_for_scalable_page=*/false, gfx::Size(1920, 1080), 1.f);
    EXPECT_FLOAT_EQ(0.0f, settings_disabled.skewport_target_time_in_seconds);
    EXPECT_FLOAT_EQ(
        0.0f,
        settings_disabled.gpu_rasterization_skewport_target_time_in_seconds);
  }
}

TEST(LayerTreeSettings, CobaltMaxMemoryForPrepaintGatesCutoff) {
  auto generate_settings = [] {
    return GenerateLayerTreeSettings(
        /*is_threaded=*/true, /*is_for_embedded_frame=*/false,
        /*is_for_scalable_page=*/false, gfx::Size(1920, 1080), 1.f);
  };
  {
    // Default (enabled, 0%): no prepaint budget and required-only cutoff.
    auto policy =
        GetGpuMemoryPolicy(cc::ManagedMemoryPolicy(256), gfx::Size(), 1.f);
    EXPECT_EQ(gpu::MemoryAllocation::CUTOFF_ALLOW_REQUIRED_ONLY,
              policy.priority_cutoff_when_visible);
    EXPECT_EQ(0u, generate_settings().max_memory_for_prepaint_percentage);
  }
  {
    // A non-zero budget also switches the cutoff to allow prepaint tiles.
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndEnableFeatureWithParameters(
        base::features::kCobaltMaxMemoryForPrepaint,
        {{"CobaltMaxMemoryForPrepaint_percentage", "50"}});
    auto policy =
        GetGpuMemoryPolicy(cc::ManagedMemoryPolicy(256), gfx::Size(), 1.f);
    EXPECT_EQ(gpu::MemoryAllocation::CUTOFF_ALLOW_NICE_TO_HAVE,
              policy.priority_cutoff_when_visible);
    EXPECT_EQ(50u, generate_settings().max_memory_for_prepaint_percentage);
  }
  {
    // Negative budgets are clamped to 0 and keep the required-only cutoff.
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndEnableFeatureWithParameters(
        base::features::kCobaltMaxMemoryForPrepaint,
        {{"CobaltMaxMemoryForPrepaint_percentage", "-5"}});
    auto policy =
        GetGpuMemoryPolicy(cc::ManagedMemoryPolicy(256), gfx::Size(), 1.f);
    EXPECT_EQ(gpu::MemoryAllocation::CUTOFF_ALLOW_REQUIRED_ONLY,
              policy.priority_cutoff_when_visible);
    EXPECT_EQ(0u, generate_settings().max_memory_for_prepaint_percentage);
  }
  {
    // Budgets above 100% are clamped to 100.
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndEnableFeatureWithParameters(
        base::features::kCobaltMaxMemoryForPrepaint,
        {{"CobaltMaxMemoryForPrepaint_percentage", "150"}});
    EXPECT_EQ(100u, generate_settings().max_memory_for_prepaint_percentage);
  }
  {
    // Disabled: upstream budget and upstream cutoff.
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndDisableFeature(
        base::features::kCobaltMaxMemoryForPrepaint);
    auto policy =
        GetGpuMemoryPolicy(cc::ManagedMemoryPolicy(256), gfx::Size(), 1.f);
    EXPECT_EQ(gpu::MemoryAllocation::CUTOFF_ALLOW_NICE_TO_HAVE,
              policy.priority_cutoff_when_visible);
    EXPECT_GT(generate_settings().max_memory_for_prepaint_percentage, 0u);
  }
}

// Verifies the user experience across all Cobalt direct-tiling Finch flag
// combinations on both single-process TV devices and multi-process launches:
// 1. Default OFF leaves compositor settings untouched (including lookahead and
//    platform low-res tiling / checker thresholds).
// 2. Enabling kCobaltDirectTiling without --single-process is a strict no-op
//    so in-process image/quad registries are never engaged multi-process.
// 3. Enabling kCobaltDirectTiling alone enables direct picture quads, 400 ms
//    holdoff, create_low_res_tiling = false, and full lookahead bypass (both
//    skewport target times, extrapolation limit, and interest-area padding)
//    while keeping async CSS image checkering and parallel decode workers off.
// 4. Enabling kCobaltDirectTilingAsyncImageDecode alone without its parent
//    kCobaltDirectTiling flag is a strict no-op.
// 5. Enabling both flags with --single-process applies the full 128 KB async
//    checkering and clamped parallel worker bundle.
// 6. Enabling kCobaltDirectTiling with kCobaltSkewportTargetTime and
//    kCobaltAnimationTileLookahead OFF (the Android default) still zeroes both
//    skewport target times so Android and RDK behave consistently.
// 7. Finch parameters (holdoff_ms, disable_low_res_tiling,
//    min_image_bytes_to_checker, max_workers) override defaults and clamp
//    out-of-range inputs safely.
TEST(LayerTreeSettings, CobaltDirectTilingFeatureFlags) {
  const size_t kDefaultMinCheckerBytes =
#if BUILDFLAG(IS_ANDROID)
      512 * 1024;
#else
      1 * 1024 * 1024;
#endif
  const bool kDefaultOnlyCheckerWithGpuRaster =
#if BUILDFLAG(IS_ANDROID)
      true;
#else
      false;
#endif
  const bool kDefaultCreateLowResTiling =
#if BUILDFLAG(IS_ANDROID)
      true;
#else
      false;
#endif

  // 1. Both flags OFF with --single-process: exact stock settings including
  // 4K lookahead extrapolation and interest-area padding.
  {
    base::test::ScopedCommandLine scoped_command_line;
    scoped_command_line.GetProcessCommandLine()->AppendSwitch("single-process");
    base::test::ScopedFeatureList feature_list;
    feature_list.InitWithFeatures(
        {::features::kSmallerInterestArea,
         base::features::kCobaltSkewportTargetTime,
         base::features::kCobaltAnimationTileLookahead},
        {base::features::kCobaltDirectTiling,
         base::features::kCobaltDirectTilingAsyncImageDecode});
    cc::LayerTreeSettings settings = GenerateLayerTreeSettings(
        /*is_threaded=*/true, /*is_for_embedded_frame=*/false,
        /*is_for_scalable_page=*/false, gfx::Size(3840, 2160), 1.f);
    EXPECT_FALSE(settings.use_direct_picture_quads_when_static);
    EXPECT_FALSE(settings.single_tile_visible_interest_area);
    EXPECT_FALSE(settings.single_tile_visible_only);
    EXPECT_TRUE(settings.direct_picture_quad_cache_holdoff.is_zero());
    EXPECT_FALSE(settings.checker_images_without_async_hint);
    EXPECT_FALSE(settings.allow_parallel_image_worker_tasks);
    EXPECT_EQ(kDefaultMinCheckerBytes, settings.min_image_bytes_to_checker);
    EXPECT_EQ(kDefaultOnlyCheckerWithGpuRaster,
              settings.only_checker_images_with_gpu_raster);
    EXPECT_EQ(kDefaultCreateLowResTiling, settings.create_low_res_tiling);
    EXPECT_EQ(cc::kMaxConcurrentCobaltImageDecodes,
              settings.max_concurrent_image_decodes);
    EXPECT_FLOAT_EQ(0.3f, settings.skewport_target_time_in_seconds);
    EXPECT_FLOAT_EQ(0.3f,
                    settings.gpu_rasterization_skewport_target_time_in_seconds);
    EXPECT_EQ(864, settings.skewport_extrapolation_limit_in_screen_pixels);
    EXPECT_EQ(994, settings.tiling_interest_area_padding);
  }

  // 2. Multi-process safety: kCobaltDirectTiling ON without --single-process
  // is a strict no-op.
  {
    base::test::ScopedCommandLine scoped_command_line;
    scoped_command_line.GetProcessCommandLine()->RemoveSwitch("single-process");
    base::test::ScopedFeatureList feature_list;
    feature_list.InitWithFeatures(
        {::features::kSmallerInterestArea, base::features::kCobaltDirectTiling,
         base::features::kCobaltDirectTilingAsyncImageDecode,
         base::features::kCobaltSkewportTargetTime,
         base::features::kCobaltAnimationTileLookahead},
        {});
    cc::LayerTreeSettings settings = GenerateLayerTreeSettings(
        /*is_threaded=*/true, /*is_for_embedded_frame=*/false,
        /*is_for_scalable_page=*/false, gfx::Size(3840, 2160), 1.f);
    EXPECT_FALSE(settings.use_direct_picture_quads_when_static);
    EXPECT_FALSE(settings.single_tile_visible_interest_area);
    EXPECT_FALSE(settings.single_tile_visible_only);
    EXPECT_TRUE(settings.direct_picture_quad_cache_holdoff.is_zero());
    EXPECT_FALSE(settings.checker_images_without_async_hint);
    EXPECT_FALSE(settings.allow_parallel_image_worker_tasks);
    EXPECT_EQ(kDefaultMinCheckerBytes, settings.min_image_bytes_to_checker);
    EXPECT_EQ(kDefaultOnlyCheckerWithGpuRaster,
              settings.only_checker_images_with_gpu_raster);
    EXPECT_EQ(kDefaultCreateLowResTiling, settings.create_low_res_tiling);
    EXPECT_EQ(cc::kMaxConcurrentCobaltImageDecodes,
              settings.max_concurrent_image_decodes);
    EXPECT_FLOAT_EQ(0.3f, settings.skewport_target_time_in_seconds);
    EXPECT_FLOAT_EQ(0.3f,
                    settings.gpu_rasterization_skewport_target_time_in_seconds);
    EXPECT_EQ(864, settings.skewport_extrapolation_limit_in_screen_pixels);
    EXPECT_EQ(994, settings.tiling_interest_area_padding);
  }

  // 3. Parent kCobaltDirectTiling ON, child AsyncImageDecode OFF: lookahead
  // block (skewport target times, extrapolation limit, and 4K padding) is
  // bypassed and async-decode settings remain untouched.
  {
    base::test::ScopedCommandLine scoped_command_line;
    scoped_command_line.GetProcessCommandLine()->AppendSwitch("single-process");
    base::test::ScopedFeatureList feature_list;
    feature_list.InitWithFeatures(
        {::features::kSmallerInterestArea, base::features::kCobaltDirectTiling,
         base::features::kCobaltSkewportTargetTime,
         base::features::kCobaltAnimationTileLookahead},
        {base::features::kCobaltDirectTilingAsyncImageDecode});
    cc::LayerTreeSettings settings = GenerateLayerTreeSettings(
        /*is_threaded=*/true, /*is_for_embedded_frame=*/false,
        /*is_for_scalable_page=*/false, gfx::Size(3840, 2160), 1.f);
    EXPECT_TRUE(settings.use_direct_picture_quads_when_static);
    EXPECT_TRUE(settings.single_tile_visible_interest_area);
    EXPECT_TRUE(settings.single_tile_visible_only);
    EXPECT_EQ(base::Milliseconds(400),
              settings.direct_picture_quad_cache_holdoff);
    EXPECT_FALSE(settings.create_low_res_tiling);
    EXPECT_FLOAT_EQ(0.0f, settings.skewport_target_time_in_seconds);
    EXPECT_FLOAT_EQ(0.0f,
                    settings.gpu_rasterization_skewport_target_time_in_seconds);
    EXPECT_EQ(333, settings.skewport_extrapolation_limit_in_screen_pixels);
    EXPECT_EQ(500, settings.tiling_interest_area_padding);
    EXPECT_FALSE(settings.checker_images_without_async_hint);
    EXPECT_FALSE(settings.allow_parallel_image_worker_tasks);
    EXPECT_EQ(kDefaultMinCheckerBytes, settings.min_image_bytes_to_checker);
    EXPECT_EQ(kDefaultOnlyCheckerWithGpuRaster,
              settings.only_checker_images_with_gpu_raster);
    EXPECT_EQ(cc::kMaxConcurrentCobaltImageDecodes,
              settings.max_concurrent_image_decodes);
  }

  // 4. Orphan child AsyncImageDecode ON while parent kCobaltDirectTiling OFF:
  // strict no-op.
  {
    base::test::ScopedCommandLine scoped_command_line;
    scoped_command_line.GetProcessCommandLine()->AppendSwitch("single-process");
    base::test::ScopedFeatureList feature_list;
    feature_list.InitWithFeatures(
        {base::features::kCobaltDirectTilingAsyncImageDecode},
        {base::features::kCobaltDirectTiling});
    cc::LayerTreeSettings settings = GenerateLayerTreeSettings(
        /*is_threaded=*/true, /*is_for_embedded_frame=*/false,
        /*is_for_scalable_page=*/false, gfx::Size(1920, 1080), 1.f);
    EXPECT_FALSE(settings.use_direct_picture_quads_when_static);
    EXPECT_FALSE(settings.checker_images_without_async_hint);
    EXPECT_FALSE(settings.allow_parallel_image_worker_tasks);
    EXPECT_EQ(kDefaultMinCheckerBytes, settings.min_image_bytes_to_checker);
    EXPECT_EQ(kDefaultOnlyCheckerWithGpuRaster,
              settings.only_checker_images_with_gpu_raster);
    EXPECT_EQ(kDefaultCreateLowResTiling, settings.create_low_res_tiling);
    EXPECT_EQ(cc::kMaxConcurrentCobaltImageDecodes,
              settings.max_concurrent_image_decodes);
  }

  // 5. Both flags ON with --single-process: full direct tiling + async decode
  // parameter bundle.
  {
    base::test::ScopedCommandLine scoped_command_line;
    scoped_command_line.GetProcessCommandLine()->AppendSwitch("single-process");
    base::test::ScopedFeatureList feature_list;
    feature_list.InitWithFeatures(
        {::features::kSmallerInterestArea, base::features::kCobaltDirectTiling,
         base::features::kCobaltDirectTilingAsyncImageDecode,
         base::features::kCobaltSkewportTargetTime,
         base::features::kCobaltAnimationTileLookahead},
        {});
    cc::LayerTreeSettings settings = GenerateLayerTreeSettings(
        /*is_threaded=*/true, /*is_for_embedded_frame=*/false,
        /*is_for_scalable_page=*/false, gfx::Size(3840, 2160), 1.f);
    EXPECT_TRUE(settings.use_direct_picture_quads_when_static);
    EXPECT_TRUE(settings.single_tile_visible_interest_area);
    EXPECT_TRUE(settings.single_tile_visible_only);
    EXPECT_EQ(base::Milliseconds(400),
              settings.direct_picture_quad_cache_holdoff);
    EXPECT_FALSE(settings.create_low_res_tiling);
    EXPECT_FLOAT_EQ(0.0f, settings.skewport_target_time_in_seconds);
    EXPECT_FLOAT_EQ(0.0f,
                    settings.gpu_rasterization_skewport_target_time_in_seconds);
    EXPECT_EQ(333, settings.skewport_extrapolation_limit_in_screen_pixels);
    EXPECT_EQ(500, settings.tiling_interest_area_padding);
    EXPECT_EQ(128u * 1024u, settings.min_image_bytes_to_checker);
    EXPECT_TRUE(settings.only_checker_images_with_gpu_raster);
    EXPECT_TRUE(settings.checker_images_without_async_hint);
    EXPECT_TRUE(settings.allow_parallel_image_worker_tasks);
    EXPECT_GE(settings.max_concurrent_image_decodes, 1u);
    EXPECT_LE(settings.max_concurrent_image_decodes,
              cc::kMaxConcurrentCobaltImageDecodes);
    // Intentionally mirrors the auto core-based cap when max_workers == 0:
    // clamp(cores / 2, 1, kMaxConcurrentCobaltImageDecodes).
    const size_t expected_auto_workers = GetCobaltAsyncImageDecodeWorkerCount(
        /*requested_workers=*/0, base::SysInfo::NumberOfProcessors());
    EXPECT_EQ(expected_auto_workers, settings.max_concurrent_image_decodes);
  }

  // 6. Android-default feature state: kCobaltDirectTiling ON with both
  // kCobaltSkewportTargetTime and kCobaltAnimationTileLookahead OFF still
  // zeroes both skewport target times consistently.
  {
    base::test::ScopedCommandLine scoped_command_line;
    scoped_command_line.GetProcessCommandLine()->AppendSwitch("single-process");
    base::test::ScopedFeatureList feature_list;
    feature_list.InitWithFeatures(
        {base::features::kCobaltDirectTiling},
        {base::features::kCobaltSkewportTargetTime,
         base::features::kCobaltAnimationTileLookahead,
         base::features::kCobaltDirectTilingAsyncImageDecode});
    cc::LayerTreeSettings settings = GenerateLayerTreeSettings(
        /*is_threaded=*/true, /*is_for_embedded_frame=*/false,
        /*is_for_scalable_page=*/false, gfx::Size(1920, 1080), 1.f);
    EXPECT_TRUE(settings.use_direct_picture_quads_when_static);
    EXPECT_FALSE(settings.create_low_res_tiling);
    EXPECT_FLOAT_EQ(0.0f, settings.skewport_target_time_in_seconds);
    EXPECT_FLOAT_EQ(0.0f,
                    settings.gpu_rasterization_skewport_target_time_in_seconds);
  }

  // 7. Finch parameter overrides and safe clamping (holdoff_ms,
  // disable_low_res_tiling, min_image_bytes_to_checker, max_workers).
  {
    base::test::ScopedCommandLine scoped_command_line;
    scoped_command_line.GetProcessCommandLine()->AppendSwitch("single-process");
    scoped_command_line.GetProcessCommandLine()->AppendSwitch(
        switches::kEnableLowResTiling);
    base::test::ScopedFeatureList feature_list;
    feature_list.InitWithFeaturesAndParameters(
        {{base::features::kCobaltDirectTiling,
          {{"CobaltDirectTiling_holdoff_ms", "1000"},
           {"CobaltDirectTiling_disable_low_res_tiling", "false"}}},
         {base::features::kCobaltDirectTilingAsyncImageDecode,
          {{"CobaltDirectTilingAsyncImageDecode_min_image_bytes_to_checker",
            "262144"},
           {"CobaltDirectTilingAsyncImageDecode_max_workers", "1"}}}},
        {});
    cc::LayerTreeSettings settings = GenerateLayerTreeSettings(
        /*is_threaded=*/true, /*is_for_embedded_frame=*/false,
        /*is_for_scalable_page=*/false, gfx::Size(1920, 1080), 1.f);
    EXPECT_EQ(base::Milliseconds(1000),
              settings.direct_picture_quad_cache_holdoff);
    EXPECT_TRUE(settings.create_low_res_tiling);
    EXPECT_EQ(262144u, settings.min_image_bytes_to_checker);
    EXPECT_EQ(1u, settings.max_concurrent_image_decodes);
  }
  {
    base::test::ScopedCommandLine scoped_command_line;
    scoped_command_line.GetProcessCommandLine()->AppendSwitch("single-process");
    base::test::ScopedFeatureList feature_list;
    feature_list.InitWithFeaturesAndParameters(
        {{base::features::kCobaltDirectTiling,
          {{"CobaltDirectTiling_holdoff_ms", "-50"}}},
         {base::features::kCobaltDirectTilingAsyncImageDecode,
          {{"CobaltDirectTilingAsyncImageDecode_min_image_bytes_to_checker",
            "-1"},
           {"CobaltDirectTilingAsyncImageDecode_max_workers", "99"}}}},
        {});
    cc::LayerTreeSettings settings = GenerateLayerTreeSettings(
        /*is_threaded=*/true, /*is_for_embedded_frame=*/false,
        /*is_for_scalable_page=*/false, gfx::Size(1920, 1080), 1.f);
    EXPECT_TRUE(settings.direct_picture_quad_cache_holdoff.is_zero());
    EXPECT_EQ(0u, settings.min_image_bytes_to_checker);
    EXPECT_EQ(cc::kMaxConcurrentCobaltImageDecodes,
              settings.max_concurrent_image_decodes);
  }
  {
    base::test::ScopedCommandLine scoped_command_line;
    scoped_command_line.GetProcessCommandLine()->AppendSwitch("single-process");
    base::test::ScopedFeatureList feature_list;
    feature_list.InitWithFeaturesAndParameters(
        {{base::features::kCobaltDirectTiling, {}},
         {base::features::kCobaltDirectTilingAsyncImageDecode,
          {{"CobaltDirectTilingAsyncImageDecode_max_workers", "2"}}}},
        {});
    cc::LayerTreeSettings settings = GenerateLayerTreeSettings(
        /*is_threaded=*/true, /*is_for_embedded_frame=*/false,
        /*is_for_scalable_page=*/false, gfx::Size(1920, 1080), 1.f);
    EXPECT_EQ(2u, settings.max_concurrent_image_decodes);
  }
}

// Verifies the user experience when async image checkering is enabled across
// TV devices of different core counts: automatic worker selection scales as
// clamp(cores / 2, 1, kMaxConcurrentCobaltImageDecodes) (using 2 workers on
// 4-core devices when idle), and still respects explicit Finch max_workers
// overrides.
TEST(LayerTreeSettings, CobaltAsyncImageDecodeWorkerCountScalesWithCoreCount) {
  // Automatic mode (requested_workers == 0 or negative): cores / 2 clamped to
  // [1, kMaxConcurrentCobaltImageDecodes].
  EXPECT_EQ(1u, GetCobaltAsyncImageDecodeWorkerCount(0, 1));
  EXPECT_EQ(1u, GetCobaltAsyncImageDecodeWorkerCount(0, 2));
  EXPECT_EQ(2u, GetCobaltAsyncImageDecodeWorkerCount(0, 4));
  EXPECT_EQ(2u, GetCobaltAsyncImageDecodeWorkerCount(-1, 4));
  EXPECT_EQ(2u, GetCobaltAsyncImageDecodeWorkerCount(0, 5));
  EXPECT_EQ(3u, GetCobaltAsyncImageDecodeWorkerCount(0, 6));
  EXPECT_EQ(cc::kMaxConcurrentCobaltImageDecodes,
            GetCobaltAsyncImageDecodeWorkerCount(0, 8));
  EXPECT_EQ(cc::kMaxConcurrentCobaltImageDecodes,
            GetCobaltAsyncImageDecodeWorkerCount(0, 16));

  // Explicit Finch override remains respected.
  EXPECT_EQ(1u, GetCobaltAsyncImageDecodeWorkerCount(1, 8));
  EXPECT_EQ(3u, GetCobaltAsyncImageDecodeWorkerCount(3, 4));
  EXPECT_EQ(cc::kMaxConcurrentCobaltImageDecodes,
            GetCobaltAsyncImageDecodeWorkerCount(99, 4));
}
#endif

}  // namespace blink
