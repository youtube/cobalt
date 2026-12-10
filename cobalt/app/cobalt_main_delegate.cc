// Copyright 2024 The Cobalt Authors. All Rights Reserved.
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

#include "cobalt/app/cobalt_main_delegate.h"

#include <memory>
#include <optional>
#include <utility>
#include <variant>

#include "base/check_op.h"
#include "base/command_line.h"
#include "base/feature_list.h"
#include "base/process/current_process.h"
#include "base/strings/string_number_conversions.h"
#include "base/threading/hang_watcher.h"
#include "base/time/time.h"
#include "build/buildflag.h"
#include "cobalt/browser/cobalt_content_browser_client.h"
#include "cobalt/browser/features.h"
#include "cobalt/build/configs/buildflags.h"
#include "cobalt/common/cobalt_thread_checker.h"
#include "cobalt/shell/app/shell_main_delegate.h"
#include "cobalt/shell/browser/splash_screen_metrics.h"
#include "cobalt/utility/cobalt_content_utility_client.h"
#include "content/public/browser/browser_main_runner.h"
#include "content/public/browser/content_browser_client.h"
#include "content/public/common/main_function_params.h"
#include "content/public/gpu/content_gpu_client.h"
#include "content/public/renderer/content_renderer_client.h"

#if BUILDFLAG(IS_STARBOARD) || BUILDFLAG(IS_ANDROIDTV)
#include "cobalt/browser/hang_watcher_delegate_impl.h"
#endif
#if !BUILDFLAG(IS_COBALT_HERMETIC_BUILD)
#include "cobalt/app/cobalt_crash_reporter_client.h"
#include "components/crash/core/app/crashpad.h"  // nogncheck
#endif  // !BUILDFLAG(IS_COBALT_HERMETIC_BUILD)
#include "cobalt/gpu/cobalt_content_gpu_client.h"
#include "cobalt/renderer/cobalt_content_renderer_client.h"
#include "components/memory_system/initializer.h"
#include "components/memory_system/parameters.h"
#include "content/public/app/initialize_mojo_core.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/common/content_switches.h"
#include "gpu/command_buffer/service/gpu_switches.h"
#include "gpu/config/gpu_finch_features.h"
#if BUILDFLAG(IS_ANDROIDTV)
#include "starboard/android/shared/starboard_bridge.h"
#include "starboard/crashpad_wrapper/native_stability_reader.h"  // nogncheck
#include "starboard/extension/native_stability.h"
#include "starboard/system.h"
#endif

#if BUILDFLAG(IS_POSIX) && !BUILDFLAG(IS_ANDROID)
#include "base/base_switches.h"
#include "v8/include/v8-wasm-trap-handler-posix.h"
#endif

#if !BUILDFLAG(IS_ANDROID)
#include "starboard/configuration_constants.h"
#endif

#if BUILDFLAG(IS_STARBOARD)
#include "base/debug/dump_without_crashing.h"
#include "starboard/extension/crash_handler.h"
#include "starboard/system.h"
#endif

#if BUILDFLAG(USE_EVERGREEN) && BUILDFLAG(USE_CRASHPAD_OPTION_A)
#include <stdlib.h>
#include <unistd.h>

#include <thread>

#include "base/files/file_path.h"
#include "base/strings/string_number_conversions.h"
#include "cobalt/browser/cobalt_crash_annotations.h"             // nogncheck
#include "starboard/crashpad_wrapper/native_stability_reader.h"  // nogncheck
#include "starboard/extension/crashpad_launcher.h"
#include "starboard/extension/native_stability.h"
#include "third_party/crashpad/crashpad/client/annotation_list.h"  // nogncheck
#include "third_party/crashpad/crashpad/client/crash_report_database.h"  // nogncheck
#include "third_party/crashpad/crashpad/client/settings.h"  // nogncheck
#include "third_party/crashpad/crashpad/util/misc/capture_context.h"  // nogncheck
#endif

