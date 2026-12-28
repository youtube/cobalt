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

#include "cobalt/browser/cobalt_browser_main_parts.h"

#include <memory>
#include <optional>

#include "base/base_paths.h"
#include "base/check.h"
#include "base/command_line.h"
#include "base/compiler_specific.h"
#include "base/feature_list.h"
#include "base/features.h"
#include "base/files/file_util.h"
#include "base/metrics/histogram_functions.h"
#include "base/metrics/persistent_histogram_allocator.h"
#include "base/no_destructor.h"
#include "base/path_service.h"
#include "base/run_loop.h"
#include "base/sequence_checker.h"
#include "base/strings/string_number_conversions.h"
#include "base/task/bind_post_task.h"
#include "base/task/thread_pool.h"
#include "base/trace_event/memory_dump_manager.h"
#include "build/build_config.h"
#include "build/buildflag.h"
#include "cobalt/browser/cobalt_content_browser_client.h"
#include "cobalt/browser/constants/cobalt_pref_names.h"
#include "cobalt/browser/experiments/experiment_config_manager.h"
#include "cobalt/browser/features.h"
#include "cobalt/browser/global_features.h"
#include "cobalt/browser/h5vcc_native_stability/native_stability_manager.h"
#include "cobalt/browser/memory_ablation.h"
#include "cobalt/browser/metrics/cobalt_detailed_metrics_delegate.h"
#include "cobalt/browser/metrics/cobalt_metrics_service_client.h"
#include "cobalt/browser/metrics/cobalt_metrics_services_manager_client.h"
#include "cobalt/browser/metrics/cobalt_stability_metrics_helper.h"
#include "cobalt/browser/metrics/cobalt_storage_metrics_helper.h"
#include "cobalt/browser/switches.h"
#include "cobalt/memory/cobalt_memory_attribution_manager.h"
#include "cobalt/shell/browser/h5vcc_scheme_url_loader_factory.h"
#include "cobalt/shell/browser/migrate_storage_record/migration_manager.h"
#include "cobalt/shell/browser/shell.h"
#include "cobalt/shell/browser/shell_content_browser_client.h"
#include "cobalt/shell/browser/shell_platform_delegate.h"
#include "cobalt/shell/browser/splash_cache.h"
#include "cobalt/shell/common/shell_paths.h"
#include "components/metrics/metrics_provider.h"
#include "components/metrics/metrics_service.h"
#include "components/metrics/persistent_histograms.h"
#include "components/metrics/persistent_system_profile.h"
#include "components/metrics_services_manager/metrics_services_manager.h"
#include "components/prefs/pref_service.h"
#include "components/services/storage/public/cpp/constants.h"
#include "content/public/browser/browser_thread.h"
#include "content/public/browser/resource_coordinator_service.h"
#include "content/public/common/result_codes.h"
#include "net/disk_cache/cache_util.h"
#include "sql/database.h"

#if BUILDFLAG(IS_ANDROID)
#include "cobalt/memory/android_os_signal_evaluator.h"
#include "content/public/browser/browser_context.h"
#include "content/public/browser/storage_partition.h"
#include "mojo/public/cpp/bindings/pending_remote.h"
#include "net/base/network_anonymization_key.h"
#include "net/base/schemeful_site.h"
#include "net/traffic_annotation/network_traffic_annotation.h"
#include "services/network/public/mojom/fetch_api.mojom.h"
#include "services/network/public/mojom/network_context.mojom.h"
#include "url/gurl.h"
#endif

#if BUILDFLAG(IS_STARBOARD) || BUILDFLAG(IS_ANDROID)
#include "base/memory/memory_pressure_monitor.h"
#include "cobalt/memory/cobalt_system_memory_pressure_evaluator.h"
#include "components/memory_pressure/multi_source_memory_pressure_monitor.h"
#include "content/public/common/content_switches.h"
#include "media/media_buildflags.h"

#if BUILDFLAG(USE_STARBOARD_MEDIA)
#include "media/base/media_client.h"
#endif  // BUILDFLAG(USE_STARBOARD_MEDIA)
#endif  // BUILDFLAG(IS_STARBOARD) || BUILDFLAG(IS_ANDROID)

#if BUILDFLAG(IS_STARBOARD)
#include <cmath>
#include <cstring>

#include "base/numerics/safe_conversions.h"
#include "cobalt/memory/starboard_os_signal_evaluator.h"
#include "cobalt/shell/browser/migrate_storage_record/legacy_storage_writer.h"
#include "components/services/storage/public/mojom/local_storage_control.mojom.h"
#include "components/viz/common/frame_sinks/begin_frame_args.h"
#include "content/public/browser/browser_context.h"
#include "content/public/browser/frame_rate_throttling.h"
#include "content/public/browser/storage_partition.h"
#include "mojo/public/cpp/bindings/pending_receiver.h"
#include "starboard/system.h"
#include "third_party/blink/public/common/storage_key/storage_key.h"
#include "third_party/blink/public/mojom/dom_storage/storage_area.mojom.h"
#include "url/gurl.h"
#include "url/origin.h"
#endif  // BUILDFLAG(IS_STARBOARD)

#if BUILDFLAG(USE_EVERGREEN)
#include "starboard/extension/native_stability.h"
#include "starboard/system.h"
#endif

#include "services/resource_coordinator/public/cpp/memory_instrumentation/client_process_impl.h"
#include "services/resource_coordinator/public/cpp/memory_instrumentation/memory_instrumentation.h"
#include "services/resource_coordinator/public/cpp/memory_instrumentation/memory_instrumentation_features.h"
#if !BUILDFLAG(COBALT_IS_RELEASE_BUILD)
#include "base/location.h"
#include "base/task/single_thread_task_runner.h"
#include "components/services/heap_profiling/heap_profiling_service.h"  // nogncheck
#include "components/services/heap_profiling/public/cpp/profiling_client.h"  // nogncheck
#include "components/services/heap_profiling/public/mojom/heap_profiling_service.mojom.h"  // nogncheck
#include "mojo/public/cpp/bindings/remote.h"
#include "services/tracing/public/cpp/trace_startup.h"
#endif

#if BUILDFLAG(IS_ANDROID)
#include "base/android/build_info.h"
#include "base/android/jni_android.h"
#include "cobalt/android/jni_headers/ProcessExitReasonHelper_jni.h"
#include "cobalt/browser/metrics/cobalt_process_state_summary_manager.h"
#endif

#if BUILDFLAG(IS_ANDROIDTV)
#include "base/android/memory_pressure_listener_android.h"
#include "cobalt/browser/android/mojo/cobalt_interface_registrar_android.h"
#include "starboard/android/shared/starboard_bridge.h"
#endif

#if BUILDFLAG(IS_LINUX)
#include "components/os_crypt/sync/key_storage_config_linux.h"
#include "components/os_crypt/sync/os_crypt.h"
#endif

