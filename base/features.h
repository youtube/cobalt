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

// When enabled, DiscardableSharedMemoryManager does not keep its own long-lived
// mapping of each discardable segment. In single-process mode the client
// already maps the segment in the same process, so this halves the virtual
// address space used by discardable memory. The manager keeps the file
// descriptor and maps a segment only briefly when purging it.
BASE_EXPORT BASE_DECLARE_FEATURE(kCobaltDiscardableSingleMapping);

// When enabled, MODERATE memory pressure makes DiscardableSharedMemoryManager
// purge unlocked discardable segments until usage is within
// |moderate_limit_fraction| of the memory limit, instead of upstream's 1/2.
// Purging uses madvise, so the memory of unlocked (not in use) image decodes,
// Skia cache entries, etc. is returned to the OS immediately.
BASE_EXPORT BASE_DECLARE_FEATURE(kCobaltDiscardableModeratePressureLimit);
BASE_EXPORT BASE_DECLARE_FEATURE_PARAM(
    double,
    kCobaltDiscardableModeratePressureLimitFraction);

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
// defaults to 32. Values above 256 MB, the largest upstream default, are
// capped. Disabling the feature restores the upstream per-platform defaults.
// --force-gpu-mem-discardable-limit-mb still takes precedence over both.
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

// When enabled, forces V8 to flush eligible bytecode/code (kForceFlush) during
// CRITICAL memory pressure GCs.
BASE_EXPORT BASE_DECLARE_FEATURE(kCobaltV8FlushCodeOnCriticalMemoryPressure);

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
// on prepaint (non-visible) tiles; 0 disables prepaint raster entirely.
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

// When enabled, skips queueing read-only cookie access timestamp updates
// (COOKIE_UPDATEACCESS) to SQLite in
// SQLitePersistentCookieStore::Backend::UpdateCookieAccessTime() so routine
// HTTP cookie reads do not trigger Cobalt's 1-second background SQLite commit
// (2 fsync()s per commit), while real cookie mutations (COOKIE_ADD and
// COOKIE_DELETE) continue to batch and persist normally.
// This is safe on Cobalt because:
// 1. Web applications (e.g. Kabuki) never observe last_access_utc (HTTP Cookie
//    headers only send name=value, and neither document.cookie nor h5vcc
//    exposes cookie access timestamps).
// 2. CookieMonster still updates LastAccessDate() in memory, COOKIE_ADD still
//    writes last_access_utc on cookie creation/rotation, and persisted
//    last_access_utc is only used by Chromium for LRU overflow eviction when a
//    domain exceeds kDomainMaxCookies (180), whereas Cobalt holds < 20 cookies.
// Disabled by default for Finch/Mendel A/B experimentation
// (--enable-features=CobaltSkipCookieUpdateAccess).
BASE_EXPORT BASE_DECLARE_FEATURE(kCobaltSkipCookieUpdateAccess);
// When enabled, optimizes LocalStorage LevelDB options (enabling reuse_logs
// so cold-start DB::Open() reuses the existing write-ahead log without
// synchronously compacting on open) and skips empty 0-mutation commits
// while preserving Cobalt's 1s commit delay and synchronous writes
// (sync = true). Disabled by default to allow controlled Finch/Mendel A/B
// experimentation (--enable-features=CobaltLocalStorageReuseLogsAndSkipEmptyCommits).
BASE_EXPORT BASE_DECLARE_FEATURE(
    kCobaltLocalStorageReuseLogsAndSkipEmptyCommits);

// When enabled, configures Chromium's compositor skewport (0.3s target time,
// clamped to max_viewport_fraction of screen height) and promotes unoccluded
// skewport tiles during active 2D translation animations to TilePriority::NOW
// (with distance > 0) under CUTOFF_ALLOW_REQUIRED_ONLY.
BASE_EXPORT BASE_DECLARE_FEATURE(kCobaltAnimationTileLookahead);
BASE_EXPORT BASE_DECLARE_FEATURE_PARAM(
    double,
    kCobaltAnimationTileLookaheadMaxViewportFraction);

#if BUILDFLAG(IS_ANDROID)
// When enabled, sets InProcessRendererThread to kDisplayCritical thread type
// on Android, matching multi-process Chromium renderer main thread priority.
// Disabled by default to enable controlled Finch experimentation
// (--enable-features=CobaltAndroidDisplayCriticalInProcessRenderer).
// This is strictly turned off / omitted on Starboard/Linux.
BASE_EXPORT BASE_DECLARE_FEATURE(
    kCobaltAndroidDisplayCriticalInProcessRenderer);