namespace cobalt {

#if BUILDFLAG(IS_ANDROIDTV)
namespace {

int ReadNativeStabilityReports(SbNativeStabilityReport* reports,
                               int max_num_reports) {
  std::optional<base::FilePath> database_path =
      crash_reporter::GetCrashpadDatabasePath();
  if (!database_path.has_value()) {
    return -1;
  }
  return crashpad::ReadReportsFromDatabase(*database_path, reports,
                                           max_num_reports);
}

}  // namespace
#endif  // BUILDFLAG(IS_ANDROIDTV)

#if BUILDFLAG(USE_EVERGREEN) && BUILDFLAG(USE_CRASHPAD_OPTION_A)
namespace {

const CobaltExtensionCrashpadLauncherApi* GetCrashpadLauncherExtension() {
  auto* ext = static_cast<const CobaltExtensionCrashpadLauncherApi*>(
      SbSystemGetExtension(kCobaltExtensionCrashpadLauncherName));
  if (ext && strcmp(ext->name, kCobaltExtensionCrashpadLauncherName) == 0 &&
      ext->version >= 1) {
    return ext;
  }
  return nullptr;
}

bool CobaltSetCrashpadAnnotation(const char* key, const char* value) {
  if (!key || !value) {
    return false;
  }
  cobalt::browser::CobaltCrashAnnotations::GetInstance()->SetAnnotation(key,
                                                                        value);
  return true;
}

void CobaltDumpWithoutCrashing() {
  const auto* launcher = GetCrashpadLauncherExtension();
  if (!launcher || !launcher->DumpWithoutCrashing) {
    return;
  }
  crashpad::NativeCPUContext context;
  crashpad::CaptureContext(&context);
  launcher->DumpWithoutCrashing(&context);
}

int CobaltReadNativeStabilityReports(SbNativeStabilityReport* reports,
                                     int max_num_reports) {
  const auto* launcher = GetCrashpadLauncherExtension();
  if (!launcher || !launcher->GetDatabasePath) {
    return -1;
  }
  char db_path[4096];
  if (!launcher->GetDatabasePath(db_path, sizeof(db_path))) {
    return -1;
  }
  return crashpad::ReadReportsFromDatabase(base::FilePath(db_path), reports,
                                           max_num_reports);
}

// Detects the Starboard CrashpadLauncher extension (Option A prototype). When
// present, Cobalt owns CrashpadInfo annotations, database initialization, and
// ReadReports using modern //base + upstream Crashpad client code, delegating
// handler launch to Starboard. When absent (Starboard 18 or older), Cobalt
// falls back to the legacy Starboard-owned CrashHandler and NativeStability
// extensions unchanged.
void InitializeEvergreenCrashpadClient() {
  const auto* launcher = GetCrashpadLauncherExtension();
  if (!launcher) {
    return;
  }

  // Register libcobalt's AnnotationList in CrashpadInfo so
  // ModuleSnapshotEvergreen discovers our runtime annotations at crash time.
  crashpad::AnnotationList::Register();

  if (launcher->GetDatabasePath) {
    char db_path[4096];
    if (launcher->GetDatabasePath(db_path, sizeof(db_path))) {
      std::unique_ptr<crashpad::CrashReportDatabase> database =
          crashpad::CrashReportDatabase::Initialize(base::FilePath(db_path));
      if (database && database->GetSettings()) {
        // PROTOTYPE ONLY: Keep uploads disabled during local prototype runs so
        // test minidumps stay in the local database and are not uploaded to
        // staging_report. Production should call SetUploadsEnabled(true).
        database->GetSettings()->SetUploadsEnabled(false);
      } else {
        LOG(ERROR) << "Failed to initialize Crashpad database at " << db_path;
      }
    }
  }

  auto* crash_handler = static_cast<const CobaltExtensionCrashHandlerApi*>(
      SbSystemGetExtension(kCobaltExtensionCrashHandlerName));
  if (crash_handler && crash_handler->version >= 3 &&
      crash_handler->RegisterSetStringCallback) {
    crash_handler->RegisterSetStringCallback(&CobaltSetCrashpadAnnotation);
  }
  if (crash_handler && crash_handler->version >= 4 &&
      crash_handler->RegisterDumpWithoutCrashingCallback) {
    crash_handler->RegisterDumpWithoutCrashingCallback(
        &CobaltDumpWithoutCrashing);
  }

  auto* native_stability =
      static_cast<const StarboardExtensionNativeStabilityApi*>(
          SbSystemGetExtension(kStarboardExtensionNativeStabilityName));
  if (native_stability && native_stability->version >= 1 &&
      native_stability->RegisterReadReportsCallback) {
    native_stability->RegisterReadReportsCallback(
        &CobaltReadNativeStabilityReports);
  }
}

}  // namespace
#endif  // BUILDFLAG(USE_EVERGREEN) && BUILDFLAG(USE_CRASHPAD_OPTION_A)

CobaltMainDelegate::CobaltMainDelegate(std::optional<int64_t> startup_timestamp,
                                       const char* initial_deep_link,
                                       bool is_content_browsertests,
                                       bool is_visible)
    : content::ShellMainDelegate(),
      startup_timestamp_(startup_timestamp),
      is_visible_(is_visible),
      deep_link_(initial_deep_link ? initial_deep_link : "") {
  // The startup timeline is measured from here, the earliest point in native
  // code that all platforms share. `startup_timestamp` isn't used, as it's
  // unset on Android and taken at different points on other platforms.
  content::SplashScreenMetrics::SetAppStartTime(base::TimeTicks::Now());
  is_content_browsertests_ = is_content_browsertests;
  CHECK_CALLED_ON_VALID_THREAD(thread_checker_);
}

CobaltMainDelegate::~CobaltMainDelegate() {
  CHECK_CALLED_ON_VALID_THREAD(thread_checker_);
}

#if BUILDFLAG(IS_STARBOARD)
// static
void CobaltMainDelegate::ApplyPreloadGpuShaderDiskCache(
    base::CommandLine* command_line,
    bool is_visible,
    std::optional<CobaltContentBrowserClient::CacheQuotas> resolved_quotas) {
  // Preload launches compile the startup shaders off the user's path.
  if (is_visible ||
      command_line->HasSwitch(switches::kDisablePreloadGpuShaderDiskCache)) {
    return;
  }
  command_line->RemoveSwitch(switches::kDisableGpuShaderDiskCache);
  // GrShaderCache only.
  command_line->AppendSwitch(switches::kGpuShaderDiskCacheGrOnly);
  // Chromium's gpu::GetDefaultGpuDiskCacheSize() reads --gpu-disk-cache-size-kb
  // directly from the process command line rather than querying
  // ContentBrowserClient. Rewrite the switch with the resolved quota (for
  // example, resetting an absent, over-budget, or invalid value to 2048 KB so
  // Chromium does not fall back to its 6 MiB default).
  const CobaltContentBrowserClient::CacheQuotas quotas =
      resolved_quotas.has_value()
          ? *resolved_quotas
          : CobaltContentBrowserClient::ResolveCacheQuotas(
                kSbMaxSystemPathCacheDirectorySize, is_visible, *command_line);
  const uint32_t gpu_kb = quotas.gpu_shader_cache_bytes / 1024;
  command_line->RemoveSwitch(switches::kGpuDiskCacheSizeKB);
  command_line->AppendSwitchASCII(switches::kGpuDiskCacheSizeKB,
                                  base::NumberToString(gpu_kb));
}
#endif  // BUILDFLAG(IS_STARBOARD)

std::optional<int> CobaltMainDelegate::BasicStartupComplete() {
  CHECK_CALLED_ON_VALID_THREAD(thread_checker_);
#if BUILDFLAG(IS_ANDROIDTV)
  starboard::StarboardBridge::GetInstance()->SetStartupMilestone(14);
#endif
  base::CommandLine* cl = base::CommandLine::ForCurrentProcess();
  cl->AppendSwitch(switches::kEnableAggressiveDOMStorageFlushing);
  // Disabled unconditionally here, exactly as before kCobaltGpuShaderDiskCache
  // existed, so the control arm is unchanged. PostEarlyInitialization() removes
  // the switch again only when the feature is enabled or, on Starboard, for
  // preload launches.
  cl->AppendSwitch(switches::kDisableGpuShaderDiskCache);
#if BUILDFLAG(USE_EVERGREEN) && BUILDFLAG(USE_CRASHPAD_OPTION_A)
  InitializeEvergreenCrashpadClient();
#endif
  return content::ShellMainDelegate::BasicStartupComplete();
}

content::ContentBrowserClient*
CobaltMainDelegate::CreateContentBrowserClient() {
  browser_client_ = std::make_unique<CobaltContentBrowserClient>(
      startup_timestamp_, deep_link_, is_visible_);
  return browser_client_.get();
}

content::ContentGpuClient* CobaltMainDelegate::CreateContentGpuClient() {
  CHECK_CALLED_ON_VALID_THREAD(thread_checker_);
  gpu_client_ = std::make_unique<CobaltContentGpuClient>();
  return gpu_client_.get();
}

content::ContentRendererClient*
CobaltMainDelegate::CreateContentRendererClient() {
  CHECK_CALLED_ON_VALID_THREAD(thread_checker_);
  renderer_client_ = std::make_unique<CobaltContentRendererClient>();
  return renderer_client_.get();
}

content::ContentUtilityClient*
CobaltMainDelegate::CreateContentUtilityClient() {
  CHECK_CALLED_ON_VALID_THREAD(thread_checker_);
  utility_client_ = std::make_unique<CobaltContentUtilityClient>();
  return utility_client_.get();
}

std::optional<int> CobaltMainDelegate::PostEarlyInitialization(
    InvokedIn invoked_in) {
  CHECK_CALLED_ON_VALID_THREAD(thread_checker_);
#if BUILDFLAG(IS_ANDROIDTV)
  starboard::StarboardBridge::GetInstance()->SetStartupMilestone(15);
#endif
  content::RenderFrameHost::AllowInjectingJavaScript();

  if (!ShouldCreateFeatureList(invoked_in)) {
    // Apply field trial testing configuration since content did not.
    browser_client_->CreateFeatureListAndFieldTrials();
  }

#if BUILDFLAG(IS_ANDROID)
  // Treatment arm only: re-enable the GPU shader disk cache that
  // BasicStartupComplete() disabled, now that the FeatureList exists and before
  // anything reads the switch (GpuDiskCacheFactory, GpuProcessHost,
  // RenderProcessHost all run later). With the feature off, nothing here runs
  // and the switch stays exactly where it has always been.
  if (base::FeatureList::IsEnabled(::features::kCobaltGpuShaderDiskCache)) {
    base::CommandLine::ForCurrentProcess()->RemoveSwitch(
        switches::kDisableGpuShaderDiskCache);
  }
#else
  // PostEarlyInitialization() also runs in child processes (where
  // browser_client_ is null). In the browser process, resolve quotas once
  // (logging any warnings/errors) and cache the pre-mutation result before
  // Starboard's ApplyPreloadGpuShaderDiskCache() rewrites
  // --gpu-disk-cache-size-kb so later browser-side quota readers and startup
  // UMAs observe the same allocation result.
  std::optional<CobaltContentBrowserClient::CacheQuotas> startup_quotas;
  if (browser_client_) {
    startup_quotas = CobaltContentBrowserClient::ResolveCacheQuotas(
        kSbMaxSystemPathCacheDirectorySize, is_visible_,
        *base::CommandLine::ForCurrentProcess(),
        /*log_warnings_and_errors=*/true);
    browser_client_->SetStartupCacheQuotas(*startup_quotas);
  }
#if BUILDFLAG(IS_STARBOARD)
  ApplyPreloadGpuShaderDiskCache(base::CommandLine::ForCurrentProcess(),
                                 is_visible_, startup_quotas);
#endif  // BUILDFLAG(IS_STARBOARD)
#endif  // BUILDFLAG(IS_ANDROID)

  if (!ShouldInitializeMojo(invoked_in)) {
    content::InitializeMojoCore();
  }

  InitializeHangWatcher();

#if BUILDFLAG(USE_EVERGREEN) && BUILDFLAG(USE_CRASHPAD_OPTION_A)
  // PROTOTYPE ONLY: CLI triggers for verifying Option A end-to-end against
  // real libcobalt.so.
  {
    const base::CommandLine* cmd = base::CommandLine::ForCurrentProcess();
    if (cmd->HasSwitch("crashpad_option_a_dump_without_crashing")) {
      auto* crash_handler = static_cast<const CobaltExtensionCrashHandlerApi*>(
          SbSystemGetExtension(kCobaltExtensionCrashHandlerName));
      if (crash_handler && crash_handler->version >= 2 &&
          crash_handler->SetString) {
        crash_handler->SetString(kNativeStabilityHangUuidKey,
                                 "11111111-2222-3333-4444-555555555555");
        crash_handler->SetString("cobalt_option_a_probe",
                                 "from_libcobalt_crashpad_info");
      }
      LOG(INFO) << "PROTOTYPE ONLY: Triggering DumpWithoutCrashing from "
                   "libcobalt.so";
      base::debug::DumpWithoutCrashing();

      auto* native_stability =
          static_cast<const StarboardExtensionNativeStabilityApi*>(
              SbSystemGetExtension(kStarboardExtensionNativeStabilityName));
      if (native_stability && native_stability->version >= 1 &&
          native_stability->ReadReports) {
        SbNativeStabilityReport reports[16] = {};
        int count = native_stability->ReadReports(reports, 16);
        LOG(INFO) << "PROTOTYPE ONLY: NativeStability::ReadReports returned "
                  << count << " report(s)";
        for (int i = 0; i < count; ++i) {
          LOG(INFO) << "PROTOTYPE ONLY:   Report[" << i
                    << "]: uuid=" << reports[i].native_stability_event_uuid
                    << " type=" << static_cast<int>(reports[i].report_type)
                    << " time=" << reports[i].event_time_s;
        }
      }
      _exit(0);
    }

    if (cmd->HasSwitch("crashpad_option_a_crash_in_libcobalt")) {
      int delay_sec = 3;
      std::string val =
          cmd->GetSwitchValueASCII("crashpad_option_a_crash_in_libcobalt");
      if (!val.empty()) {
        base::StringToInt(val, &delay_sec);
      }
      auto* crash_handler = static_cast<const CobaltExtensionCrashHandlerApi*>(
          SbSystemGetExtension(kCobaltExtensionCrashHandlerName));
      if (crash_handler && crash_handler->version >= 2 &&
          crash_handler->SetString) {
        crash_handler->SetString("cobalt_option_a_probe",
                                 "from_libcobalt_crashpad_info");
      }
      LOG(INFO) << "PROTOTYPE ONLY: Scheduling SIGSEGV in libcobalt.so in "
                << delay_sec << "s";
      std::thread([delay_sec]() {
        if (delay_sec > 0) {
          sleep(static_cast<unsigned int>(delay_sec));
        }
        LOG(INFO) << "PROTOTYPE ONLY: Triggering SIGSEGV inside libcobalt.so";
        volatile int* null_ptr = nullptr;
        *null_ptr = 42;
      }).detach();
    }
  }
#endif  // BUILDFLAG(USE_EVERGREEN) && BUILDFLAG(USE_CRASHPAD_OPTION_A)

#if BUILDFLAG(IS_STARBOARD) || BUILDFLAG(IS_ANDROIDTV)
  // This delegate is for reading the flag value and updates the configuration.
  cobalt::browser::CobaltHangWatcherDelegate::Initialize();
#endif

  const std::string process_type =
      base::CommandLine::ForCurrentProcess()->GetSwitchValueASCII(
          switches::kProcessType);

  // ShellMainDelegate has GWP-ASan as well as Profiling Client disabled.
  // Consequently, we provide no parameters for these two. The memory_system
  // includes the PoissonAllocationSampler dynamically only if the Profiling
  // Client is enabled. However, we are not sure if this is the only user of
  // PoissonAllocationSampler in the ContentShell. Therefore, enforce inclusion
  // at the moment.
  //
  // TODO(https://crbug.com/1411454): Clarify which users of
  // PoissonAllocationSampler we have in the ContentShell. Do we really need to
  // enforce it?
  memory_system::Initializer()
      .SetDispatcherParameters(
          memory_system::DispatcherParameters::
              PoissonAllocationSamplerInclusion::kEnforce,
          memory_system::DispatcherParameters::
              AllocationTraceRecorderInclusion::kIgnore,
          process_type,
          base::FeatureList::IsEnabled(
              cobalt::features::kCobaltMemoryAttributionManager)
              ? memory_system::CobaltMemoryAttributionInclusion::kInclude
              : memory_system::CobaltMemoryAttributionInclusion::kDoNotInclude)
      .Initialize(memory_system_);

  return std::nullopt;
}

std::variant<int, content::MainFunctionParams> CobaltMainDelegate::RunProcess(
    const std::string& process_type,
    content::MainFunctionParams main_function_params) {
  CHECK_CALLED_ON_VALID_THREAD(thread_checker_);
#if BUILDFLAG(IS_ANDROIDTV)
  starboard::StarboardBridge::GetInstance()->SetStartupMilestone(16);
#endif
  // For non-browser process, return and have the caller run the main loop.
  if (!process_type.empty()) {
    return std::move(main_function_params);
  }

  base::CurrentProcess::GetInstance().SetProcessType(
      base::CurrentProcessType::PROCESS_BROWSER);

  main_runner_ = content::BrowserMainRunner::Create();

  // In browser tests, the |main_function_params| contains a |ui_task| which
  // will execute the testing. The task will be executed synchronously inside
  // Initialize() so we don't depend on the BrowserMainRunner being Run().
  int initialize_exit_code =
      main_runner_->Initialize(std::move(main_function_params));
  DCHECK_LT(initialize_exit_code, 0)
      << "BrowserMainRunner::Initialize failed in ShellMainDelegate";

  // Return 0 as BrowserMain() should not be called after this, bounce up to
  // the system message loop for ContentShell, and we're already done thanks
  // to the |ui_task| for browser tests.
  return 0;
}

#if !BUILDFLAG(IS_COBALT_HERMETIC_BUILD)
void CobaltMainDelegate::PreSandboxStartup() {
#if BUILDFLAG(IS_ANDROIDTV) || BUILDFLAG(IS_IOS_TVOS)
  const bool initialize_crashpad = true;
#else
  const bool initialize_crashpad =
      base::CommandLine::ForCurrentProcess()->HasSwitch(
          switches::kEnableCrashReporter);
#endif  // BUILDFLAG(IS_ANDROIDTV) || BUILDFLAG(IS_IOS_TVOS)

  if (initialize_crashpad) {
    const std::string process_type =
        base::CommandLine::ForCurrentProcess()->GetSwitchValueASCII(
            switches::kProcessType);
    CobaltCrashReporterClient::Create();
    if (process_type != switches::kZygoteProcess) {
      crash_reporter::InitializeCrashpad(process_type.empty(), process_type);
      crash_reporter::SetUploadConsent(true);
#if BUILDFLAG(IS_ANDROIDTV)
      // On 3P (Evergreen), the callback is registered by the Starboard-only
      // Crashpad wrapper module (//starboard/crashpad_wrapper).
      if (process_type.empty()) {
        auto* native_stability_extension =
            static_cast<const StarboardExtensionNativeStabilityApi*>(
                SbSystemGetExtension(kStarboardExtensionNativeStabilityName));
        if (native_stability_extension &&
            native_stability_extension->version >= 1 &&
            native_stability_extension->RegisterReadReportsCallback) {
          native_stability_extension->RegisterReadReportsCallback(
              &ReadNativeStabilityReports);
        }
      }
#endif  // BUILDFLAG(IS_ANDROIDTV)
#if BUILDFLAG(IS_LINUX)
      crash_reporter::SetFirstChanceExceptionHandler(
          v8::TryHandleWebAssemblyTrapPosix);
#endif
    }
  }

  ShellMainDelegate::PreSandboxStartup();
}
#endif  // !BUILDFLAG(IS_COBALT_HERMETIC_BUILD)

void CobaltMainDelegate::Shutdown() {
  CHECK_CALLED_ON_VALID_THREAD(thread_checker_);
  if (main_runner_) {
    main_runner_->Shutdown();
  }
}

void CobaltMainDelegate::InitializeHangWatcher() {
  CHECK_CALLED_ON_VALID_THREAD(thread_checker_);
  const base::CommandLine* const command_line =
      base::CommandLine::ForCurrentProcess();
  std::string process_type =
      command_line->GetSwitchValueASCII(switches::kProcessType);

  // In single-process mode it's always kBrowserProcess.
  base::HangWatcher::ProcessType hang_watcher_process_type;
  if (process_type.empty()) {
    hang_watcher_process_type = base::HangWatcher::ProcessType::kBrowserProcess;
  } else if (process_type == switches::kGpuProcess) {
    hang_watcher_process_type = base::HangWatcher::ProcessType::kGPUProcess;
  } else if (process_type == switches::kRendererProcess) {
    hang_watcher_process_type =
        base::HangWatcher::ProcessType::kRendererProcess;
  } else if (process_type == switches::kUtilityProcess) {
    hang_watcher_process_type = base::HangWatcher::ProcessType::kUtilityProcess;
  } else {
    hang_watcher_process_type = base::HangWatcher::ProcessType::kUnknownProcess;
  }
  const bool emit_crashes = false;

  base::HangWatcher::InitializeOnMainThread(hang_watcher_process_type,
                                            emit_crashes);

#if BUILDFLAG(IS_STARBOARD)
  auto* crash_handler_extension =
      static_cast<const CobaltExtensionCrashHandlerApi*>(
          SbSystemGetExtension(kCobaltExtensionCrashHandlerName));
  if (crash_handler_extension && crash_handler_extension->version >= 4 &&
      crash_handler_extension->DumpWithoutCrashing) {
    // For Evergreen builds we do not currently link the Crashpad client
    // library into the hermetic libcobalt shared library. So, we leverage a
    // Starboard extension to tunnel the request for Crashpad to dump without
    // crashing.
    base::debug::SetDumpWithoutCrashingFunction(
        crash_handler_extension->DumpWithoutCrashing);
  }
#endif
}
}  // namespace cobalt