namespace cobalt {

namespace {

void InitializeBrowserMemoryInstrumentationClient() {
  if (memory_instrumentation::MemoryInstrumentation::GetInstance()) {
    return;
  }

  auto task_runner = base::trace_event::MemoryDumpManager::GetInstance()
                         ->GetDumpThreadTaskRunner();
  if (!task_runner->RunsTasksInCurrentSequence()) {
    task_runner->PostTask(
        FROM_HERE,
        base::BindOnce(&InitializeBrowserMemoryInstrumentationClient));
    return;
  }

  if (memory_instrumentation::MemoryInstrumentation::GetInstance()) {
    return;
  }

  // Register the browser process as a memory-instrumentation client.
  // This replicates content::InitializeBrowserMemoryInstrumentationClient()
  // while avoiding unauthorized header includes.
  mojo::PendingRemote<memory_instrumentation::mojom::Coordinator> coordinator;
  mojo::PendingRemote<memory_instrumentation::mojom::ClientProcess> process;
  auto process_receiver = process.InitWithNewPipeAndPassReceiver();
  content::GetMemoryInstrumentationRegistry()->RegisterClientProcess(
      coordinator.InitWithNewPipeAndPassReceiver(), std::move(process),
      memory_instrumentation::mojom::ProcessType::BROWSER,
      base::GetCurrentProcId(), /*service_name=*/std::nullopt);
  memory_instrumentation::ClientProcessImpl::CreateInstance(
      std::move(process_receiver), std::move(coordinator),
      /*is_browser_process=*/true);
}

#if !BUILDFLAG(COBALT_IS_RELEASE_BUILD)
void RegisterCobaltHeapProfilerOnDumpThread() {
  [[maybe_unused]] static base::SequenceChecker sequence_checker;
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker);

  static bool initialized = false;
  if (initialized) {
    return;
  }
  initialized = true;

  LOG(INFO) << "RegisterCobaltHeapProfilerOnDumpThread: Initializing heap "
               "profiling service on Dump Thread...";

  // 1. Register the heap profiler with the memory instrumentation registry
  // (safely on Dump Thread).
  mojo::PendingRemote<memory_instrumentation::mojom::HeapProfilerHelper> helper;
  mojo::PendingRemote<memory_instrumentation::mojom::HeapProfiler> profiler;
  auto profiler_receiver = profiler.InitWithNewPipeAndPassReceiver();
  content::GetMemoryInstrumentationRegistry()->RegisterHeapProfiler(
      std::move(profiler), helper.InitWithNewPipeAndPassReceiver());

  // 2. Launch the heap profiling service, passing the receiver and helper.
  static base::NoDestructor<
      mojo::Remote<heap_profiling::mojom::ProfilingService>>
      g_profiling_service;
  g_profiling_service->Bind(heap_profiling::LaunchService(
      std::move(profiler_receiver), std::move(helper)));

  // 3. Create and bind our local ProfilingClient.
  static base::NoDestructor<heap_profiling::ProfilingClient> g_profiling_client;
  mojo::PendingRemote<heap_profiling::mojom::ProfilingClient> client_remote;
  g_profiling_client->BindToInterface(
      client_remote.InitWithNewPipeAndPassReceiver());

  // 4. Add our process as a profiling client to the profiling service.
  auto params = heap_profiling::mojom::ProfilingParams::New();
  int sampling_rate = 128 * 1024;  // Default to 128KB
  const auto* cmdline = base::CommandLine::ForCurrentProcess();
  if (cmdline->HasSwitch("memlog-sampling-rate")) {
    int parsed_rate = 0;
    if (base::StringToInt(cmdline->GetSwitchValueASCII("memlog-sampling-rate"),
                          &parsed_rate) &&
        parsed_rate > 0) {
      sampling_rate = parsed_rate;
    }
  }
  params->sampling_rate = sampling_rate;
  heap_profiling::mojom::StackMode stack_mode =
      heap_profiling::mojom::StackMode::NATIVE_WITH_THREAD_NAMES;
  if (cmdline->HasSwitch("memlog-stack-mode")) {
    std::string stack_mode_str =
        cmdline->GetSwitchValueASCII("memlog-stack-mode");
    if (stack_mode_str == "native") {
      stack_mode =
          heap_profiling::mojom::StackMode::NATIVE_WITHOUT_THREAD_NAMES;
    } else if (stack_mode_str == "native-with-thread-names") {
      stack_mode = heap_profiling::mojom::StackMode::NATIVE_WITH_THREAD_NAMES;
    }
  }
  params->stack_mode = stack_mode;

  (*g_profiling_service)
      ->AddProfilingClient(
          base::GetCurrentProcId(), std::move(client_remote),
          heap_profiling::mojom::ProcessType::BROWSER, std::move(params),
          base::BindOnce([](bool success) {
            LOG(INFO) << "Cobalt Heap Profiler Client added successfully: "
                      << success;
          }));
}

void InitializeCobaltHeapProfiler() {
  if (!base::CommandLine::ForCurrentProcess()->HasSwitch(
          "enable-heap-profiling")) {
    return;
  }
  LOG(INFO) << "InitializeCobaltHeapProfiler: Posting initialization task to "
               "Dump Thread...";
  auto task_runner = base::trace_event::MemoryDumpManager::GetInstance()
                         ->GetDumpThreadTaskRunner();
  task_runner->PostTask(
      FROM_HERE, base::BindOnce(&RegisterCobaltHeapProfilerOnDumpThread));
}
#endif  // !BUILDFLAG(COBALT_IS_RELEASE_BUILD)

constexpr char kBrowserStabilityMetricsName[] = "BrowserStabilityMetrics";
constexpr size_t kStabilityMetricsAllocSize = 128 * 1024;  // 128 KiB limit
constexpr uint32_t kStabilityMetricsAllocId = 0x53544142;  // "STAB"

bool IsStabilityPmaPeriodicFlushEnabled() {
#if BUILDFLAG(IS_IOS)
  // tvOS lacks pause/resume lifecycle wiring for StabilityPmaFlushController.
  return false;
#else
  return base::FeatureList::IsEnabled(
      features::kCobaltStabilityPmaPeriodicFlush);
#endif
}

#if !BUILDFLAG(IS_IOS)
// Bridges MetricsService log-close boundaries to StabilityPmaFlushController
// so stale on-disk snapshots are deleted once histograms are captured in a
// closed UMA log and the next one-shot midpoint flush is scheduled relative to
// the effective upload interval (GetUploadInterval(), matching
// MetricsRotationScheduler). Note: hooking MetricsService matches the boundary
// where StatisticsRecorder::PrepareDeltas() advances persistent logged_samples.
// Chrobalt's h5vcc.metrics.requestHistograms() path relies on metrics.enable()
// keeping MetricsService active; if it is ever decoupled from MetricsService,
// both logged_samples advancement and StabilityPmaFlushController notifications
// should be updated together.
//
// Lifetime/Ownership: Owned by MetricsService (registered before
// InitializeMetricsRecordingState()). Looks up CobaltContentBrowserClient and
// CobaltMetricsServiceClient dynamically to avoid holding raw pointers across
// shutdown ordering boundaries.
//
// Threading Model: All MetricsProvider overrides execute on the UI thread.
class StabilityPmaMetricsProvider : public metrics::MetricsProvider {
 public:
  StabilityPmaMetricsProvider() = default;
  StabilityPmaMetricsProvider(const StabilityPmaMetricsProvider&) = delete;
  StabilityPmaMetricsProvider& operator=(const StabilityPmaMetricsProvider&) =
      delete;
  ~StabilityPmaMetricsProvider() override = default;

  void OnRecordingEnabled() override {
    if (auto* flusher = GetFlusher()) {
      flusher->OnMetricsRecordingEnabled();
    }
  }