#endif  // BUILDFLAG(IS_ANDROID)

#if BUILDFLAG(IS_STARBOARD)
// When enabled, reduces the default helper thread stack size to 256KB on
// 32-bit Starboard builds (excluding ASan/TSan) to save virtual memory
// (b/552601001), while keeping explicit 1MB carve-outs for high-risk threads
// (in-process GPU main, in-process renderer main, and Blink NonMainThread).
// Disabled by default for controlled Finch/Mendel A/B experimentation
// (--enable-features=CobaltReduceStarboardThreadStackSize).
BASE_EXPORT BASE_DECLARE_FEATURE(kCobaltReduceStarboardThreadStackSize);
#endif  // BUILDFLAG(IS_STARBOARD)

// When enabled, activates configurable MSE buffer eviction policies in
// SourceBufferStream and per-block media pool release in
// DecoderBufferAllocator. Disabled by default; when disabled, stock Chromium
// MSE eviction and Starboard pool behavior apply verbatim. Enabling with zero
// parameter overrides activates the recommended production configuration; every
// parameter remains Finch-overridable under the "CobaltMseEviction:" prefix to
// match RDKLabs / h5vcc.experiments featureParam keys.
BASE_EXPORT BASE_DECLARE_FEATURE(kCobaltMseEviction);
// Optional fixed back-horizon override in ms: evict whole GOPs ending before
// |playhead - back_ms|. Negative (default) uses the adaptive quantized
// {31 s, 21 s, 11 s} ladder driven by back_budget_mb; non-negative overrides
// with a fixed horizon.
BASE_EXPORT BASE_DECLARE_FEATURE_PARAM(int, kCobaltMseEvictionBackMs);
// Byte budget in MiB for the adaptive quantized {31 s, 21 s, 11 s} video
// back-horizon ladder when back_ms < 0. Non-positive disables adaptive
// back-horizon eviction.
BASE_EXPORT BASE_DECLARE_FEATURE_PARAM(int, kCobaltMseEvictionBackBudgetMb);
// When true, steps down video back-horizon under OS memory pressure (one rung
// on MODERATE, instant 1 s rescue bypassing pool-slack gating on CRITICAL)
// without wiping the forward buffer. Defaults to false (opt-in for platforms
// with calibrated OS pressure signals rather than legacy cgroup thresholds).
BASE_EXPORT BASE_DECLARE_FEATURE_PARAM(bool, kCobaltMseEvictionPressureLadder);
// Small-video retention floor in MiB: do not evict by horizon while the video
// stream holds at most this many bytes.
BASE_EXPORT BASE_DECLARE_FEATURE_PARAM(int, kCobaltMseEvictionFloorMb);
// When true, horizon eviction only triggers when the upcoming append would
// otherwise exceed the media buffer pool's currently committed capacity.
BASE_EXPORT BASE_DECLARE_FEATURE_PARAM(bool, kCobaltMseEvictionSlack);
// Reachability horizon in ms: drop buffered ranges the playhead cannot reach
// within this duration (including ranges ahead left by a backward seek).
// Non-positive disables reachability eviction.
BASE_EXPORT BASE_DECLARE_FEATURE_PARAM(int, kCobaltMseEvictionReachMs);
// Optional video hard-cap override in MiB (only lowers the platform cap, never
// raises it). Non-positive uses the platform cap.
BASE_EXPORT BASE_DECLARE_FEATURE_PARAM(int, kCobaltMseEvictionCapMb);
// Per-block media buffer pool release during playback: negative disables (stock
// behavior); non-negative enables releasing empty fallback blocks back to the
// OS while retaining up to this many empty blocks warm in the pool.
BASE_EXPORT BASE_DECLARE_FEATURE_PARAM(int,
                                       kCobaltMseEvictionReleaseRetainBlocks);
// Minimum delay in ms after a fallback block becomes empty before releasing it
// back to the OS (only applies when release_retain_blocks >= 0). Non-positive
// releases immediately.
BASE_EXPORT BASE_DECLARE_FEATURE_PARAM(int, kCobaltMseEvictionReleaseGraceMs);
// Optional media buffer pool initial capacity override in MiB: negative keeps
// the platform SbMediaGetInitialBufferCapacity(); non-negative overrides it
// (e.g. 0 lets the pool grow/shrink purely in allocation_unit slabs).
BASE_EXPORT BASE_DECLARE_FEATURE_PARAM(int,
                                       kCobaltMseEvictionInitialCapacityMb);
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
