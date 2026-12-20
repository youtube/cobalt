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

#ifndef COBALT_BROWSER_FEATURES_H_
#define COBALT_BROWSER_FEATURES_H_

#include <string>

#include "base/feature_list.h"
#include "base/metrics/field_trial_params.h"
#include "base/time/time.h"
#include "build/build_config.h"

namespace cobalt {
namespace features {

// Enables the variations config expiration check.
extern const base::Feature kExperimentConfigExpiration;

// Test finch feature for Finch end to end testing.
extern const base::Feature kTestFinchFeature;

// Test finch feature param for Finch end to end testing.
extern const base::FeatureParam<std::string> kTestFinchFeatureParam;

// Enables native hang reporting via Crashpad.
extern const base::Feature kHangReporting;

// Sets the timeout in seconds for hang watching.
extern const base::FeatureParam<int> kHangWatchTimeSeconds;

// Sets the monitoring period in seconds for hang watching.
extern const base::FeatureParam<int> kHangWatchMonitoringPeriodSeconds;

// Enables thread dump on hang for the main thread.
extern const base::Feature kHangWatchMainThreadDump;

// Enables thread dump on hang for the IO thread.
extern const base::Feature kHangWatchIOThreadDump;

// Enables thread dump on hang for the thread pool threads.
extern const base::Feature kHangWatchThreadPoolDump;

// Enables thread dump on hang for the renderer thread.
extern const base::Feature kHangWatchRendererThreadDump;

// Enables detecting severe hangs (long hangs) via UMA without terminating.
extern const base::Feature kHangWatcherLongHangDetection;

// Enables native abort (LOG(FATAL)) when a long hang is detected.
extern const base::Feature kHangWatcherLongHangKill;

// Sets the timeout in seconds for a hang to be considered a long hang.
extern const base::FeatureParam<int> kLongHangTimeoutSeconds;

// Enables overriding the default metrics collection interval with a fixed
// value.
extern const base::Feature kCobaltMetricsIntervalFeature;

// Sets CPU metrics collection interval in seconds (default 5 min).
extern const base::FeatureParam<int> kCpuMetricsIntervalParam;

// Sets memory metrics collection interval in seconds (default 5 min).
extern const base::FeatureParam<int> kMemoryMetricsIntervalParam;

// Enables virtual address space fragmentation metrics, which are only
// collected on 32-bit Android.
extern const base::Feature kCobaltVirtualAddressSpaceMetrics;

// Probability of emitting the metrics on any given memory collection cycle
// (default 0.01, i.e. one cycle in a hundred).
extern const base::FeatureParam<double>
    kVirtualAddressSpaceSampleProbabilityParam;

// Enables Cobalt Memory Attribution Manager.
extern const base::Feature kCobaltMemoryAttributionManager;

// Sets Cobalt Memory Attribution reporting interval in seconds (default 10
// min).
extern const base::FeatureParam<int>
    kCobaltMemoryAttributionReportIntervalParam;

// Enables custom memory buffer size for in-memory updates.
extern const base::Feature kInMemoryUpdatesMemoryBuffer;

// Sets the memory buffer size in bytes.
extern const base::FeatureParam<int> kInMemoryUpdatesMemoryBufferParam;

// Disables showing the splash screen.
extern const base::Feature kDisableSplashScreen;

// Forces the display of a video as the splash screen.
extern const base::Feature kForceVideoSplashScreen;

// Hides the main page from when it has loaded until the video splash screen
// switches to it. Enabled by default.
BASE_DECLARE_FEATURE(kHideMainPageDuringVideoSplashScreen);

// Enables reading the splash screen assets that the WebApp cached with the
// Cache API of the splash domain (splash.webm, splash.png). When disabled, the
// splash screen uses its built-in assets without reading the cache. Disabled by
// default, so that Finch's crash safe mode (the empty experiment config)
// reverts to the built-in assets if a cached asset crashes Cobalt at startup,
// and so that Finch can turn it off as a kill switch.
// Locally: --enable-features=EnableCachedSplashFile
BASE_DECLARE_FEATURE(kEnableCachedSplashFile);

// Enables overriding the splash screen configuration with the params below.
BASE_DECLARE_FEATURE(kSplashScreenConfig);

// How long after the splash screen starts Cobalt switches to the main
// WebContents, once that has loaded (default: 1500ms). The splash screen starts
// when its page finishes loading or, for a video, when the video starts
// playing, within 2s. If SplashScreenConfig is enabled, it is also passed
// to the splash screen as the "timeout" query param (in ms), and the built-in
// splash screen stays up until then instead of closing when its animation
// ends. Values need a unit, e.g., "3s" or "2500ms".
// Locally: --enable-features=SplashScreenConfig:SplashScreenConfig_timeout/3s
BASE_DECLARE_FEATURE_PARAM(base::TimeDelta, kSplashScreenTimeoutParam);

#if !BUILDFLAG(COBALT_IS_RELEASE_BUILD)
// Overrides the URL loaded as the splash screen. If empty (the default) or not
// a valid URL, the built-in splash screen (switches::kSplashScreenURL) is used.
// The "force_image", "cache" and "timeout" query params are still appended.
// Only available in non-gold builds; gold builds always use the built-in
// splash screen. The value must be URL-encoded, e.g., for http://example.com:
// --enable-features=SplashScreenConfig:SplashScreenConfig_url/http%3A%2F%2Fexample.com
BASE_DECLARE_FEATURE_PARAM(std::string, kSplashScreenUrlParam);
#endif  // !BUILDFLAG(COBALT_IS_RELEASE_BUILD)

// Enables video Picture-in-Picture support.
extern const base::Feature kEnablePictureInPicture;

// Enables native memory ablation study to verify Finch and memory metrics.
extern const base::Feature kCobaltNativeMemoryAblation;

// Memory ablation size to allocate in Megabytes (default: 0).
extern const base::FeatureParam<int> kMemoryAblationSizeMBParam;

// Delay before performing memory ablation (default: 0s).
extern const base::FeatureParam<base::TimeDelta> kMemoryAblationDelayParam;

// Enables GPU memory ablation study to allocate and hold GPU memory.
BASE_DECLARE_FEATURE(kCobaltGpuMemoryAblation);

// GPU memory ablation size to allocate in Megabytes (default: 0).
extern const base::FeatureParam<int> kGpuMemoryAblationSizeMBParam;

// Delay before performing GPU memory ablation (default: 0s).
extern const base::FeatureParam<base::TimeDelta> kGpuMemoryAblationDelayParam;

// Enables Cobalt memory pressure evaluators.
extern const base::Feature kEnableCobaltMemoryPressureEvaluator;

// Threshold fraction of process memory budget for moderate memory pressure.
extern const base::FeatureParam<double>
    kCobaltMemoryPressureModerateFractionParam;

// Threshold fraction of process memory budget for critical memory pressure.
extern const base::FeatureParam<double>
    kCobaltMemoryPressureCriticalFractionParam;

// Process memory budget override in Megabytes (0 = auto-resolve from physical
// RAM).
extern const base::FeatureParam<int> kCobaltMemoryPressureBudgetMBParam;

// Polling interval in seconds for memory pressure evaluation.
extern const base::FeatureParam<int>
    kCobaltMemoryPressurePollIntervalSecondsParam;

// Runs H5vccPlatformServiceManager and PlatformService Mojo receivers on a
// dedicated CobaltPlatformService thread instead of the browser UI thread.
BASE_DECLARE_FEATURE(kCobaltPlatformServicesOffUiThread);

// Freezes the web app (document freeze event, JS timers stopped, freeze-time
// memory purging) when the Android Activity is stopped, after an optional
// delay. Disabled by default: Chrobalt currently never freezes in the
// background on Android TV (except NVIDIA Shield). Replaces the retired
// EnableFreeze Java switch.
BASE_DECLARE_FEATURE(kCobaltFreezeOnBackground);

// Delay in milliseconds between the visibilitychange:hidden event and the
// freeze event when kCobaltFreezeOnBackground is enabled. 0 freezes
// immediately; 1500 matches the Cobalt 25 Conceal -> Freeze delay.
extern const base::FeatureParam<int> kCobaltFreezeOnBackgroundDelayMs;

// Defers CobaltActivity's cookie and localStorage flush from onStop() to
// freezeActiveWebContents() when a delayed background freeze (delayMs > 0) is
// scheduled, so writes performed during visibilitychange:hidden are committed.
BASE_DECLARE_FEATURE(kCobaltFlushStorageOnFreeze);

#if BUILDFLAG(IS_ANDROID)
// Android-only: Enables and configures persisting the 16-byte process state
// summary to Android's ActivityManager.setProcessStateSummary() (API 30+).
BASE_DECLARE_FEATURE(kCobaltProcessStateSummary);

// Android-only: Minimum interval between rate-limited process state summary
// flushes to ActivityManager (default: 15s).
BASE_DECLARE_FEATURE_PARAM(base::TimeDelta,
                           kProcessStateSummaryMinFlushIntervalParam);

// Android-only: Keeps the Android MediaSession published by CobaltMediaSession
// active for a grace period after the web MediaSession stops being
// controllable, instead of releasing it immediately. Chromium removes a player
// from the web MediaSession once it reaches the end of stream, so this keeps
// the Android MediaSession continuous between back-to-back ads, or between an
// ad and the content, for media controllers and voice assistants.
BASE_DECLARE_FEATURE(kCobaltDelayMediaSessionDeactivation);

// Android-only: Grace period in milliseconds before the Android MediaSession is
// released when kCobaltDelayMediaSessionDeactivation is enabled (default:
// 3000). 0 releases it immediately.
BASE_DECLARE_FEATURE_PARAM(int, kCobaltMediaSessionDeactivationDelayMs);

// Android-only: Deduplicates redundant MediaSessionCompat.setMetadata() and
// MediaSessionCompat.setPlaybackState() Binder IPCs in CobaltMediaSession.
// Skips setMetadata() when title, artist, album, artwork, and duration are
// unchanged, and skips setPlaybackState() when state, actions, playback rate,
// and position are unchanged. While playing, the position may differ from its
// extrapolation by up to kCobaltMediaSessionPositionToleranceMs; while paused
// or at zero speed it must match exactly (b/573226176).
BASE_DECLARE_FEATURE(kCobaltDeduplicateMediaSessionUpdates);

// Android-only: Maximum playback position drift in milliseconds between the
// last published PlaybackStateCompat extrapolation and a new MediaPosition
// before setPlaybackState() is re-sent while playing, when
// kCobaltDeduplicateMediaSessionUpdates is enabled (default: 1000).
BASE_DECLARE_FEATURE_PARAM(int, kCobaltMediaSessionPositionToleranceMs);
#endif  // BUILDFLAG(IS_ANDROID)

// Deduplicates prior-session BrowserStabilityMetrics .pma files (single
// authoritative startup reader/merger) and Android ApplicationExitInfo records
// across sessions.
BASE_DECLARE_FEATURE(kCobaltStabilityMetricsDeduplication);

// Also writes HttpServerProperties to disk when the app is paused, instead of
// leaving it to its 60 s write-coalescing timer, which a background kill does
// not honor. Enabled by default; kept behind a flag so a holdback study can
// disable it via Finch (e.g. once QUIC lands).
BASE_DECLARE_FEATURE(kCobaltFlushHttpServerPropertiesOnPause);

// Gates independent Finch/Mendel experimentation on Cobalt's on-disk HTTP cache
// capacity (DIR_CACHE/Cache), decoupled from V8 code-cache optimizations. When
// enabled, `cobalt_http_cache_size_bytes` (default: 12 MiB on Android, 9 MiB
// on non-Android, clamped to [1048576, 1073741824]) overrides Android's 25 MiB
// default and sets the non-Android configured HTTP quota for additive
// validation against `kSbMaxSystemPathCacheDirectorySize` in
// `ResolveCacheQuotas()`.
BASE_DECLARE_FEATURE(kCobaltHttpCacheQuota);
BASE_DECLARE_FEATURE_PARAM(int, kCobaltMaxHttpCacheSizeBytes);

// Gates V8 JavaScript generated code cache optimizations:
// 1. Raises `Code Cache/js` capacity via
//    `CobaltCodeCacheOptimization_size_bytes` (default: 10485760 bytes /
//    10 MiB, clamped to [1048576, 1073741824], while `Code Cache/wasm` stays
//    capped at 1 MiB) so cold-start bytecode writes do not cross SimpleCache's
//    90% eviction watermark. On non-Android platforms, this value is validated
//    additively against `kSbMaxSystemPathCacheDirectorySize` in
//    `ResolveCacheQuotas()`.
// 2. When `CobaltCodeCacheOptimization_bypass_heat_check` is true (default),
//    sets `WebPreferences::v8_cache_options` to `kCodeWithoutHeatCheck` instead
//    of `kDefault` so Launch #1 after install, cache clear, or weekly JS
//    updates produces deferred bytecode (via Blink's existing
//    `PostDelayedIdleTask` queue) for Launch #2 instead of waiting until
//    Launch #3.
BASE_DECLARE_FEATURE(kCobaltCodeCacheOptimization);
BASE_DECLARE_FEATURE_PARAM(int, kCobaltGeneratedCodeCacheSizeBytes);
BASE_DECLARE_FEATURE_PARAM(bool, kCobaltV8CodeCacheBypassHeatCheck);

// Modeled on upstream `ChromeContentBrowserClient::PostAfterStartupTask()`
// (`chrome/browser/after_startup_task_utils.cc`) and
// `AwContentBrowserClient::PostAfterStartupTask()`
// (`android_webview/browser/aw_content_browser_client.cc`). Base
// `ContentBrowserClient` (inherited by `ShellContentBrowserClient`) posts
// immediately at t=0ms and returns `IsBrowserStartupComplete() == true`.
//
// How this also gates `BEST_EFFORT` background tasks across all platforms:
// 1. During `BrowserMainLoop::CreateThreads()`
//    (`content/browser/browser_main_loop.cc`), Chromium posts its
//    startup-completion callback *through*
//    `ContentBrowserClient::PostAfterStartupTask()`. Until that callback runs,
//    `BrowserTaskExecutor::OnStartupComplete()`
//    (`content/browser/scheduler/browser_task_queues.cc`) has not executed,
//    keeping `QueueType::kBestEffort` disabled on `BrowserThread::UI` and
//    `BrowserThread::IO` (which also holds `BrowserThread::PostBestEffortTask`
//    callers such as `ChromeBlobStorageContext` old-directory cleanup).
// 2. For `base::ThreadPool` `TaskPriority::BEST_EFFORT` worker tasks (such as
//    `ClearOtherStabilityMetricsPmaFiles()`,
//    `BtmStorage::DeleteDatabaseFiles()` when `"DIPS"` is disabled,
//    `RecordPriorSessionExitReasons()`, and `MigrationManager` legacy file
//    cleanup): `!BUILDFLAG(IS_ANDROID)` platforms hold
//    `BrowserMainLoop::scoped_best_effort_execution_fence_`, and on
//    `BUILDFLAG(IS_ANDROID)` `CobaltBrowserMainParts::PreCreateThreads()` holds
//    an explicit `ScopedBestEffortExecutionFence` via
//    `HoldThreadPoolBestEffortFenceIfDeferred()` until `PostAfterStartupTask`
//    flushes.
//
// Queued callbacks and `BEST_EFFORT` gates are released when the primary web
// app calls `h5vcc.system.notifyMainReady()` or when
// `CobaltDeferAfterStartupTasks_failsafe_delay` fires (default: 8500ms to cover
// ~3-7s TV cold-start `notifyMainReady()` with 1.5s headroom; clamped to
// [0ms, 9500ms] so +10s `BEST_EFFORT` startup storage metrics always run before
// Android's +15s Initial UMA Log).
BASE_DECLARE_FEATURE(kCobaltDeferAfterStartupTasks);
BASE_DECLARE_FEATURE_PARAM(base::TimeDelta,
                           kCobaltDeferAfterStartupTasksFailsafeDelay);

// Replaces the continuous MAP_SHARED file-backed BrowserStabilityMetrics .pma
// allocator with a local-memory 128 KiB PMA on !BUILDFLAG(IS_IOS) (tvOS lacks
// pause/resume lifecycle wiring). Persists atomic snapshots via
// ImportantFileWriter::WriteFileAtomically() at the midpoint of each UMA
// upload interval (clamped to [30 s, 30 m]) while foregrounded and on
// pause/shutdown, and deletes stale on-disk snapshots once each UMA log closes
// (b/594763927, rel. b/288205896).
//
// Optional Finch experiment parameters (both default to 0):
// - `CobaltStabilityPmaPeriodicFlush_initial_flush_delay_sec`: when > 0
//   (clamped to [5 s, 300 s]), schedules one foreground startup snapshot at
//   that delay to protect early crashes prior to the first midpoint flush.
// - `CobaltStabilityPmaPeriodicFlush_flush_interval_sec`: when > 0 (clamped to
//   [10 s, 1800 s]), overrides the one-shot midpoint delay with a repeating
//   periodic flush interval between UMA log closes (still deleting stale
//   snapshots on log close and pausing when backgrounded or recording is off).
BASE_DECLARE_FEATURE(kCobaltStabilityPmaPeriodicFlush);
BASE_DECLARE_FEATURE_PARAM(int, kCobaltStabilityPmaInitialFlushDelaySec);
BASE_DECLARE_FEATURE_PARAM(int, kCobaltStabilityPmaFlushIntervalSec);

#if BUILDFLAG(IS_STARBOARD)
// Keeps a minimal Cobalt 25-readable Starboard storage record synchronized with
// mirrored sign-in and PIN/parental control localStorage keys on Starboard
// platforms, reconciles Cobalt 25 updates on re-upgrade, and publishes this
// app's cleanup manifest entry. Disabling acts as a reversible kill switch that
// retains the named legacy record on disk without starting the writer or
// reconciler.
BASE_DECLARE_FEATURE(kCobaltLegacyRollbackRecord);

// Permanently sunsets rollback mirroring on Starboard platforms (takes
// precedence over kCobaltLegacyRollbackRecord). Skips reconciliation and
// writer startup and idempotently deletes the named legacy record, unnamed
// fallback record, digest and cleanup nonce files, and this app's cleanup
// manifest entry.
BASE_DECLARE_FEATURE(kCobaltSunsetLegacyRollbackRecord);

// Comma-separated extra localStorage namespaces appended to the built-in
// rollback allowlist.
BASE_DECLARE_FEATURE_PARAM(std::string, kCobaltRollbackExtraNamespaces);

// Comma-separated extra localStorage key suffixes classified as security/safety
// keys and mirrored atomically alongside identity keys.
BASE_DECLARE_FEATURE_PARAM(std::string, kCobaltRollbackExtraKeySuffixes);
#endif  // BUILDFLAG(IS_STARBOARD)

}  // namespace features
}  // namespace cobalt

#endif  // COBALT_BROWSER_FEATURES_H_