  void OnRecordingDisabled() override {
    if (auto* flusher = GetFlusher()) {
      flusher->OnMetricsRecordingDisabled();
    }
  }

  void ProvideCurrentSessionData(
      metrics::ChromeUserMetricsExtension* uma_proto) override {
    if (auto* flusher = GetFlusher()) {
      flusher->OnMetricsLogCloseStarted();
    }
  }

  void OnDidCreateMetricsLog() override {
    auto* flusher = GetFlusher();
    if (!flusher) {
      return;
    }
    auto* manager_client =
        GlobalFeatures::GetInstance()->metrics_services_manager_client();
    auto* service_client =
        manager_client ? manager_client->metrics_service_client() : nullptr;
    if (!service_client) {
      return;
    }
    flusher->OnMetricsLogClosed(service_client->GetUploadInterval());
  }

 private:
  static StabilityPmaFlushController* GetFlusher() {
    auto* client = CobaltContentBrowserClient::Get();
    return client ? client->stability_pma_flush_controller() : nullptr;
  }
};
#endif  // !BUILDFLAG(IS_IOS)

void LogStabilityMetricsCapacity(const char* stage_label) {
  auto* allocator = base::GlobalHistogramAllocator::Get();
  if (!allocator) {
    return;
  }
  auto* mem_allocator = allocator->memory_allocator();
  if (!mem_allocator) {
    return;
  }

  size_t used = mem_allocator->used();
  size_t total = mem_allocator->size();
  int percent_full = total > 0 ? static_cast<int>((used * 100) / total) : 0;

  base::UmaHistogramPercentage("Cobalt.StabilityMetrics.PercentFull",
                               percent_full);
  base::UmaHistogramCounts1000("Cobalt.StabilityMetrics.UsedKilobytes",
                               static_cast<int>(used / 1024));

  bool is_near_capacity = mem_allocator->IsFull() || percent_full >= 90;
  base::UmaHistogramBoolean("Cobalt.StabilityMetrics.IsNearCapacity",
                            is_near_capacity);

  if (is_near_capacity) {
    LOG(WARNING) << "Cobalt Stability Metrics PMA approaching capacity at "
                 << stage_label << "! Used: " << (used / 1024) << "KB / "
                 << (total / 1024) << "KB (" << percent_full << "% full)";
  }
}

#if BUILDFLAG(IS_ANDROID)
int64_t RecordPriorSessionExitReasons(bool deduplication_enabled,
                                      int64_t last_logged_timestamp_ms) {
  if (base::android::BuildInfo::GetInstance()->sdk_int() <
      base::android::SDK_VERSION_R) {
    return -1;
  }
  JNIEnv* env = base::android::AttachCurrentThread();
  Java_ProcessExitReasonHelper_setDeduplicationEnabled(env,
                                                       deduplication_enabled);
  int64_t recorded_timestamp_ms =
      Java_ProcessExitReasonHelper_recordHistoricalProcessExitReason(
          env, last_logged_timestamp_ms);
  int exit_reason = -1;
  auto summary =
      CobaltProcessStateSummaryManager::GetInstance()->GetPriorSessionSummary(
          &exit_reason);
  if (summary.has_value() &&
      (exit_reason >= 0 || summary->startup_guard_triggered_kill)) {
    EmitPriorSessionExitSummaryHistograms(exit_reason, *summary);
  }
  return recorded_timestamp_ms;
}
#endif

bool GetStabilityMetricsBaseDirectory(base::FilePath* base_dir) {
  const auto* command_line = base::CommandLine::ForCurrentProcess();
  if (command_line->HasSwitch("browser-test") ||
      command_line->HasSwitch("single-process-tests")) {
    return false;
  }
#if BUILDFLAG(IS_ANDROID)
  return base::PathService::Get(base::DIR_ANDROID_APP_DATA, base_dir);
#else
  if (base::PathService::Get(content::SHELL_DIR_USER_DATA, base_dir) &&
      !base_dir->empty()) {
    return true;
  }
  if (command_line->HasSwitch("user-data-dir")) {
    *base_dir = command_line->GetSwitchValuePath("user-data-dir");
    return !base_dir->empty();
  }
  return base::PathService::Get(base::DIR_TEMP, base_dir);
#endif
}

constexpr base::TimeDelta kStorageCleanupDelay = base::Seconds(30);

// Legacy directory names created by earlier M138 Cobalt builds before those
// subsystems were disabled or switched to in-memory backing under
// kCobaltStorageCleanup:
// - "Shared Dictionary": content::StoragePartitionImpl::InitNetworkContext()
//   (content/browser/storage_partition_impl.cc) when
//   AllowCompressionDictionaryTransport() returned true.
// - "VideoDecodeStats": content::BrowserContext::CreateVideoDecodePerfHistory()
//   (content/browser/browser_context.cc) before kUseInMemoryDBDefault was set
//   to true.
// - "shared_proto_db": leveldb_proto::ProtoDatabaseProvider
//   (components/leveldb_proto/public/proto_database_provider.cc), instantiated
//   solely by VideoDecodeStatsDBImpl on Cobalt.
constexpr base::FilePath::CharType kLegacySharedDictionaryDir[] =
    FILE_PATH_LITERAL("Shared Dictionary");
constexpr base::FilePath::CharType kLegacyVideoDecodeStatsDir[] =
    FILE_PATH_LITERAL("VideoDecodeStats");
constexpr base::FilePath::CharType kLegacySharedProtoDbDir[] =
    FILE_PATH_LITERAL("shared_proto_db");

void DeleteUnusedSqliteDatabaseFiles(const base::FilePath& user_data_dir,
                                     const base::FilePath& db_name) {
  const base::FilePath db_path = user_data_dir.Append(db_name);
  const base::FilePath candidates[] = {
      db_path,
      sql::Database::JournalPath(db_path),
      sql::Database::WriteAheadLogPath(db_path),
      sql::Database::SharedMemoryFilePath(db_path),
  };
  for (const base::FilePath& target : candidates) {
    if (!user_data_dir.IsParent(target) || !base::PathExists(target) ||
        base::DirectoryExists(target)) {
      continue;
    }
    base::DeleteFile(target);
  }
}

void RunDelayedStorageCleanup() {
  base::FilePath user_data_dir;
  if (!base::PathService::Get(content::SHELL_DIR_USER_DATA, &user_data_dir)) {
    return;
  }
  base::FilePath cache_dir;
  if (base::PathService::Get(base::DIR_CACHE, &cache_dir)) {
    DeleteOrphanedUserDataCacheDirectories(user_data_dir, cache_dir);
  }
  DeleteUnusedChromiumStoragePaths(user_data_dir);
}

#if BUILDFLAG(IS_ANDROID)
// Returns the URL the Java layer navigates to from ShellManager.launchShell():
// the --url switch when present (forwarded from the Activity intent), otherwise
// the default YouTube TV URL.
GURL GetStartupUrlForPreconnect(const base::CommandLine& command_line) {
  if (command_line.HasSwitch(::switches::kBrowserTest) &&
      !command_line.HasSwitch(switches::kInitialURL)) {
    return GURL();
  }
  return GURL(switches::GetInitialURL(command_line));
}

// Preconnects one socket to the startup URL origin so DNS resolution and the
// TCP/TLS handshake overlap with the rest of browser startup.
void PreconnectToStartupOrigin(content::BrowserContext* browser_context) {
  if (!browser_context) {
    return;
  }
  const GURL startup_url =
      GetStartupUrlForPreconnect(*base::CommandLine::ForCurrentProcess());
  if (!startup_url.is_valid() || !startup_url.SchemeIsHTTPOrHTTPS()) {
    return;
  }

  network::mojom::NetworkContext* network_context =
      browser_context->GetDefaultStoragePartition()->GetNetworkContext();
  if (!network_context) {
    return;
  }

  constexpr net::NetworkTrafficAnnotationTag kTrafficAnnotation =
      net::DefineNetworkTrafficAnnotation(
          "cobalt_startup_preconnect",
          "Preconnects to the initial launch URL origin during Cobalt browser "
          "startup.");
  // PreconnectSockets() only uses the scheme, host and port of `startup_url`.
  network_context->PreconnectSockets(
      /*num_streams=*/1, startup_url, network::mojom::CredentialsMode::kInclude,
      net::NetworkAnonymizationKey::CreateSameSite(
          net::SchemefulSite(startup_url)),
      net::MutableNetworkTrafficAnnotationTag(kTrafficAnnotation),
      /*keepalive_config=*/std::nullopt,
      /*observer_client=*/mojo::NullRemote());
}
#endif  // BUILDFLAG(IS_ANDROID)

#if BUILDFLAG(IS_STARBOARD)
// The CobaltExtensionGraphicsApi version that added the minimum frame
// interval.
constexpr uint32_t kMinimumFrameIntervalVersion = 2;

// Caps the frame rate at the platform's minimum frame interval, as Cobalt 25
// did.
void ApplyMinimumFrameInterval() {
  const auto* graphics_extension =
      static_cast<const CobaltExtensionGraphicsApi*>(
          SbSystemGetExtension(kCobaltExtensionGraphicsName));
  if (!graphics_extension ||
      strcmp(graphics_extension->name, kCobaltExtensionGraphicsName) != 0) {
    return;
  }
  // TODO(b/584412770): Use the display's actual refresh interval. This assumes
  // 60 Hz, and viz drops the throttle on a display that reports another rate.
  const std::optional<base::TimeDelta> throttled_frame_interval =
      GetThrottledFrameInterval(graphics_extension,
                                viz::BeginFrameArgs::DefaultInterval());
  if (throttled_frame_interval) {
    // Caps the frame rate: Chromium sends BeginFrames no more often than this.
    content::StartThrottlingAllFrameSinks(*throttled_frame_interval);
  }
}
#endif  // BUILDFLAG(IS_STARBOARD)

}  // namespace

