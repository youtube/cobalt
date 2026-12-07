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

#ifndef COBALT_BROWSER_COBALT_BROWSER_MAIN_PARTS_H_
#define COBALT_BROWSER_COBALT_BROWSER_MAIN_PARTS_H_

#include <memory>

#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/sequence_checker_impl.h"
#include "base/thread_annotations.h"
#include "build/build_config.h"
#include "build/buildflag.h"

// TODO(b/390021478): Remove this include when CobaltBrowserMainParts stops
// being a ShellBrowserMainParts.
#include "cobalt/shell/browser/shell_browser_main_parts.h"

#if BUILDFLAG(IS_STARBOARD)
#include <optional>

#include "base/time/time.h"
#include "starboard/extension/graphics.h"
#endif  // BUILDFLAG(IS_STARBOARD)

class PrefService;

namespace metrics {
class MetricsService;
}  // namespace metrics

namespace metrics_services_manager {
class MetricsServicesManager;
}  // namespace metrics_services_manager

#if BUILDFLAG(IS_STARBOARD) || BUILDFLAG(IS_ANDROID)
namespace memory_pressure {
class MultiSourceMemoryPressureMonitor;
}  // namespace memory_pressure
#endif

namespace base {
class FilePath;
}  // namespace base

namespace cobalt {

#if BUILDFLAG(IS_ANDROID)
namespace memory {
class AndroidOsSignalEvaluator;
}  // namespace memory
#endif

class CobaltContentBrowserClient;
class CobaltMetricsServiceClient;
class CobaltMetricsServicesManagerClient;
class GlobalFeatures;
class StabilityPmaFlushController;

// Cleans up legacy/orphaned cache directories ("Cache", "Code Cache",
// "ShaderCache", "GrShaderCache") under |user_data_dir| using
// disk_cache::CleanupDirectorySync() when
// |user_data_dir| is distinct from |cache_dir|.
void DeleteOrphanedUserDataCacheDirectories(const base::FilePath& user_data_dir,
                                            const base::FilePath& cache_dir);

// Cleans up legacy on-disk files and directories for Chromium storage
// subsystems that are disabled or kept in-memory on Cobalt ("SCT Auditing
// Pending Reports", "Trust Tokens", "Shared Dictionary", "Session Storage",
// "VideoDecodeStats", "shared_proto_db", "SharedStorage") under
// |user_data_dir|. Fast-paths with PathExists() so subsequent launches perform
// zero disk writes.
void DeleteUnusedChromiumStoragePaths(const base::FilePath& user_data_dir);

#if BUILDFLAG(IS_STARBOARD)
// The platform's minimum frame interval is the shortest time allowed between
// two frames. Returns the interval to throttle frames to, rounded to a whole
// number of |refresh_interval|s, or nullopt if no throttling is needed.
std::optional<base::TimeDelta> GetThrottledFrameInterval(
    const CobaltExtensionGraphicsApi* graphics_extension,
    base::TimeDelta refresh_interval);
#endif  // BUILDFLAG(IS_STARBOARD)

// TODO(b/390021478): When CobaltContentBrowserClient stops deriving from
// ShellContentBrowserClient, this should implement BrowserMainParts.
class CobaltBrowserMainParts : public content::ShellBrowserMainParts {
 public:
  explicit CobaltBrowserMainParts(
      const std::string& deep_link,
      bool is_visible,
      CobaltContentBrowserClient* browser_client = nullptr);

  CobaltBrowserMainParts(const CobaltBrowserMainParts&) = delete;
  CobaltBrowserMainParts& operator=(const CobaltBrowserMainParts&) = delete;

  ~CobaltBrowserMainParts() override;

  // ShellBrowserMainParts overrides.
  int PreEarlyInitialization() override;
  int PreCreateThreads() override;
  int PreMainMessageLoopRun() override;
  void PostMainMessageLoopRun() override;
  void PostDestroyThreads() override;

  // Requests an asynchronous stability PMA snapshot flush when
  // `kCobaltStabilityPmaPeriodicFlush` is active.
  void RequestStabilityPmaFlush();
  // Schedules a short-delay fallback stability PMA flush on exit, coalesced
  // with `PauseStabilityPmaFlushTimer()` / `RequestStabilityPmaFlush()`.
  void RequestExitStabilityPmaFlush();
  // Pauses/resumes the periodic stability PMA flush timer on blur/focus so
  // backgrounded sessions do not wake the UI thread unnecessarily.
  void PauseStabilityPmaFlushTimer();
  void ResumeStabilityPmaFlushTimer();

// TODO(cobalt, b/383301493): we should consider moving any ATV-specific
// behaviors into an ATV implementation of BrowserMainParts. For example, see
// Chrome's ChromeBrowserMainPartsAndroid.
#if BUILDFLAG(IS_ANDROIDTV)
  void PostCreateThreads() override;
#endif  // BUILDFLAG(IS_ANDROIDTV)

#if BUILDFLAG(IS_LINUX)
  void PostCreateMainMessageLoop() override;
#endif  // BUILDFLAG(IS_LINUX)

 private:
  // Initializes, but doesn't start, UMA.
  void SetupMetrics();

  // Starts metrics recording.
  void StartMetricsRecording();

  // C25 Storage Migration
  void StartStorageMigration();
  void OnMigrationComplete();
  // Deletes the cached splash assets in Finch's crash safe mode.
  void MaybeClearCachedSplashFiles();
  void PostOrRunIfStorageMigrationFinished(base::OnceClosure task) override;

 protected:
  void InitializeMessageLoopContext() override;

 private:
  const raw_ptr<CobaltContentBrowserClient> browser_client_;
  base::SequenceCheckerImpl sequence_checker_;

  bool migration_finished_ GUARDED_BY_CONTEXT(sequence_checker_) = false;
  base::OnceClosure pending_task_ GUARDED_BY_CONTEXT(sequence_checker_);

#if BUILDFLAG(IS_STARBOARD) || BUILDFLAG(IS_ANDROID)
  std::unique_ptr<memory_pressure::MultiSourceMemoryPressureMonitor>
      memory_pressure_monitor_;
#endif
#if BUILDFLAG(IS_ANDROID)
  std::unique_ptr<memory::AndroidOsSignalEvaluator>
      android_os_signal_evaluator_;
#endif

  std::unique_ptr<StabilityPmaFlushController> stability_pma_flush_controller_;
  base::WeakPtrFactory<CobaltBrowserMainParts> weak_ptr_factory_{this};
};

}  // namespace cobalt

#endif  // COBALT_BROWSER_COBALT_BROWSER_MAIN_PARTS_H_
