// Copyright 2022 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "base/features.h"

#include <atomic>

#include "base/debug/stack_trace.h"
#include "base/files/file_path.h"
#include "base/synchronization/lock.h"
#include "base/task/sequence_manager/sequence_manager_impl.h"
#include "base/task/thread_pool/job_task_source.h"
#include "base/threading/platform_thread.h"
#include "build/blink_buildflags.h"
#include "build/build_config.h"
#include "build/buildflag.h"

#if BUILDFLAG(IS_LINUX) || BUILDFLAG(IS_CHROMEOS) || BUILDFLAG(IS_ANDROID)
#include "base/message_loop/message_pump_epoll.h"
#endif

#if BUILDFLAG(IS_APPLE)
#include "base/files/file.h"
#include "base/message_loop/message_pump_apple.h"
#include "base/synchronization/condition_variable.h"

#if !BUILDFLAG(IS_IOS) || !BUILDFLAG(USE_BLINK)
#include "base/message_loop/message_pump_kqueue.h"
#endif

#endif

#if BUILDFLAG(IS_ANDROID)
#include "base/android/input_hint_checker.h"
#endif

#if BUILDFLAG(IS_WIN)
#include "base/task/sequence_manager/thread_controller_power_monitor.h"
#endif


namespace base::features {

namespace {

// An atomic is used because this can be queried racily by a thread checking if
// an optimization is enabled and a thread initializing this from the
// FeatureList. All operations use std::memory_order_relaxed because there are
// no dependent memory operations.
std::atomic_bool g_is_reduce_ppms_enabled{false};

}  // namespace

// Alphabetical:

#if BUILDFLAG(IS_COBALT)
BASE_FEATURE(kCobaltEnableModerateMemoryPressure,
             "CobaltEnableModerateMemoryPressure",
             FEATURE_DISABLED_BY_DEFAULT);

BASE_FEATURE(kCobaltDiscardableSingleMapping,
             "CobaltDiscardableSingleMapping",
             FEATURE_DISABLED_BY_DEFAULT);

BASE_FEATURE(kCobaltDiscardableModeratePressureLimit,
             "CobaltDiscardableModeratePressureLimit",
             FEATURE_DISABLED_BY_DEFAULT);

BASE_FEATURE_PARAM(double,
                   kCobaltDiscardableModeratePressureLimitFraction,
                   &kCobaltDiscardableModeratePressureLimit,
                   "moderate_limit_fraction",
                   0.25);

BASE_FEATURE(kCobaltMemoryPressureCooldown,
             "CobaltMemoryPressureCooldown",
             FEATURE_DISABLED_BY_DEFAULT);

BASE_FEATURE_PARAM(int,
                   kCobaltMemoryPressureCooldownSeconds,
                   &kCobaltMemoryPressureCooldown,
                   "cooldown-seconds",
                   60);

// When enabled, image transfer cache entries bypass serialization and transfer
// images directly to the GPU service thread in-process.
// Disabled by default on Android and tvOS, enabled by default on other
// platforms.
BASE_FEATURE(kCobaltInProcessImageTransferCache,
             "CobaltInProcessImageTransferCache",
#if BUILDFLAG(IS_ANDROID) || BUILDFLAG(IS_IOS_TVOS)
             FEATURE_DISABLED_BY_DEFAULT);
#else   // BUILDFLAG(IS_ANDROID) || BUILDFLAG(IS_IOS_TVOS)
             FEATURE_ENABLED_BY_DEFAULT);
#endif  // BUILDFLAG(IS_ANDROID) || BUILDFLAG(IS_IOS_TVOS)

BASE_FEATURE(kCobaltCCImageCacheLimitItems,
             "CobaltCCImageCacheLimitItems",
             FEATURE_DISABLED_BY_DEFAULT);

BASE_FEATURE_PARAM(int,
                   kCobaltCCImageCacheLimitItemsCount,
                   &kCobaltCCImageCacheLimitItems,
                   "cc_image_cache_limit_items",
                   0);