#if BUILDFLAG(IS_STARBOARD)
// CFI checks are disabled because this calls a function pointer provided by
// the Starboard library, which cannot be verified across the DSO boundary.
NO_SANITIZE("cfi-icall")
std::optional<base::TimeDelta> GetThrottledFrameInterval(
    const CobaltExtensionGraphicsApi* graphics_extension,
    base::TimeDelta refresh_interval) {
  if (!graphics_extension ||
      graphics_extension->version < kMinimumFrameIntervalVersion ||
      !graphics_extension->GetMinimumFrameIntervalInMilliseconds ||
      !refresh_interval.is_positive()) {
    return std::nullopt;
  }
  const float minimum_frame_interval_milliseconds =
      graphics_extension->GetMinimumFrameIntervalInMilliseconds();
  // A minimum frame interval that is not positive means the platform sets
  // none.
  if (!std::isfinite(minimum_frame_interval_milliseconds) ||
      minimum_frame_interval_milliseconds <= 0.0f) {
    return std::nullopt;
  }
  // Rounds to the nearest refresh rather than up, so that a value just over a
  // whole number of refreshes, such as 17 ms at 60 Hz, does not halve the
  // frame rate.
  const int refreshes_per_frame =
      base::ClampRound(base::Milliseconds(minimum_frame_interval_milliseconds) /
                       refresh_interval);
  // One frame per refresh is what happens without throttling.
  if (refreshes_per_frame <= 1) {
    return std::nullopt;
  }
  return refresh_interval * refreshes_per_frame;
}
#endif  // BUILDFLAG(IS_STARBOARD)

void DeleteOrphanedUserDataCacheDirectories(const base::FilePath& user_data_dir,
                                            const base::FilePath& cache_dir) {
  if (user_data_dir.empty() || cache_dir.empty() ||
      user_data_dir == cache_dir) {
    return;
  }

  constexpr const char* kOrphanedCacheDirs[] = {
      "Cache",
      "Code Cache",
      "ShaderCache",
      "GrShaderCache",
  };
  for (const char* dir_name : kOrphanedCacheDirs) {
    base::FilePath orphaned_dir = user_data_dir.AppendASCII(dir_name);
    if (orphaned_dir == cache_dir || orphaned_dir.IsParent(cache_dir) ||
        !base::PathExists(orphaned_dir)) {
      continue;
    }
    if (!disk_cache::CleanupDirectorySync(orphaned_dir)) {
      LOG(ERROR) << "Failed to cleanup orphaned cache directory: "
                 << orphaned_dir;
    }
  }
}

void DeleteUnusedChromiumStoragePaths(const base::FilePath& user_data_dir) {
  if (user_data_dir.empty() || !base::DirectoryExists(user_data_dir)) {
    return;
  }

  // Note: With kCobaltStorageCleanup enabled, all of the subsystems below are
  // either disabled or configured for in-memory operation, so Cobalt will never
  // create on-disk files for them again even if upstream Chromium changes their
  // default filenames in the future. This cleanup exists solely to reclaim
  // legacy files persisted by earlier M138 Cobalt builds.

  // 1. Standalone file configured by CobaltContentBrowserClient (inherited from
  // ShellContentBrowserClient) prior to kCobaltStorageCleanup.
  const base::FilePath sct_reports_path =
      user_data_dir.Append(kSCTAuditingPendingReportsFileName);
  if (user_data_dir.IsParent(sct_reports_path) &&
      base::PathExists(sct_reports_path) &&
      !base::DirectoryExists(sct_reports_path)) {
    base::DeleteFile(sct_reports_path);
  }

  // 2. SQLite databases and their companion -journal / -wal / -shm files:
  // - kTrustTokenFilename: configured in
  //   CobaltContentBrowserClient::ConfigureNetworkContextParams().
  // - ::storage::kSharedStoragePath: created by
  //   StoragePartitionImpl::Initialize() when
  //   blink::features::kSharedStorageAPI was enabled.
  DeleteUnusedSqliteDatabaseFiles(user_data_dir,
                                  base::FilePath(kTrustTokenFilename));
  DeleteUnusedSqliteDatabaseFiles(
      user_data_dir, base::FilePath(::storage::kSharedStoragePath));

  // 3. LevelDB / cache directories for disabled or in-memory subsystems.
  const base::FilePath unused_directories[] = {
      user_data_dir.Append(kLegacySharedDictionaryDir),
      user_data_dir.AppendASCII(::storage::kSessionStorageDirectory),
      user_data_dir.Append(kLegacyVideoDecodeStatsDir),
      user_data_dir.Append(kLegacySharedProtoDbDir),
  };
  for (const base::FilePath& target : unused_directories) {
    if (!user_data_dir.IsParent(target) || !base::DirectoryExists(target)) {
      continue;
    }
    base::DeletePathRecursively(target);
  }
}

