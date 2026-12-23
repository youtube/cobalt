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

#include "cobalt/browser/features.h"

#include "cobalt/build/configs/buildflags.h"

namespace cobalt {
namespace features {

// Enables the variations config expiration check.
BASE_FEATURE(kExperimentConfigExpiration,
             "ExperimentConfigExpiration",
             base::FEATURE_DISABLED_BY_DEFAULT);

// Test feature, does not enable any features.
BASE_FEATURE(kTestFinchFeature,
             "TestFinchFeature",
             base::FEATURE_DISABLED_BY_DEFAULT);

const base::FeatureParam<std::string> kTestFinchFeatureParam{
    &kTestFinchFeature, "TestFinchFeatureParam", ""};

BASE_FEATURE(kHangReporting,
             "HangReporting",
             base::FEATURE_DISABLED_BY_DEFAULT);

const base::FeatureParam<int> kHangWatchTimeSeconds{&kHangReporting,
                                                    "HangWatchTimeSeconds", 10};

const base::FeatureParam<int> kHangWatchMonitoringPeriodSeconds{
    &kHangReporting, "HangWatchMonitoringPeriodSeconds", 10};

BASE_FEATURE(kHangWatchMainThreadDump,
             "HangWatchMainThreadDump",
             base::FEATURE_DISABLED_BY_DEFAULT);

BASE_FEATURE(kHangWatchIOThreadDump,
             "HangWatchIOThreadDump",
             base::FEATURE_DISABLED_BY_DEFAULT);

BASE_FEATURE(kHangWatchThreadPoolDump,
             "HangWatchThreadPoolDump",
             base::FEATURE_DISABLED_BY_DEFAULT);

BASE_FEATURE(kHangWatchRendererThreadDump,
             "HangWatchRendererThreadDump",
             base::FEATURE_ENABLED_BY_DEFAULT);

BASE_FEATURE(kHangWatcherLongHangDetection,
             "HangWatcherLongHangDetection",
             base::FEATURE_DISABLED_BY_DEFAULT);

BASE_FEATURE(kHangWatcherLongHangKill,
             "HangWatcherLongHangKill",
             base::FEATURE_DISABLED_BY_DEFAULT);

const base::FeatureParam<int> kLongHangTimeoutSeconds{
    &kHangWatcherLongHangDetection, "LongHangTimeoutSeconds", 20};

BASE_FEATURE(kCobaltMetricsIntervalFeature,
             "CobaltMetricsInterval",
             base::FEATURE_DISABLED_BY_DEFAULT);

const base::FeatureParam<int> kCpuMetricsIntervalParam{
    &kCobaltMetricsIntervalFeature, "cpu-metrics-interval", 300};

const base::FeatureParam<int> kMemoryMetricsIntervalParam{
    &kCobaltMetricsIntervalFeature, "memory-metrics-interval", 300};

BASE_FEATURE(kCobaltVirtualAddressSpaceMetrics,
             "CobaltVirtualAddressSpaceMetrics",
             base::FEATURE_ENABLED_BY_DEFAULT);

const base::FeatureParam<double> kVirtualAddressSpaceSampleProbabilityParam{
    &kCobaltVirtualAddressSpaceMetrics, "sample_probability", 0.01};

BASE_FEATURE(kCobaltMemoryAttributionManager,
             "CobaltMemoryAttributionManager",
             base::FEATURE_DISABLED_BY_DEFAULT);

const base::FeatureParam<int> kCobaltMemoryAttributionReportIntervalParam{
    &kCobaltMemoryAttributionManager, "report-interval", 600};

// Enables custom memory buffer size for in-memory updates.
BASE_FEATURE(kInMemoryUpdatesMemoryBuffer,
             "InMemoryUpdatesMemoryBuffer",
             base::FEATURE_DISABLED_BY_DEFAULT);

const base::FeatureParam<int> kInMemoryUpdatesMemoryBufferParam{
    &kInMemoryUpdatesMemoryBuffer, "memory_buffer_bytes", 35 * 1024 * 1024};

BASE_FEATURE(kDisableSplashScreen,
             "DisableSplashScreen",
             base::FEATURE_DISABLED_BY_DEFAULT);

#if BUILDFLAG(IS_IOS_TVOS)
BASE_FEATURE(kForceVideoSplashScreen,
             "ForceVideoSplashScreen",
             base::FEATURE_ENABLED_BY_DEFAULT);
#else   // BUILDFLAG(IS_IOS_TVOS)
BASE_FEATURE(kForceVideoSplashScreen,
             "ForceVideoSplashScreen",
             base::FEATURE_DISABLED_BY_DEFAULT);
#endif  // BUILDFLAG(IS_IOS_TVOS)

BASE_FEATURE(kHideMainPageDuringVideoSplashScreen,
             "HideMainPageDuringVideoSplashScreen",
             base::FEATURE_ENABLED_BY_DEFAULT);

BASE_FEATURE(kEnableCachedSplashFile,
             "EnableCachedSplashFile",
             base::FEATURE_DISABLED_BY_DEFAULT);

BASE_FEATURE(kSplashScreenConfig,
             "SplashScreenConfig",
             base::FEATURE_DISABLED_BY_DEFAULT);

// Finch flattens params across features into one namespace, so param names are
// prefixed with the feature name (go/cobalt-finch-setup#naming-style-guide).
BASE_FEATURE_PARAM(base::TimeDelta,
                   kSplashScreenTimeoutParam,
                   &kSplashScreenConfig,
                   "SplashScreenConfig_timeout",
                   base::Milliseconds(1500));

#if !BUILDFLAG(COBALT_IS_RELEASE_BUILD)
BASE_FEATURE_PARAM(std::string,
                   kSplashScreenUrlParam,
                   &kSplashScreenConfig,
                   "SplashScreenConfig_url",
                   "");
#endif  // !BUILDFLAG(COBALT_IS_RELEASE_BUILD)

#if BUILDFLAG(IS_ANDROID)
BASE_FEATURE(kEnablePictureInPicture,
             "PictureInPicture",
             base::FEATURE_ENABLED_BY_DEFAULT);
#else   // BUILDFLAG(IS_ANDROID)
BASE_FEATURE(kEnablePictureInPicture,
             "PictureInPicture",
             base::FEATURE_DISABLED_BY_DEFAULT);
#endif  // BUILDFLAG(IS_ANDROID)

BASE_FEATURE(kCobaltNativeMemoryAblation,
             "CobaltNativeMemoryAblation",
             base::FEATURE_DISABLED_BY_DEFAULT);

const base::FeatureParam<int> kMemoryAblationSizeMBParam{
    &kCobaltNativeMemoryAblation, "ablation_size_mb", 0};

const base::FeatureParam<base::TimeDelta> kMemoryAblationDelayParam{
    &kCobaltNativeMemoryAblation, "ablation_delay", base::Seconds(0)};

BASE_FEATURE(kCobaltGpuMemoryAblation,
             "CobaltGpuMemoryAblation",
             base::FEATURE_DISABLED_BY_DEFAULT);

const base::FeatureParam<int> kGpuMemoryAblationSizeMBParam{
    &kCobaltGpuMemoryAblation, "CobaltGpuMemoryAblation_ablation_size_mb", 0};

const base::FeatureParam<base::TimeDelta> kGpuMemoryAblationDelayParam{
    &kCobaltGpuMemoryAblation, "CobaltGpuMemoryAblation_ablation_delay",
    base::Seconds(0)};

BASE_FEATURE(kEnableCobaltMemoryPressureEvaluator,
             "EnableCobaltMemoryPressureEvaluator",
             base::FEATURE_DISABLED_BY_DEFAULT);

const base::FeatureParam<double> kCobaltMemoryPressureModerateFractionParam{
    &kEnableCobaltMemoryPressureEvaluator, "moderate_fraction", 0.85};

const base::FeatureParam<double> kCobaltMemoryPressureCriticalFractionParam{
    &kEnableCobaltMemoryPressureEvaluator, "critical_fraction", 0.95};

const base::FeatureParam<int> kCobaltMemoryPressureBudgetMBParam{
    &kEnableCobaltMemoryPressureEvaluator, "budget_mb", 0};

const base::FeatureParam<int> kCobaltMemoryPressurePollIntervalSecondsParam{
    &kEnableCobaltMemoryPressureEvaluator, "poll_interval_seconds", 10};

BASE_FEATURE(kCobaltPlatformServicesOffUiThread,
             "CobaltPlatformServicesOffUiThread",
             base::FEATURE_DISABLED_BY_DEFAULT);

BASE_FEATURE(kCobaltFreezeOnBackground,
             "CobaltFreezeOnBackground",
             base::FEATURE_DISABLED_BY_DEFAULT);

// Finch flattens params across features into one namespace, so the param name
// is prefixed with the feature name (go/cobalt-finch-setup#naming-style-guide).
const base::FeatureParam<int> kCobaltFreezeOnBackgroundDelayMs{
    &kCobaltFreezeOnBackground, "CobaltFreezeOnBackground_delay_ms", 0};

BASE_FEATURE(kCobaltFlushStorageOnFreeze,
             "CobaltFlushStorageOnFreeze",
             base::FEATURE_ENABLED_BY_DEFAULT);

#if BUILDFLAG(IS_ANDROID)
BASE_FEATURE(kCobaltProcessStateSummary,
             "CobaltProcessStateSummary",
             base::FEATURE_ENABLED_BY_DEFAULT);

BASE_FEATURE_PARAM(base::TimeDelta,
                   kProcessStateSummaryMinFlushIntervalParam,
                   &kCobaltProcessStateSummary,
                   "min_flush_interval",
                   base::Seconds(15));

BASE_FEATURE(kCobaltDelayMediaSessionDeactivation,
             "CobaltDelayMediaSessionDeactivation",
             base::FEATURE_ENABLED_BY_DEFAULT);

// Finch flattens params across features into one namespace, so the param name
// is prefixed with the feature name (go/cobalt-finch-setup#naming-style-guide).
BASE_FEATURE_PARAM(int,
                   kCobaltMediaSessionDeactivationDelayMs,
                   &kCobaltDelayMediaSessionDeactivation,
                   "CobaltDelayMediaSessionDeactivation_delay_ms",
                   3000);

BASE_FEATURE(kCobaltDeduplicateMediaSessionUpdates,
             "CobaltDeduplicateMediaSessionUpdates",
             base::FEATURE_DISABLED_BY_DEFAULT);

BASE_FEATURE_PARAM(int,
                   kCobaltMediaSessionPositionToleranceMs,
                   &kCobaltDeduplicateMediaSessionUpdates,
                   "CobaltDeduplicateMediaSessionUpdates_position_tolerance_ms",
                   1000);
#endif  // BUILDFLAG(IS_ANDROID)

BASE_FEATURE(kCobaltStabilityMetricsDeduplication,
             "CobaltStabilityMetricsDeduplication",
             base::FEATURE_ENABLED_BY_DEFAULT);

BASE_FEATURE(kCobaltFlushHttpServerPropertiesOnPause,
             "CobaltFlushHttpServerPropertiesOnPause",
             base::FEATURE_ENABLED_BY_DEFAULT);

BASE_FEATURE(kCobaltHttpCacheQuota,
             "CobaltHttpCacheQuota",
             base::FEATURE_DISABLED_BY_DEFAULT);

#if BUILDFLAG(IS_ANDROID)
constexpr int kDefaultMaxHttpCacheSizeBytes = 12582912;  // 12 MiB
#else
constexpr int kDefaultMaxHttpCacheSizeBytes = 9437184;  // 9 MiB
#endif

BASE_FEATURE_PARAM(int,
                   kCobaltMaxHttpCacheSizeBytes,
                   &kCobaltHttpCacheQuota,
                   "cobalt_http_cache_size_bytes",
                   kDefaultMaxHttpCacheSizeBytes);

BASE_FEATURE(kCobaltCodeCacheOptimization,
             "CobaltCodeCacheOptimization",
             base::FEATURE_DISABLED_BY_DEFAULT);

// Finch flattens params across features into one namespace, so param names are
// prefixed with the feature name (go/cobalt-finch-setup#naming-style-guide).
BASE_FEATURE_PARAM(int,
                   kCobaltGeneratedCodeCacheSizeBytes,
                   &kCobaltCodeCacheOptimization,
                   "CobaltCodeCacheOptimization_size_bytes",
                   10485760);

BASE_FEATURE_PARAM(bool,
                   kCobaltV8CodeCacheBypassHeatCheck,
                   &kCobaltCodeCacheOptimization,
                   "CobaltCodeCacheOptimization_bypass_heat_check",
                   true);

BASE_FEATURE(kCobaltDeferAfterStartupTasks,
             "CobaltDeferAfterStartupTasks",
             base::FEATURE_DISABLED_BY_DEFAULT);

BASE_FEATURE_PARAM(base::TimeDelta,
                   kCobaltDeferAfterStartupTasksFailsafeDelay,
                   &kCobaltDeferAfterStartupTasks,
                   "CobaltDeferAfterStartupTasks_failsafe_delay",
                   base::Milliseconds(8500));

BASE_FEATURE(kCobaltStabilityPmaPeriodicFlush,
             "CobaltStabilityPmaPeriodicFlush",
             base::FEATURE_DISABLED_BY_DEFAULT);

// Finch flattens params across features into one namespace, so param names are
// prefixed with the feature name (go/cobalt-finch-setup#naming-style-guide).
BASE_FEATURE_PARAM(int,
                   kCobaltStabilityPmaInitialFlushDelaySec,
                   &kCobaltStabilityPmaPeriodicFlush,
                   "CobaltStabilityPmaPeriodicFlush_initial_flush_delay_sec",
                   0);

BASE_FEATURE_PARAM(int,
                   kCobaltStabilityPmaFlushIntervalSec,
                   &kCobaltStabilityPmaPeriodicFlush,
                   "CobaltStabilityPmaPeriodicFlush_flush_interval_sec",
                   0);

#if BUILDFLAG(IS_STARBOARD)
BASE_FEATURE(kCobaltLegacyRollbackRecord,
             "CobaltLegacyRollbackRecord",
             base::FEATURE_ENABLED_BY_DEFAULT);

BASE_FEATURE(kCobaltSunsetLegacyRollbackRecord,
             "CobaltSunsetLegacyRollbackRecord",
             base::FEATURE_DISABLED_BY_DEFAULT);

// Finch flattens params across features into one namespace, so param names are
// prefixed with the feature name.
BASE_FEATURE_PARAM(std::string,
                   kCobaltRollbackExtraNamespaces,
                   &kCobaltLegacyRollbackRecord,
                   "CobaltLegacyRollbackRecord_extra_namespaces",
                   "");

BASE_FEATURE_PARAM(std::string,
                   kCobaltRollbackExtraKeySuffixes,
                   &kCobaltLegacyRollbackRecord,
                   "CobaltLegacyRollbackRecord_extra_key_suffixes",
                   "");
#endif  // BUILDFLAG(IS_STARBOARD)

}  // namespace features
}  // namespace cobalt