// Negative value means no byte limit is applied.
BASE_FEATURE_PARAM(int,
                   kCobaltCCImageCacheLimitItemsMbs,
                   &kCobaltCCImageCacheLimitItems,
                   "cc_image_cache_limit_mbs",
                   -1);

BASE_FEATURE(kCobaltForceGpuMemAvailable,
             "CobaltForceGpuMemAvailable",
             FEATURE_DISABLED_BY_DEFAULT);

BASE_FEATURE_PARAM(int,
                   kCobaltForceGpuMemAvailableMb,
                   &kCobaltForceGpuMemAvailable,
                   "force_gpu_mem_available_mb",
                   64);

// Enabled by default on 3P/Starboard platforms so that they use a 32 MB GPU
// discardable cache limit instead of the upstream desktop default of 192 MB
// (256 MB with 4 GB+ of RAM). Disabled by default on Android, where Cobalt runs
// in low-end device mode and upstream already uses 1 MB. The parameter resizes
// the cache via Finch without requiring a binary change; disabling the feature
// falls back to the upstream per-platform defaults.
//
// The default used to be 1 MB, which is too small for the GPU-side copies of
// decoded thumbnails (the transfer cache shares this limit): they were evicted
// and re-uploaded inside row-to-row navigation frames, lowering R2R FPS on the
// RDK reference device. There, 20 MB and below still lowered it, 24 MB was
// borderline and 32 MB matched the uncapped cache, while every limit from 16 MB
// up used about the same memory.
BASE_FEATURE(kCobaltGpuDiscardableCacheLimit,
             "CobaltGpuDiscardableCacheLimit",
#if BUILDFLAG(IS_ANDROID)
             FEATURE_DISABLED_BY_DEFAULT);
#else   // BUILDFLAG(IS_ANDROID)
             FEATURE_ENABLED_BY_DEFAULT);
#endif  // BUILDFLAG(IS_ANDROID)

BASE_FEATURE_PARAM(int,
                   kCobaltGpuDiscardableCacheLimitMb,
                   &kCobaltGpuDiscardableCacheLimit,
                   "CobaltGpuDiscardableCacheLimit_mb",
                   32);

BASE_FEATURE(kCobaltV8MaxOldSpaceSize,
             "CobaltV8MaxOldSpaceSize",
             FEATURE_DISABLED_BY_DEFAULT);

BASE_FEATURE_PARAM(int,
                   kCobaltV8MaxOldSpaceSizeMb,
                   &kCobaltV8MaxOldSpaceSize,
                   "max_old_space_size_mb",
                   512);

BASE_FEATURE(kCobaltV8InitialOldSpaceSize,
             "CobaltV8InitialOldSpaceSize",
             FEATURE_DISABLED_BY_DEFAULT);

BASE_FEATURE_PARAM(int,
                   kCobaltV8InitialOldSpaceSizeMb,
                   &kCobaltV8InitialOldSpaceSize,
                   "initial_old_space_size_mb",
#if BUILDFLAG(IS_ANDROID)
                   64);
#else
                   16);
#endif

BASE_FEATURE(kCobaltV8HeapGrowingPercent,
             "CobaltV8HeapGrowingPercent",
             FEATURE_DISABLED_BY_DEFAULT);

BASE_FEATURE_PARAM(int,
                   kCobaltV8HeapGrowingPercentValue,
                   &kCobaltV8HeapGrowingPercent,
                   "heap_growing_percent",
                   0);

// Enabled by default on Android to preserve existing production behavior, and
// disabled by default on 3P (non-Android) platforms to avoid V8 MemorySaverMode
// clamping the young generation semi-space to 1 MB and stalling UI navigation.
BASE_FEATURE(kCobaltV8OptimizeForSize,
             "CobaltV8OptimizeForSize",
#if BUILDFLAG(IS_ANDROID)
             FEATURE_ENABLED_BY_DEFAULT);
#else
             FEATURE_DISABLED_BY_DEFAULT);
#endif