int CobaltBrowserMainParts::PreEarlyInitialization() {
  if (!base::GlobalHistogramAllocator::Get()) {
    base::FilePath base_dir;
    if (!GetStabilityMetricsBaseDirectory(&base_dir)) {
      LOG(WARNING) << "Failed to get base directory for "
                   << kBrowserStabilityMetricsName
                   << ", falling back to 128 KB local memory.";
      base::GlobalHistogramAllocator::CreateWithLocalMemory(
          kStabilityMetricsAllocSize, kStabilityMetricsAllocId,
          kBrowserStabilityMetricsName);
    } else {
      base::FilePath metrics_dir =
          base_dir.AppendASCII(kBrowserStabilityMetricsName);

      base::CreateDirectory(metrics_dir);

      constexpr int64_t kMaxStabilityMetricsPmaDirSizeBytes =
          512 * 1024;  // 512 KiB max total disk quota for stability PMAs
      const bool pma_periodic_flush_enabled =
          IsStabilityPmaPeriodicFlushEnabled();
      // ImportantFileWriter::WriteFileAtomically() writes a 128 KiB temp file
      // alongside any existing snapshot before atomic rename, so reserve 2x
      // the allocator size when upload-driven atomic flushing is enabled.
      const int64_t bytes_to_reserve = static_cast<int64_t>(
          pma_periodic_flush_enabled ? 2 * kStabilityMetricsAllocSize
                                     : kStabilityMetricsAllocSize);
      if (!EnsurePmaDirectoryBudget(metrics_dir, kBrowserStabilityMetricsName,
                                    kMaxStabilityMetricsPmaDirSizeBytes,
                                    bytes_to_reserve)) {
        LOG(WARNING) << "Stability metrics directory exceeds 512 KB budget ("
                     << metrics_dir.value()
                     << "), falling back to 128 KB local memory.";
        base::GlobalHistogramAllocator::CreateWithLocalMemory(
            kStabilityMetricsAllocSize, kStabilityMetricsAllocId,
            kBrowserStabilityMetricsName);
      } else {
        base::FilePath active_file =
            base::GlobalHistogramAllocator::ConstructFilePathForUploadDir(
                metrics_dir, kBrowserStabilityMetricsName, base::Time::Now(),
                base::GetCurrentProcId());

        if (pma_periodic_flush_enabled) {
          // Keep the 128 KiB stability PMA in RAM and persist validated atomic
          // snapshots of its aligned used prefix at UMA upload midpoints and on
          // pause/shutdown via ImportantFileWriter, avoiding continuous
          // MAP_SHARED kworker writeback and cold-start 32-pwrite allocation
          // (b/594763927, rel. b/288205896).
          base::GlobalHistogramAllocator::CreateWithLocalMemory(
              kStabilityMetricsAllocSize, kStabilityMetricsAllocId,
              kBrowserStabilityMetricsName);
          if (auto* allocator = base::GlobalHistogramAllocator::Get()) {
            allocator->SetPersistentLocation(active_file);
            LOG(INFO) << "Cobalt Persistent Histogram Allocator ("
                      << kBrowserStabilityMetricsName
                      << ", 128 KB local memory, upload-driven flush) target: "
                      << active_file.value();
          }
        } else if (base::GlobalHistogramAllocator::CreateWithFile(
                       active_file, kStabilityMetricsAllocSize,
                       kStabilityMetricsAllocId, kBrowserStabilityMetricsName,
                       /*exclusive_write=*/true)) {
          LOG(INFO) << "Cobalt Persistent Histogram Allocator ("
                    << kBrowserStabilityMetricsName
                    << ", 128 KB) initialized at: " << active_file.value();
        } else {
          LOG(WARNING) << "Failed to initialize file-backed PMA for "
                       << kBrowserStabilityMetricsName
                       << ", falling back to 128 KB local memory.";
          base::GlobalHistogramAllocator::CreateWithLocalMemory(
              kStabilityMetricsAllocSize, kStabilityMetricsAllocId,
              kBrowserStabilityMetricsName);
        }
      }
    }

    auto* allocator = base::GlobalHistogramAllocator::Get();
    if (allocator) {
      metrics::GlobalPersistentSystemProfile::GetInstance()
          ->RegisterPersistentAllocator(allocator->memory_allocator());
      allocator->CreateTrackingHistograms(kBrowserStabilityMetricsName);
    }
  }

  return ShellBrowserMainParts::PreEarlyInitialization();
}

void CobaltBrowserMainParts::InitializeMessageLoopContext() {
  // On Android, we completely defer WebContents creation until the Java layer
  // invokes ShellManager.launchShell() which reaches C++ via JNI.
  // On Linux, we might need the base behavior.
  // go/chrobalt-pre-initialization-storage-migration-pipeline
#if BUILDFLAG(IS_ANDROID)
  // Warm up the connection to the startup URL origin while WebContents
  // creation is still deferred so DNS resolution and TCP/TLS handshakes
  // overlap with browser/UI initialization, reducing cold-start latency.
  PreconnectToStartupOrigin(browser_context());
#elif BUILDFLAG(IS_STARBOARD)
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  initial_window_pending_ = true;
  PostOrRunIfStorageMigrationFinished(
      base::BindOnce(&CobaltBrowserMainParts::RunInitialWindowCreation,
                     weak_ptr_factory_.GetWeakPtr()));
#else
  ShellBrowserMainParts::InitializeMessageLoopContext();
#endif
}

void CobaltBrowserMainParts::RunInitialWindowCreation() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  auto* platform = content::Shell::GetPlatform();
  if (!platform) {
    FinishPendingInitialWindow();
    return;
  }
  if (platform->IsFrozen()) {
    platform->SetUnfreezeCallback(
        base::BindOnce(&CobaltBrowserMainParts::RunInitialWindowCreation,
                       weak_ptr_factory_.GetWeakPtr()));
    return;
  }
  CreateInitialWindow();
  FinishPendingInitialWindow();
}

void CobaltBrowserMainParts::FinishPendingInitialWindow() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  initial_window_pending_ = false;
  auto callbacks = std::move(initial_window_created_callbacks_);
  initial_window_created_callbacks_.clear();
  for (auto& callback : callbacks) {
    std::move(callback).Run();
  }
}

bool CobaltBrowserMainParts::has_pending_initial_window() const {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  return initial_window_pending_;
}

void CobaltBrowserMainParts::SetInitialWindowCreatedCallback(
    base::OnceClosure callback) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (!initial_window_pending_) {
    std::move(callback).Run();
    return;
  }
  initial_window_created_callbacks_.push_back(std::move(callback));
}

void CobaltBrowserMainParts::CreateInitialWindow() {
  ShellBrowserMainParts::InitializeMessageLoopContext();
}

void CobaltBrowserMainParts::MarkStorageMigrationFinishedForTesting() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  migration_finished_ = true;
  if (pending_task_) {
    std::move(pending_task_).Run();
  }
}

CobaltBrowserMainParts::CobaltBrowserMainParts(
    const std::string& deep_link,
    bool is_visible,
    CobaltContentBrowserClient* browser_client)
    : ShellBrowserMainParts(deep_link, is_visible),
      browser_client_(browser_client) {}

