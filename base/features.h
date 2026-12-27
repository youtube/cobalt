// Copyright 2022 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef BASE_FEATURES_H_
#define BASE_FEATURES_H_

#include "base/base_export.h"
#include "base/feature_list.h"
#include "base/metrics/field_trial_params.h"

namespace base::features {

// All features in alphabetical order. The features should be documented
// alongside the definition of their values in the .cc file.

// Alphabetical:
#if BUILDFLAG(IS_COBALT)
// When enabled, Cobalt will handle TRIM_MEMORY_RUNNING_LOW and
// TRIM_MEMORY_RUNNING_MODERATE signals as moderate memory pressure on Android.
BASE_EXPORT BASE_DECLARE_FEATURE(kCobaltEnableModerateMemoryPressure);

// When enabled, image transfer cache entries bypass serialization and transfer
// images directly to the GPU service thread in-process.
BASE_EXPORT BASE_DECLARE_FEATURE(kCobaltInProcessImageTransferCache);

// When enabled, overrides the memory pressure throttling cooldown (60s default)
// with the configured cooldown_seconds parameter on Android.
BASE_EXPORT BASE_DECLARE_FEATURE(kCobaltMemoryPressureCooldown);

// The throttling cooldown in seconds between memory pressure notifications when
// kCobaltMemoryPressureCooldown is enabled.
BASE_EXPORT BASE_DECLARE_FEATURE_PARAM(int,
                                       kCobaltMemoryPressureCooldownSeconds);

// When enabled, gates the CC image decode cache items limit and size limit (in
// MB) via Finch feature and parameters.
BASE_EXPORT BASE_DECLARE_FEATURE(kCobaltCCImageCacheLimitItems);
BASE_EXPORT BASE_DECLARE_FEATURE_PARAM(int, kCobaltCCImageCacheLimitItemsCount);
BASE_EXPORT BASE_DECLARE_FEATURE_PARAM(int, kCobaltCCImageCacheLimitItemsMbs);

// When enabled, gates the GPU memory budget via Finch feature and parameter.
BASE_EXPORT BASE_DECLARE_FEATURE(kCobaltForceGpuMemAvailable);
BASE_EXPORT BASE_DECLARE_FEATURE_PARAM(int, kCobaltForceGpuMemAvailableMb);

// When enabled, overrides the GPU discardable cache size limit returned by
// gpu::DiscardableCacheSizeLimit(), which caps the unlocked entries kept by the
// GPU service transfer cache (e.g. uploaded decoded images) and the
// discardable texture managers. Enabled by default on 3P/Starboard platforms.
// Disabled by default on Android TV, where Cobalt runs in low-end device mode
// and the upstream limit is already 1 MB. The parameter is the limit in MB and
// defaults to 1, the upstream low-end Android value. Values above 256 MB, the
// largest upstream default, are capped. Disabling the feature restores the
// upstream per-platform defaults. --force-gpu-mem-discardable-limit-mb still
// takes precedence over both.
BASE_EXPORT BASE_DECLARE_FEATURE(kCobaltGpuDiscardableCacheLimit);
BASE_EXPORT BASE_DECLARE_FEATURE_PARAM(int, kCobaltGpuDiscardableCacheLimitMb);

// When enabled, gates the V8 max old space size via Finch feature and
// parameter.
BASE_EXPORT BASE_DECLARE_FEATURE(kCobaltV8MaxOldSpaceSize);
BASE_EXPORT BASE_DECLARE_FEATURE_PARAM(int, kCobaltV8MaxOldSpaceSizeMb);

// When enabled, gates the V8 initial old space size via Finch feature and
// parameter.
BASE_EXPORT BASE_DECLARE_FEATURE(kCobaltV8InitialOldSpaceSize);
BASE_EXPORT BASE_DECLARE_FEATURE_PARAM(int, kCobaltV8InitialOldSpaceSizeMb);

// When enabled, V8 runs with --optimize-for-size, favoring memory reduction over
// execution speed. Enabled by default on Android to preserve existing status
// quo, and disabled by default on 3P (non-Android) platforms to unlock locked
// 30 FPS UI framerates, while allowing dynamic control via Finch or command
// line.
BASE_EXPORT BASE_DECLARE_FEATURE(kCobaltV8OptimizeForSize);

// When enabled, overrides the compositor skewport target times, which control
// speculative pre-rastering of offscreen tiles. When disabled, the upstream
// Chromium defaults apply (1.0 software raster / 0.2 GPU raster). Both params
// default to 0, which disables pre-rastering to reduce GPU texture memory.
BASE_EXPORT BASE_DECLARE_FEATURE(kCobaltSkewportTargetTime);
// Applies to software raster. Upstream Chromium default is 1.0.
BASE_EXPORT BASE_DECLARE_FEATURE_PARAM(double,
                                       kCobaltSkewportTargetTimeInSeconds);
// Applies to GPU raster. Upstream Chromium default is 0.2.
BASE_EXPORT BASE_DECLARE_FEATURE_PARAM(
    double,
    kCobaltGpuRasterizationSkewportTargetTimeInSeconds);

// When enabled, gates the compositor's prepaint memory budget via Finch feature
// and parameter. Applies to all Cobalt platforms (Android TV and 3P/Starboard).
// The parameter is the percentage of the tile memory budget that may be spent
// on prepaint (non-visible) tiles. 0 (the default) disables prepaint raster
// entirely and keeps the GPU memory priority cutoff at
// CUTOFF_ALLOW_REQUIRED_ONLY; a non-zero value also switches the cutoff to
// CUTOFF_ALLOW_NICE_TO_HAVE so that prepaint tiles are rastered.
BASE_EXPORT BASE_DECLARE_FEATURE(kCobaltMaxMemoryForPrepaint);
BASE_EXPORT BASE_DECLARE_FEATURE_PARAM(int,
                                       kCobaltMaxMemoryForPrepaintPercentage);

// When enabled, gates Cobalt persistent storage cleanup and unused database
// removal optimizations (disabling BTM/DIPS, relocating GPU shader caches to
// DIR_CACHE and purging orphaned USER_DATA cache directories, disabling unused
// Chromium databases, and running SessionStorage and VideoDecodeStats in
// memory). Disabled by default to allow controlled Finch/Mendel A/B
// experimentation (--enable-features=CobaltStorageCleanup).
BASE_EXPORT BASE_DECLARE_FEATURE(kCobaltStorageCleanup);

// When enabled, configures Chromium's compositor skewport (0.3s target time,
// clamped to max_viewport_fraction of screen height) and promotes unoccluded
// skewport tiles during active 2D translation animations to TilePriority::NOW
// (with distance > 0) under CUTOFF_ALLOW_REQUIRED_ONLY.
BASE_EXPORT BASE_DECLARE_FEATURE(kCobaltAnimationTileLookahead);
BASE_EXPORT BASE_DECLARE_FEATURE_PARAM(
    double,
    kCobaltAnimationTileLookaheadMaxViewportFraction);

// When enabled in single-process builds, renders static PictureLayers directly
// via PictureDrawQuad with in-process GPU transfer-cache image lookup and
// burst single-visible texture caching. Disabled by default for controlled
// Finch/Mendel A/B experimentation (--enable-features=CobaltDirectTiling).
BASE_EXPORT BASE_DECLARE_FEATURE(kCobaltDirectTiling);

// Controls whether CobaltDirectTiling disables low-resolution tiling on
// platforms that otherwise enable it (Android). Exposed so Android experiments
// can isolate low-res tiling from direct picture quads without a new binary.
BASE_EXPORT BASE_DECLARE_FEATURE_PARAM(bool,
                                       kCobaltDirectTilingDisableLowResTiling);

// Holdoff duration in milliseconds to keep visible layers in single-visible
// TileDrawQuad textures across navigation bursts before reclaiming to direct
// PictureDrawQuad rendering. Negative values are clamped to 0.
BASE_EXPORT BASE_DECLARE_FEATURE_PARAM(int, kCobaltDirectTilingHoldoffMs);

// When enabled alongside CobaltDirectTiling, checkers eligible lazy images
// above the configured min_image_bytes_to_checker threshold (set in
// GenerateLayerTreeSettings) that lack a kAsync decoding hint, including
// explicit <img decoding="sync"> and <img> content transitions (which may
// briefly checker on source swaps). Also re-checkers evicted unlocked images
// and enables bounded parallel ThreadPool out-of-raster image decode workers.
// Disabled by default
// (--enable-features=CobaltDirectTiling,CobaltDirectTilingAsyncImageDecode).
BASE_EXPORT BASE_DECLARE_FEATURE(kCobaltDirectTilingAsyncImageDecode);

// Minimum decoded image byte size to checker when
// CobaltDirectTilingAsyncImageDecode is enabled (default 128 KiB). Negative
// values are clamped to 0.
BASE_EXPORT BASE_DECLARE_FEATURE_PARAM(
    int,
    kCobaltDirectTilingAsyncImageDecodeMinBytesToChecker);

// Overrides the concurrent out-of-raster image decode worker count when
// CobaltDirectTilingAsyncImageDecode is enabled: 0 uses the caller's automatic
// core-based cap (clamp(cores / 2, 1, kMaxConcurrentCobaltImageDecodes)), 1
// keeps Chromium's stock single-worker path so async checkering can be
// measured independently from parallel decoding, and values > 1 request that
// many concurrent workers (clamped by the caller).
BASE_EXPORT BASE_DECLARE_FEATURE_PARAM(
    int,
    kCobaltDirectTilingAsyncImageDecodeMaxWorkers);

#if BUILDFLAG(IS_ANDROID)
// When enabled, sets InProcessRendererThread to kDisplayCritical thread type
// on Android, matching multi-process Chromium renderer main thread priority.
// Disabled by default to enable controlled Finch experimentation
// (--enable-features=CobaltAndroidDisplayCriticalInProcessRenderer).
// This is strictly turned off / omitted on Starboard/Linux.
BASE_EXPORT BASE_DECLARE_FEATURE(
    kCobaltAndroidDisplayCriticalInProcessRenderer);
#endif  // BUILDFLAG(IS_ANDROID)
#endif  // BUILDFLAG(IS_COBALT)

BASE_EXPORT BASE_DECLARE_FEATURE(kFeatureParamWithCache);

BASE_EXPORT BASE_DECLARE_FEATURE(kFastFilePathIsParent);

BASE_EXPORT BASE_DECLARE_FEATURE_PARAM(bool,
                                       kUseRustJsonParserInCurrentSequence);

BASE_EXPORT BASE_DECLARE_FEATURE(kLowEndMemoryExperiment);

BASE_EXPORT BASE_DECLARE_FEATURE_PARAM(size_t, kLowMemoryDeviceThresholdMB);

#if BUILDFLAG(IS_ANDROID) || BUILDFLAG(IS_CHROMEOS)
BASE_EXPORT BASE_DECLARE_FEATURE(kPartialLowEndModeOn3GbDevices);
BASE_EXPORT BASE_DECLARE_FEATURE(kPartialLowEndModeOnMidRangeDevices);
#endif

#if BUILDFLAG(IS_ANDROID)
BASE_EXPORT BASE_DECLARE_FEATURE(kBackgroundNotPerceptibleBinding);
BASE_EXPORT BASE_DECLARE_FEATURE(kCollectAndroidFrameTimelineMetrics);
BASE_EXPORT BASE_DECLARE_FEATURE(
    kPostPowerMonitorBroadcastReceiverInitToBackground);
BASE_EXPORT BASE_DECLARE_FEATURE(kPostGetMyMemoryStateToBackground);
BASE_EXPORT BASE_DECLARE_FEATURE(kUseSharedRebindServiceConnection);
#endif

#if BUILDFLAG(ENABLE_MUTEX_PRIORITY_INHERITANCE)
BASE_EXPORT BASE_DECLARE_FEATURE(kUsePriorityInheritanceMutex);
#endif  // BUILDFLAG(ENABLE_MUTEX_PRIORITY_INHERITANCE)

// Policy for emitting profiler metadata from `ThreadController`.
enum class EmitThreadControllerProfilerMetadata {
  // Always emit metadata.
  kForce,
  // Emit metadata only if enabled via the `FeatureList`.
  kFeatureDependent,
};

// Initializes global variables that depend on `FeatureList`. Must be invoked
// early on process startup, but after `FeatureList` initialization. Different
// parts of //base read experiment state from global variables instead of
// directly from `FeatureList` to avoid data races (default values are used
// before this function is called to initialize the global variables).
BASE_EXPORT void Init(EmitThreadControllerProfilerMetadata
                          emit_thread_controller_profiler_metadata);

}  // namespace base::features

#endif  // BASE_FEATURES_H_