BASE_FEATURE(kCobaltV8FlushCodeOnCriticalMemoryPressure,
             "CobaltV8FlushCodeOnCriticalMemoryPressure",
             FEATURE_DISABLED_BY_DEFAULT);

// Enabled by default, except on Android where the upstream Chromium defaults
// are kept until a dedicated experiment has been run there. The memory and
// performance tradeoff of collapsing the skewport was only validated on TV
// form factors, so Android needs its own data before flipping.
BASE_FEATURE(kCobaltSkewportTargetTime,
             "CobaltSkewportTargetTime",
#if BUILDFLAG(IS_ANDROID)
             FEATURE_DISABLED_BY_DEFAULT);
#else
             FEATURE_ENABLED_BY_DEFAULT);
#endif

BASE_FEATURE_PARAM(double,
                   kCobaltSkewportTargetTimeInSeconds,
                   &kCobaltSkewportTargetTime,
                   "skewport_target_time_in_seconds",
                   0.0);

BASE_FEATURE_PARAM(double,
                   kCobaltGpuRasterizationSkewportTargetTimeInSeconds,
                   &kCobaltSkewportTargetTime,
                   "gpu_rasterization_skewport_target_time_in_seconds",
                   0.0);

// Enabled by default so that all Cobalt platforms disable prepaint raster.
// Setting the parameter to a non-zero percentage (e.g. 50 or 67) restores a
// prepaint budget via Finch without requiring a binary change; disabling the
// feature falls back to the upstream per-platform defaults.
BASE_FEATURE(kCobaltMaxMemoryForPrepaint,
             "CobaltMaxMemoryForPrepaint",
             FEATURE_ENABLED_BY_DEFAULT);

BASE_FEATURE_PARAM(int,
                   kCobaltMaxMemoryForPrepaintPercentage,
                   &kCobaltMaxMemoryForPrepaint,
                   "max_memory_for_prepaint_percentage",
                   0);

BASE_FEATURE(kCobaltStorageCleanup,
             "CobaltStorageCleanup",
             FEATURE_DISABLED_BY_DEFAULT);

BASE_FEATURE(kCobaltSkipCookieUpdateAccess,
             "CobaltSkipCookieUpdateAccess",
             FEATURE_DISABLED_BY_DEFAULT);

BASE_FEATURE(kCobaltLocalStorageReuseLogsAndSkipEmptyCommits,
             "CobaltLocalStorageReuseLogsAndSkipEmptyCommits",
             FEATURE_DISABLED_BY_DEFAULT);

BASE_FEATURE(kCobaltAnimationTileLookahead,
             "CobaltAnimationTileLookahead",
#if BUILDFLAG(IS_ANDROID)
             FEATURE_DISABLED_BY_DEFAULT);
#else
             FEATURE_ENABLED_BY_DEFAULT);
#endif

BASE_FEATURE_PARAM(double,
                   kCobaltAnimationTileLookaheadMaxViewportFraction,
                   &kCobaltAnimationTileLookahead,
                   "max_viewport_fraction",
                   0.4);

#if BUILDFLAG(IS_ANDROID)
BASE_FEATURE(kCobaltAndroidDisplayCriticalInProcessRenderer,
             "CobaltAndroidDisplayCriticalInProcessRenderer",
             FEATURE_DISABLED_BY_DEFAULT);
#endif  // BUILDFLAG(IS_ANDROID)

#if BUILDFLAG(IS_STARBOARD)
BASE_FEATURE(kCobaltReduceStarboardThreadStackSize,
             "CobaltReduceStarboardThreadStackSize",
             FEATURE_DISABLED_BY_DEFAULT);
#endif  // BUILDFLAG(IS_STARBOARD)

BASE_FEATURE(kCobaltDecodedImageWorkingSetBudget,
             "CobaltDecodedImageWorkingSetBudget",
             FEATURE_DISABLED_BY_DEFAULT);
BASE_FEATURE_PARAM(int,
                   kCobaltDecodedImageWorkingSetBudgetMb,
                   &kCobaltDecodedImageWorkingSetBudget,
                   "mb",
                   16);