CobaltBrowserMainParts::~CobaltBrowserMainParts() {
  FinishPendingInitialWindow();
  if (content::GetSharedState().shell_browser_main_parts == this) {
    content::GetSharedState().shell_browser_main_parts = nullptr;
  }
}

int CobaltBrowserMainParts::PreCreateThreads() {
#if !BUILDFLAG(COBALT_IS_RELEASE_BUILD)
  LOG(INFO) << "Native CommandLine: "
            << base::CommandLine::ForCurrentProcess()->GetCommandLineString();
#endif
#if BUILDFLAG(IS_ANDROIDTV)
  starboard::StarboardBridge::GetInstance()->SetStartupMilestone(17);
#endif
  base::UmaHistogramSparse("Cobalt.Startup.MilestoneReached", 17);
  LogStabilityMetricsCapacity("PreCreateThreads");
  SetupMetrics();

  InitializeBrowserMemoryInstrumentationClient();

#if !BUILDFLAG(COBALT_IS_RELEASE_BUILD)
  // Manually initialize Perfetto tracing post-FeatureList for Cobalt.
  // This is required because Cobalt bypasses
  // ContentMainRunnerImpl::RunBrowser() which normally initializes tracing in
  // standard Chromium.
  tracing::InitTracingPostFeatureList(/*enable_consumer=*/true);
  InitializeCobaltHeapProfiler();
#endif

#if BUILDFLAG(IS_ANDROIDTV)
  base::android::MemoryPressureListenerAndroid::Initialize(
      base::android::AttachCurrentThread());
#endif
#if BUILDFLAG(IS_ANDROID)
  // All Cobalt platforms previously ran `PostAfterStartupTask()` and
  // `BEST_EFFORT` tasks at t=0ms because base `ContentBrowserClient` did not
  // defer `BrowserMainLoop::CreateThreads()`'s startup-complete callback
  // (`content/browser/browser_main_loop.cc:969`). With
  // `CobaltContentBrowserClient::PostAfterStartupTask()` deferred,
  // `!BUILDFLAG(IS_ANDROID)` platforms automatically hold `ThreadPool`
  // `BEST_EFFORT` tasks via `BrowserMainLoop`'s
  // `scoped_best_effort_execution_fence_` (`browser_main_loop.cc:492,975`),
  // whereas upstream omits that fence on `BUILDFLAG(IS_ANDROID)`
  // (`crbug.com/887407`). Hold an explicit `ScopedBestEffortExecutionFence`
  // here so Android TV achieves the same `ThreadPool` `BEST_EFFORT` deferral.
  if (browser_client_) {
    browser_client_->HoldThreadPoolBestEffortFenceIfDeferred();
  }
#endif  // BUILDFLAG(IS_ANDROID)
  return ShellBrowserMainParts::PreCreateThreads();
}

