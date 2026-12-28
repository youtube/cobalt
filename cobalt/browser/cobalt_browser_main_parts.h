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
#include <vector>

#include "base/functional/callback.h"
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

#if BUILDFLAG(IS_ANDROID) || BUILDFLAG(IS_STARBOARD)
namespace memory {
#if BUILDFLAG(IS_ANDROID)
class AndroidOsSignalEvaluator;
#endif
#if BUILDFLAG(IS_STARBOARD)
class StarboardOsSignalEvaluator;
#endif
}  // namespace memory
#endif

class CobaltContentBrowserClient;
class CobaltMetricsServiceClient;
class CobaltMetricsServicesManagerClient;
class GlobalFeatures;

#if BUILDFLAG(IS_STARBOARD)
namespace migrate_storage_record {
class LegacyStorageWriter;
struct ReconcileResult;
}  // namespace migrate_storage_record
#endif  // BUILDFLAG(IS_STARBOARD)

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

// TODO(cobalt, b/383301493): we should consider moving any ATV-specific
// behaviors into an ATV implementation of BrowserMainParts. For example, see
// Chrome's ChromeBrowserMainPartsAndroid.
#if BUILDFLAG(IS_ANDROIDTV)
  void PostCreateThreads() override;
#endif  // BUILDFLAG(IS_ANDROIDTV)

#if BUILDFLAG(IS_LINUX)
  void PostCreateMainMessageLoop() override;
#endif  // BUILDFLAG(IS_LINUX)

  // Returns true while non-Android initial window creation is waiting for
  // startup storage migration or a subsequent unfreeze to finish.
  bool has_pending_initial_window() const;

  // Runs |callback| once deferred initial window creation completes (or is
  // canceled during shutdown), or immediately if no initial window is pending.
  void SetInitialWindowCreatedCallback(base::OnceClosure callback);

#if BUILDFLAG(IS_STARBOARD)
  // Flushes any pending rollback legacy storage write and invokes |callback|
  // once queued background storage record tasks finish.
  void FlushLegacyStorage(base::OnceClosure callback);
#endif  // BUILDFLAG(IS_STARBOARD)

 private:
  // Initializes, but doesn't start, UMA.
  void SetupMetrics();

  // Starts metrics recording.
  void StartMetricsRecording();

  // C25 Storage Migration
  void StartStorageMigration();
#if BUILDFLAG(IS_STARBOARD)
  void OnMigrationComplete(
      migrate_storage_record::ReconcileResult reconcile_result);
#else
  void OnMigrationComplete();
#endif  // BUILDFLAG(IS_STARBOARD)
  // Deletes the cached splash assets in Finch's crash safe mode.
  void MaybeClearCachedSplashFiles();
  void PostOrRunIfStorageMigrationFinished(base::OnceClosure task) override;
  void RunInitialWindowCreation();
  void FinishPendingInitialWindow();

 protected:
  void InitializeMessageLoopContext() override;
  // Creates the initial shell window / starts initial URL navigation on
  // non-Android platforms. Virtual for unit testing migration deferral.
  virtual void CreateInitialWindow();
  // Marks storage migration finished and executes any deferred startup task
  // without requiring a full BrowserContext.
  void MarkStorageMigrationFinishedForTesting();

 private:
  const raw_ptr<CobaltContentBrowserClient> browser_client_;
  base::SequenceCheckerImpl sequence_checker_;

  bool migration_finished_ GUARDED_BY_CONTEXT(sequence_checker_) = false;
  bool initial_window_pending_ GUARDED_BY_CONTEXT(sequence_checker_) = false;
  base::OnceClosure pending_task_ GUARDED_BY_CONTEXT(sequence_checker_);
  std::vector<base::OnceClosure> initial_window_created_callbacks_
      GUARDED_BY_CONTEXT(sequence_checker_);

#if BUILDFLAG(IS_STARBOARD) || BUILDFLAG(IS_ANDROID)
  std::unique_ptr<memory_pressure::MultiSourceMemoryPressureMonitor>
      memory_pressure_monitor_;
#endif
#if BUILDFLAG(IS_ANDROID)
  std::unique_ptr<memory::AndroidOsSignalEvaluator>
      android_os_signal_evaluator_;
#endif

#if BUILDFLAG(IS_STARBOARD)
  std::unique_ptr<memory::StarboardOsSignalEvaluator>
      starboard_os_signal_evaluator_;
  std::unique_ptr<migrate_storage_record::LegacyStorageWriter>
      legacy_storage_writer_ GUARDED_BY_CONTEXT(sequence_checker_);
#endif  // BUILDFLAG(IS_STARBOARD)

  base::WeakPtrFactory<CobaltBrowserMainParts> weak_ptr_factory_{this};
};

}  // namespace cobalt

#endif  // COBALT_BROWSER_COBALT_BROWSER_MAIN_PARTS_H_