#endif  // BUILDFLAG(IS_COBALT)

// Controls caching within BASE_FEATURE_PARAM(). This is feature-controlled
// so that ScopedFeatureList can disable it to turn off caching.
BASE_FEATURE(kFeatureParamWithCache, FEATURE_ENABLED_BY_DEFAULT);

// Whether a fast implementation of FilePath::IsParent is used. This feature
// exists to ensure that the fast implementation can be disabled quickly if
// issues are found with it.
BASE_FEATURE(kFastFilePathIsParent, FEATURE_ENABLED_BY_DEFAULT);

// Use non default low memory device threshold.
// Value should be given via |LowMemoryDeviceThresholdMB|.
#if BUILDFLAG(IS_ANDROID)
// LINT.IfChange
#define LOW_MEMORY_DEVICE_THRESHOLD_MB 1024
// LINT.ThenChange(//base/android/java/src/org/chromium/base/SysUtils.java)
#elif BUILDFLAG(IS_IOS)
// For M99, 45% of devices have 2GB of RAM, and 55% have more.
#define LOW_MEMORY_DEVICE_THRESHOLD_MB 1024
#else
// Updated Desktop default threshold to match the Android 2021 definition.
#define LOW_MEMORY_DEVICE_THRESHOLD_MB 2048
#endif
BASE_FEATURE(kLowEndMemoryExperiment, FEATURE_DISABLED_BY_DEFAULT);
BASE_FEATURE_PARAM(int,
                   kLowMemoryDeviceThresholdMB,
                   &kLowEndMemoryExperiment,
                   LOW_MEMORY_DEVICE_THRESHOLD_MB);

// Controls whether lock acquisition times are recorded and reported by a
// given thread.
BASE_FEATURE(kRecordLockAcquisitionTime, FEATURE_ENABLED_BY_DEFAULT);
BASE_FEATURE_PARAM(std::string,
                   kRecordLockAcquisitionTimeAllowedThreads,
                   &kRecordLockAcquisitionTime,
                   "RecordLockAcquisitionTimeAllowedThreads",
                   "CrBrowserMain,CrRendererMain");

BASE_FEATURE(kReducePPMs, FEATURE_ENABLED_BY_DEFAULT);

// Apply base::ScopedBestEffortExecutionFence to registered task queues as well
// as the thread pool.
BASE_FEATURE(kScopedBestEffortExecutionFenceForTaskQueue,
             base::FEATURE_DISABLED_BY_DEFAULT);

// Use simdutf for base::Base64Encode() and base::Base64EncodeAppend().
BASE_FEATURE(kSimdutfBase64Encode, base::FEATURE_DISABLED_BY_DEFAULT);

// Whether to restrict the max gap between the frame pointer and the stack end
// for stack scanning. If the gap is beyond the given gap threshold, the stack
// end is treated as unreliable. Stack scanning stops when that happens.
// This feature is only in effect when BUILDFLAG(CAN_UNWIND_WITH_FRAME_POINTERS)
// is on and `TraceStackFramePointers` would run stack scanning. Default gap
// threshold is an absurdly large 100MB.
// The feature is enabled by default on ChromeOS where crashes caused by
// unreliable stack end are found. See https://crbug.com/402542102
BASE_FEATURE(kStackScanMaxFramePointerToStackEndGap,
#if BUILDFLAG(IS_CHROMEOS)
             FEATURE_ENABLED_BY_DEFAULT
#else
             FEATURE_DISABLED_BY_DEFAULT
#endif
);
BASE_FEATURE_PARAM(int,
                   kStackScanMaxFramePointerToStackEndGapThresholdMB,
                   &kStackScanMaxFramePointerToStackEndGap,
                   "StackScanMaxFramePointerToStackEndGapThresholdMB",
                   100);