int CobaltBrowserMainParts::PreMainMessageLoopRun() {
  StabilityPmaFlushController* pma_flusher = nullptr;
  if (IsStabilityPmaPeriodicFlushEnabled() && browser_client_) {
    if (auto* allocator = base::GlobalHistogramAllocator::Get();
        allocator && allocator->HasPersistentLocation()) {
      pma_flusher = browser_client_->InitStabilityPmaFlushController();
    }
  }

  base::FilePath base_dir;
  if (GetStabilityMetricsBaseDirectory(&base_dir)) {
    base::FilePath metrics_dir =
        base_dir.AppendASCII(kBrowserStabilityMetricsName);
    base::OnceClosure clear_task =
        base::BindOnce(&ClearOtherStabilityMetricsPmaFiles, metrics_dir,
                       kBrowserStabilityMetricsName, base::GetCurrentProcId());
    if (pma_flusher) {
      // Serialize prior-session PMA and orphaned temp-file cleanup ahead of
      // any snapshot flush or stale-snapshot deletion on the same
      // SequencedTaskRunner before StartMetricsRecording() starts log cycles.
      pma_flusher->background_task_runner()->PostTask(FROM_HERE,
                                                      std::move(clear_task));
    } else {
      base::ThreadPool::PostTask(
          FROM_HERE,
          {base::MayBlock(), base::TaskPriority::BEST_EFFORT,
           base::TaskShutdownBehavior::CONTINUE_ON_SHUTDOWN},
          std::move(clear_task));
    }
  }

  StartMetricsRecording();
  EnableCobaltIOJankMonitoring();
  if (browser_client_) {
    browser_client_->StartAfterStartupTaskFailsafeTimer();
  }
  LogStabilityMetricsCapacity("PreMainMessageLoopRun");

  if (base::FeatureList::IsEnabled(base::features::kCobaltStorageCleanup)) {
    base::ThreadPool::PostDelayedTask(
        FROM_HERE,
        {base::MayBlock(), base::TaskPriority::BEST_EFFORT,
         base::ThreadPolicy::PREFER_BACKGROUND,
         base::TaskShutdownBehavior::SKIP_ON_SHUTDOWN},
        base::BindOnce(&RunDelayedStorageCleanup), kStorageCleanupDelay);
  }

#if BUILDFLAG(IS_ANDROID)
  if (base::android::BuildInfo::GetInstance()->sdk_int() >=
      base::android::SDK_VERSION_R) {
    const bool deduplication_enabled = base::FeatureList::IsEnabled(
        features::kCobaltStabilityMetricsDeduplication);
    int64_t last_logged_timestamp_ms = -1;
    if (deduplication_enabled) {
      if (PrefService* local_state =
              GlobalFeatures::GetInstance()->metrics_local_state()) {
        last_logged_timestamp_ms =
            local_state->GetInt64(kLastLoggedProcessExitTimestampMs);
      }
    }
    base::ThreadPool::PostTaskAndReplyWithResult(
        FROM_HERE,
        {base::MayBlock(), base::TaskPriority::BEST_EFFORT,
         base::TaskShutdownBehavior::SKIP_ON_SHUTDOWN},
        base::BindOnce(&RecordPriorSessionExitReasons, deduplication_enabled,
                       last_logged_timestamp_ms),
        base::BindOnce([](int64_t recorded_timestamp_ms) {
          if (recorded_timestamp_ms > 0) {
            if (PrefService* local_state =
                    GlobalFeatures::GetInstance()->metrics_local_state()) {
              local_state->SetInt64(kLastLoggedProcessExitTimestampMs,
                                    recorded_timestamp_ms);
              local_state->CommitPendingWrite();
            }
          }
        }));
  }
#endif

#if BUILDFLAG(COBALT_DETAILED_MEMORY_METRICS)
  static base::NoDestructor<CobaltDetailedMetricsDelegate> delegate;
  if (memory_instrumentation::MemoryInstrumentation::GetInstance()) {
    memory_instrumentation::MemoryInstrumentation::GetInstance()
        ->SetDetailedMetricsDelegate(delegate.get());
  }
#endif

  cobalt::memory::CobaltMemoryAttributionManager::Get()->Start();

  MaybeApplyMemoryAblation();

#if !BUILDFLAG(IS_ANDROIDTV)
  auto* client = CobaltContentBrowserClient::Get();
  CHECK(client) << "CobaltContentBrowserClient::Get() returned NULL in "
                << "PreMainMessageLoopRun!";
  client->SetUserAgentCrashAnnotation();
#endif  // !BUILDFLAG(IS_ANDROIDTV)

#if BUILDFLAG(USE_EVERGREEN) || BUILDFLAG(IS_ANDROIDTV) || \
    BUILDFLAG(IS_IOS_TVOS)
  auto* native_stability_manager =
      h5vcc_native_stability::NativeStabilityManager::GetInstance();

#if BUILDFLAG(USE_EVERGREEN) || BUILDFLAG(IS_IOS_TVOS)
  // Only 3P (Evergreen) and tvOS platforms currently provide native stability
  // tracking for crashes.
  //
  // TODO: b/528362453 - Consider moving this to an earlier startup stage (e.g.
  // PreEarlyInitialization) to ensure early startup crashes are also tagged.
  native_stability_manager->ArmCrashUuidAnnotation();
#endif  // BUILDFLAG(USE_EVERGREEN) || BUILDFLAG(IS_IOS_TVOS)
  native_stability_manager->PruneStorage();
#endif  // BUILDFLAG(USE_EVERGREEN) || BUILDFLAG(IS_ANDROIDTV) ||
        // BUILDFLAG(IS_IOS_TVOS)

  int result = ShellBrowserMainParts::PreMainMessageLoopRun();

  if (result != 0) {
    DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
    LOG(ERROR) << "PreMainMessageLoopRun failed with result: " << result
               << ". Aborting storage migration.";
    pending_task_.Reset();
    FinishPendingInitialWindow();
    return result;
  }

#if BUILDFLAG(IS_STARBOARD)
  ApplyMinimumFrameInterval();
#endif  // BUILDFLAG(IS_STARBOARD)

#if BUILDFLAG(IS_STARBOARD) || BUILDFLAG(IS_ANDROID)
  // Register Cobalt memory pressure evaluators when enabled via Finch or
  // command line. On Starboard, also wire kSbEventTypeLowMemory signals into
  // MultiSourceMemoryPressureMonitor when adaptive backoff is enabled.
  const bool enable_memory_pressure_evaluator = base::FeatureList::IsEnabled(
      features::kEnableCobaltMemoryPressureEvaluator);
  bool enable_starboard_os_signal = false;
#if BUILDFLAG(IS_STARBOARD)
  enable_starboard_os_signal = base::FeatureList::IsEnabled(
      base::features::kCobaltAdaptiveMemoryPressureBackoff);
#endif
  if (enable_memory_pressure_evaluator || enable_starboard_os_signal) {
    // static_cast is safe because MultiSourceMemoryPressureMonitor is the only
    // implementation of MemoryPressureMonitor.
    auto* monitor =
        static_cast<memory_pressure::MultiSourceMemoryPressureMonitor*>(
            base::MemoryPressureMonitor::Get());
    if (!monitor && (enable_memory_pressure_evaluator ||
                     !base::CommandLine::ForCurrentProcess()->HasSwitch(
                         ::switches::kBrowserTest))) {
      memory_pressure_monitor_ =
          std::make_unique<memory_pressure::MultiSourceMemoryPressureMonitor>();
      monitor = memory_pressure_monitor_.get();
    }
#if BUILDFLAG(IS_STARBOARD)
    if (monitor && enable_starboard_os_signal) {
      starboard_os_signal_evaluator_ =
          std::make_unique<cobalt::memory::StarboardOsSignalEvaluator>(monitor);
      LOG(INFO) << "StarboardOsSignalEvaluator registered successfully.";
    }
#endif  // BUILDFLAG(IS_STARBOARD)
    if (enable_memory_pressure_evaluator) {
      if (monitor) {
        cobalt::memory::CobaltSystemMemoryPressureEvaluator::
            MediaAllowanceGetter media_allowance_getter;
#if BUILDFLAG(USE_STARBOARD_MEDIA)
        media_allowance_getter = base::BindRepeating(
            &::media::MediaClient::GetMediaSourceCurrentMemoryCapacity);
#endif  // BUILDFLAG(USE_STARBOARD_MEDIA)
        monitor->SetSystemEvaluator(
            std::make_unique<
                cobalt::memory::CobaltSystemMemoryPressureEvaluator>(
                monitor->CreateVoter(), std::move(media_allowance_getter)));
        LOG(INFO)
            << "CobaltSystemMemoryPressureEvaluator registered successfully.";

#if BUILDFLAG(IS_ANDROID)
        // Register evaluator for Android OS memory pressure signals.
        android_os_signal_evaluator_ =
            std::make_unique<cobalt::memory::AndroidOsSignalEvaluator>(
                monitor->CreateVoter());
        LOG(INFO) << "AndroidOsSignalEvaluator registered successfully.";
#endif  // BUILDFLAG(IS_ANDROID)
      } else {
        LOG(WARNING) << "No MemoryPressureMonitor available; cannot register "
                        "evaluators.";
      }
    }
  } else {
    LOG(INFO) << "Cobalt memory pressure evaluators are disabled by Finch.";
  }
#endif  // BUILDFLAG(IS_STARBOARD) || BUILDFLAG(IS_ANDROID)

  StartStorageMigration();
  ScheduleCobaltStorageMetricsRecording();

  return result;
}

void CobaltBrowserMainParts::StartStorageMigration() {
  LOG(INFO) << "CobaltBrowserMainParts::StartStorageMigration started.";

  // Ensure we are on the UI thread/Expected sequence before accessing the
  // partition.
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  CHECK(sequence_checker_.CalledOnValidSequence());

  DCHECK(browser_context());
  DCHECK(browser_context()->GetDefaultStoragePartition());

  auto get_partition = base::BindRepeating(
      [](base::WeakPtr<CobaltBrowserMainParts> self)
          -> content::StoragePartition* {
        if (!self || !self->browser_context()) {
          return nullptr;
        }
        return self->browser_context()->GetDefaultStoragePartition();
      },
      weak_ptr_factory_.GetWeakPtr());

  // M138 Change: Use base::BindPostTask to wrap the completion callback.
  // This guarantees that regardless of which thread the MigrationManager
  // finishes on, OnMigrationComplete will execute back on this UI sequence.
  auto completion_callback = base::BindPostTask(
      base::SequencedTaskRunner::GetCurrentDefault(),
      base::BindOnce(&CobaltBrowserMainParts::OnMigrationComplete,
                     weak_ptr_factory_.GetWeakPtr()));

  cobalt::migrate_storage_record::MigrationManager::RunMigration(
      std::move(get_partition), std::move(completion_callback));
}

#if BUILDFLAG(IS_STARBOARD)
void CobaltBrowserMainParts::FlushLegacyStorage(base::OnceClosure callback) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (!legacy_storage_writer_) {
    std::move(callback).Run();
    return;
  }
  legacy_storage_writer_->Flush(std::move(callback));
}