#if BUILDFLAG(IS_ANDROID) || BUILDFLAG(IS_CHROMEOS)
// Force to enable LowEndDeviceMode partially on Android 3Gb devices.
// (see PartialLowEndModeOnMidRangeDevices below)
BASE_FEATURE(kPartialLowEndModeOn3GbDevices, FEATURE_DISABLED_BY_DEFAULT);

// Used to enable LowEndDeviceMode partially on Android and ChromeOS mid-range
// devices. Such devices aren't considered low-end, but we'd like experiment
// with a subset of low-end features to see if we get a good memory vs.
// performance tradeoff.
//
// TODO(crbug.com/40264947): |#if| out 32-bit before launching or going to
// high Stable %, because we will enable the feature only for <8GB 64-bit
// devices, where we didn't ship yet. However, we first need a larger
// population to collect data.
BASE_FEATURE(kPartialLowEndModeOnMidRangeDevices,
#if BUILDFLAG(IS_ANDROID)
             FEATURE_ENABLED_BY_DEFAULT);
#elif BUILDFLAG(IS_CHROMEOS)
             FEATURE_DISABLED_BY_DEFAULT);
#endif

#endif  // BUILDFLAG(IS_ANDROID) || BUILDFLAG(IS_CHROMEOS)

#if BUILDFLAG(IS_ANDROID)
// Enable not perceptible binding without cpu priority boosting.
BASE_FEATURE(kBackgroundNotPerceptibleBinding, FEATURE_ENABLED_BY_DEFAULT);

// If enabled, post registering PowerMonitor broadcast receiver to a background
// thread,
BASE_FEATURE(kPostPowerMonitorBroadcastReceiverInitToBackground,
             FEATURE_ENABLED_BY_DEFAULT);
// If enabled, getMyMemoryState IPC will be posted to background.
BASE_FEATURE(kPostGetMyMemoryStateToBackground, FEATURE_ENABLED_BY_DEFAULT);

// Use a single connection and rebindService() to manage the binding to a child
// process service.
BASE_FEATURE(kRebindingChildServiceConnectionController,
             FEATURE_DISABLED_BY_DEFAULT);

// Use a batch API to rebind service connections.
BASE_FEATURE(kRebindServiceBatchApi, FEATURE_DISABLED_BY_DEFAULT);

// Use shared service connection to rebind a service binding to update the LRU
// in the ProcessList of OomAdjuster.
BASE_FEATURE(kUseSharedRebindServiceConnection, FEATURE_ENABLED_BY_DEFAULT);

// Kill switch for Android VirtualKeyboard API geometry and inset fixes.
BASE_FEATURE(kVirtualKeyboardGeometryAndInsetFixes, FEATURE_ENABLED_BY_DEFAULT);

// Use madvise MADV_WILLNEED to prefetch the native library. This replaces the
// default mechanism of pre-reading the memory from a forked process.
BASE_FEATURE(kLibraryPrefetcherMadvise, FEATURE_DISABLED_BY_DEFAULT);

// If enabled, only the ordered text section will be prefetched.
BASE_FEATURE(kLibraryPrefetcherOnlyOrderedText, FEATURE_DISABLED_BY_DEFAULT);

// When enabled, after start up the thread pool in PostTask.java will be
// shutdown after pre-native to stop consuming resources.
BASE_FEATURE(kShutdownPreNativeThreadPoolAfterStartup,
             FEATURE_DISABLED_BY_DEFAULT);

// If > 0, split the madvise range into chunks of this many bytes, rounded up to
// a page size. The default of 1 therefore rounds to a whole page.
BASE_FEATURE_PARAM(size_t,
                   kLibraryPrefetcherMadviseLength,
                   &kLibraryPrefetcherMadvise,
                   "length",
                   1);

// Whether to fall back to the fork-and-read method if madvise is not supported.
// Does not trigger fork-and-read if madvise failed during the actual prefetch.
BASE_FEATURE_PARAM(bool,
                   kLibraryPrefetcherMadviseFallback,
                   &kLibraryPrefetcherMadvise,
                   "fallback",
                   true);
#endif  // BUILDFLAG(IS_ANDROID)

// When enabled, GetTerminationStatus() returns
// TERMINATION_STATUS_EVICTED_FOR_MEMORY for processes terminated due to commit
// failures. Otherwise, it returns TERMINATION_STATUS_OOM.
BASE_FEATURE(kUseTerminationStatusMemoryExhaustion, FEATURE_ENABLED_BY_DEFAULT);

#if BUILDFLAG(IS_WIN)
// When enabled, use ABOVE_NORMAL_PRIORITY_CLASS for Priority::kUserBlocking on
// Windows.
BASE_FEATURE(kUserBlockingAboveNormalPriority, FEATURE_DISABLED_BY_DEFAULT);

// When enabled, retries CreateFileMapping on a commit limit failure (OOM).
// If retrying fails, the function returns failure as usual and reports the
// last error code.
BASE_FEATURE(kRetryCreateFileMappingOnCommitLimit, FEATURE_DISABLED_BY_DEFAULT);


// Prevents base::DeletePathRecursively on Windows from traversing NTFS reparse
// points (such as directory junctions). This protects against TOCTOU
// vulnerabilities and prevents deleting files outside the target directory.
BASE_FEATURE(kPreventReparsePointTraversal, FEATURE_ENABLED_BY_DEFAULT);
#endif  // BUILDFLAG(IS_WIN)

#if BUILDFLAG(IS_POSIX)
// If enabled, threads acquiring a base::Lock will try to acquire it in user
// space. The `kSpinCount` parameter represents the maximum number of pause
// instructions (yields) that will be executed with an exponential backoff
// before blocking in the kernel.
BASE_FEATURE(kBaseLockTrySpin, FEATURE_DISABLED_BY_DEFAULT);
#if defined(ARCH_CPU_X86_FAMILY)
BASE_FEATURE_PARAM(int, kSpinCountX86, &kBaseLockTrySpin, "spin_count_x86", 0);
#elif defined(ARCH_CPU_ARM_FAMILY)
BASE_FEATURE_PARAM(int, kSpinCountArm, &kBaseLockTrySpin, "spin_count_arm", 0);
#endif  // defined(ARCH_CPU_X86_FAMILY)
#endif  // BUILDFLAG(IS_POSIX)

bool IsReducePPMsEnabled() {
  return g_is_reduce_ppms_enabled.load(std::memory_order_relaxed);
}

void Init() {
  g_is_reduce_ppms_enabled.store(FeatureList::IsEnabled(kReducePPMs),
                                 std::memory_order_relaxed);
#if BUILDFLAG(IS_POSIX)
  base::Lock::InitializeFeatures();
#endif  // BUILDFLAG(IS_POSIX)

  sequence_manager::internal::SequenceManagerImpl::InitializeFeatures();
  sequence_manager::internal::ThreadController::InitializeFeatures();
  base::internal::JobTaskSource::InitializeFeatures();

  debug::StackTrace::InitializeFeatures();
  FilePath::InitializeFeatures();

#if BUILDFLAG(IS_LINUX) || BUILDFLAG(IS_CHROMEOS) || BUILDFLAG(IS_ANDROID)
  MessagePumpEpoll::InitializeFeatures();
#endif

#if BUILDFLAG(IS_APPLE) || BUILDFLAG(IS_CHROMEOS)
  PlatformThread::InitializeFeatures();
#endif

#if BUILDFLAG(IS_APPLE)
  MessagePumpCFRunLoopBase::InitializeFeatures();

// Kqueue is not used for ios blink.
#if !BUILDFLAG(IS_IOS) || !BUILDFLAG(USE_BLINK)
  MessagePumpKqueue::InitializeFeatures();
#endif

#endif

#if BUILDFLAG(IS_ANDROID)
  android::InputHintChecker::InitializeFeatures();
#endif

#if BUILDFLAG(IS_WIN)
  sequence_manager::internal::ThreadControllerPowerMonitor::
      InitializeFeatures();
#endif
}

}  // namespace base::features