void CobaltBrowserMainParts::OnMigrationComplete(
    migrate_storage_record::ReconcileResult reconcile_result) {
#else
void CobaltBrowserMainParts::OnMigrationComplete() {
#endif  // BUILDFLAG(IS_STARBOARD)
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  CHECK(sequence_checker_.CalledOnValidSequence());
  LOG(INFO) << "Migration complete. Proceeding with deferred launchShell.";
  migration_finished_ = true;
  MaybeClearCachedSplashFiles();
#if BUILDFLAG(IS_STARBOARD)
  if (migrate_storage_record::IsLegacyRollbackActive()) {
    if (reconcile_result.ok) {
      GURL initial_url(
          switches::GetInitialURL(*base::CommandLine::ForCurrentProcess()));
      url::Origin origin = url::Origin::Create(initial_url);
      auto bind_area = base::BindRepeating(
          [](base::WeakPtr<CobaltBrowserMainParts> self, url::Origin origin,
             mojo::PendingReceiver<blink::mojom::StorageArea> receiver) {
            if (!self || !self->browser_context()) {
              return;
            }
            content::StoragePartition* partition =
                self->browser_context()->GetDefaultStoragePartition();
            if (!partition) {
              return;
            }
            partition->GetLocalStorageControl()->BindStorageArea(
                blink::StorageKey::CreateFirstParty(origin),
                std::move(receiver));
          },
          weak_ptr_factory_.GetWeakPtr(), std::move(origin));
      legacy_storage_writer_ =
          migrate_storage_record::LegacyStorageWriter::CreateForInitialUrl(
              browser_context()->GetDefaultStoragePartition(), reconcile_result,
              std::move(bind_area));
    } else {
      // Proceed with deferred window startup below rather than stalling launch
      // indefinitely; leaving LegacyStorageWriter unset preserves the legacy
      // record and digest so the next boot retries reconciliation.
      LOG(WARNING) << "Skipping LegacyStorageWriter startup because rollback "
                      "reconciliation did not complete cleanly.";
    }
  }
#endif  // BUILDFLAG(IS_STARBOARD)
  if (pending_task_) {
    std::move(pending_task_).Run();
  }
}

void CobaltBrowserMainParts::MaybeClearCachedSplashFiles() {
  // If bad cached splash assets crash Cobalt, the app cannot launch at all.
  // Finch turns into crash safe mode but only lasts one launch, after which the
  // regular config reads the same file again. So clear the cached splash assets
  // in crash safe mode, whatever caused the crashes and regardless of
  // kEnableCachedSplashFile, as clearing is cheap.
  // TODO(b/576340659): Revisit this once the cached splash assets prove stable.
  if (!GlobalFeatures::GetInstance()
           ->experiment_config_manager()
           ->IsCrashSafeMode()) {
    return;
  }
  LOG(INFO) << "Clearing cached splash assets in Finch's crash safe mode.";
  content::ClearCachedSplashFiles(
      browser_context(),
      content::H5vccSchemeURLLoaderFactory::GetSplashDomain());
}

void CobaltBrowserMainParts::PostOrRunIfStorageMigrationFinished(
    base::OnceClosure task) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  CHECK(sequence_checker_.CalledOnValidSequence());
  if (!migration_finished_) {
    LOG(INFO) << "Deferring launchShell until migration finishes.";
    CHECK(!pending_task_) << "Only one storage migration task is supported.";
    pending_task_ = std::move(task);
  } else {
    LOG(INFO) << "Migration already finished, running launchShell "
                 "immediately.";
    std::move(task).Run();
  }
}

void CobaltBrowserMainParts::PostMainMessageLoopRun() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  weak_ptr_factory_.InvalidateWeakPtrs();
  pending_task_.Reset();
  FinishPendingInitialWindow();
#if BUILDFLAG(IS_STARBOARD)
  // Must go before the base class resets the browser context. Posts a final
  // BLOCK_SHUTDOWN write if an initial snapshot completed and edits remain.
  legacy_storage_writer_.reset();
#endif  // BUILDFLAG(IS_STARBOARD)
  if (browser_client_) {
    if (auto* flusher = browser_client_->stability_pma_flush_controller()) {
      flusher->StopAndFlush();
    }
    browser_client_->CancelDeferredAfterStartupTasks();
  }
#if BUILDFLAG(IS_ANDROID)
  android_os_signal_evaluator_.reset();
#endif
#if BUILDFLAG(IS_STARBOARD)
  starboard_os_signal_evaluator_.reset();
#endif
#if BUILDFLAG(IS_STARBOARD) || BUILDFLAG(IS_ANDROID)
  memory_pressure_monitor_.reset();
#endif
  ShellBrowserMainParts::PostMainMessageLoopRun();
}

void CobaltBrowserMainParts::PostDestroyThreads() {
  if (browser_client_) {
    browser_client_->DestroyStabilityPmaFlushController();
#if BUILDFLAG(IS_ANDROID)
    browser_client_->ReleaseThreadPoolBestEffortFence();
#endif  // BUILDFLAG(IS_ANDROID)
  }
  GlobalFeatures::GetInstance()->Shutdown();
  ShellBrowserMainParts::PostDestroyThreads();
}

void CobaltBrowserMainParts::SetupMetrics() {
  metrics::MetricsService* metrics =
      GlobalFeatures::GetInstance()->metrics_service();
#if !BUILDFLAG(IS_IOS)
  if (IsStabilityPmaPeriodicFlushEnabled()) {
    // Must be registered while MetricsService is still in CONSTRUCTED state,
    // before InitializeMetricsRecordingState() registers FieldTrialsProvider
    // and transitions to INITIALIZED.
    metrics->RegisterMetricsProvider(
        std::make_unique<StabilityPmaMetricsProvider>());
  }
#endif  // !BUILDFLAG(IS_IOS)
  metrics->InitializeMetricsRecordingState();
  LOG(INFO) << "Cobalt Metrics Service initialized.";
}

void CobaltBrowserMainParts::StartMetricsRecording() {
  // This call kicks off the whole metric recording flow. It sets a timer and
  // periodically triggers a UMA payload to be handled by the logs uploader.
  // Note, "may_upload" is always true but reporting itself can be disabled and
  // no uploads are sent.
  GlobalFeatures::GetInstance()
      ->metrics_services_manager()
      ->UpdateUploadPermissions(true);
  LOG(INFO) << "Metrics Service is now running/recording.";
}

#if BUILDFLAG(IS_ANDROIDTV)
void CobaltBrowserMainParts::PostCreateThreads() {
  // TODO(cobalt, b/383301493): this looks like a reasonable stage at which to
  // register these interfaces and it seems to work. But we may want to
  // consider if there's a more suitable stage.
  RegisterCobaltJavaMojoInterfaces();
  ShellBrowserMainParts::PostCreateThreads();
}
#endif  // BUILDFLAG(IS_ANDROIDTV)

#if BUILDFLAG(IS_LINUX)
void CobaltBrowserMainParts::PostCreateMainMessageLoop() {
  // Set up crypt config. This needs to be done before anything starts the
  // network service, as the raw encryption key needs to be shared with the
  // network service for encrypted cookie storage.
  // Chrome OS does not need a crypt config as its user data directories are
  // already encrypted and none of the true encryption backends used by
  // desktop Linux are available on Chrome OS anyway.
  std::unique_ptr<os_crypt::Config> config =
      std::make_unique<os_crypt::Config>();
  // Forward the product name
  config->product_name = "Cobalt";
  // OSCrypt can be disabled in a special settings file.
  config->should_use_preference = false;
  base::PathService::Get(content::SHELL_DIR_USER_DATA, &config->user_data_path);
  OSCrypt::SetConfig(std::move(config));
  ShellBrowserMainParts::PostCreateMainMessageLoop();
}
#endif  // BUILDFLAG(IS_LINUX)

}  // namespace cobalt
