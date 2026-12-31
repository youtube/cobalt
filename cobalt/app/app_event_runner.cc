// Copyright 2026 The Cobalt Authors. All Rights Reserved.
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

#include "cobalt/app/app_event_runner.h"

#include <array>
#include <cstddef>
#include <cstdio>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "base/allocator/partition_allocator/src/partition_alloc/memory_reclaimer.h"
#include "base/at_exit.h"
#include "base/cancelable_callback.h"
#include "base/command_line.h"
#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/logging.h"
#include "base/memory/memory_pressure_listener.h"
#include "base/metrics/histogram_functions.h"
#include "base/no_destructor.h"
#include "base/run_loop.h"
#include "base/synchronization/lock.h"
#include "base/task/sequenced_task_runner.h"
#include "base/threading/platform_thread.h"
#include "base/threading/thread_restrictions.h"
#include "base/time/time.h"
#include "build/build_config.h"
#include "cobalt/app/app_event_delegate.h"
#include "cobalt/shell/common/shell_switches.h"

#if BUILDFLAG(USE_EVERGREEN)
#include "cobalt/updater/updater_module.h"
#endif
#include "cobalt/browser/cobalt_browser_main_parts.h"
#include "cobalt/browser/cobalt_content_browser_client.h"
#include "cobalt/browser/h5vcc_accessibility/h5vcc_accessibility_manager.h"
#include "cobalt/browser/h5vcc_memory/low_memory_manager.h"
#include "cobalt/browser/h5vcc_runtime/deep_link_manager.h"
#include "cobalt/browser/lifecycle/cobalt_lifecycle_manager.h"
#include "cobalt/shell/browser/shell.h"
#include "cobalt/shell/browser/shell_platform_delegate.h"
#include "content/public/app/content_main.h"
#include "content/public/app/content_main_runner.h"
#include "content/public/browser/browser_thread.h"
#include "content/public/browser/network_service_instance.h"
#include "net/base/network_change_notifier_passive.h"

#if BUILDFLAG(IS_STARBOARD)
#include "base/feature_list.h"
#include "base/features.h"
#include "cobalt/app/cobalt_switch_defaults.h"
#include "cobalt/memory/starboard_os_signal_evaluator.h"
#include "cobalt/renderer/renderer_thread_parker.h"
#include "services/device/time_zone_monitor/time_zone_monitor_starboard.h"
#include "ui/ozone/platform/starboard/platform_event_source_starboard.h"
#endif

#if BUILDFLAG(USE_EVERGREEN)
#include "cobalt/browser/loader_app_metrics.h"
#endif

namespace cobalt {

namespace {
// A timeout of 2 seconds was chosen to be long enough to allow for any
// normal operations to complete, but short enough to avoid unnecessary
// user-perceived delays.
constexpr base::TimeDelta kTransitionTimeout = base::Seconds(2);
// Bounds how long Start/Reveal wait for deferred initial window creation while
// startup storage migration and rollback reconciliation finish.
constexpr base::TimeDelta kInitialWindowTimeout = base::Seconds(10);

#if BUILDFLAG(IS_STARBOARD)
// How long teardown waits for the in-process renderer main thread to park.
// In testing the thread parked well within this. The limit is kept short so
// that a thread that cannot park does not delay shutdown for long.
constexpr base::TimeDelta kRendererParkTimeout = base::Seconds(1);
#endif  // BUILDFLAG(IS_STARBOARD)

void RunLocalLowMemoryReclaim() {
  // Forward event to JavaScript layer via LowMemoryManager before
  // reclaiming memory.
  cobalt::browser::LowMemoryManager::GetInstance()->OnLowMemory();

  // Chromium internally calls Reclaim/ReclaimNormal at regular interval
  // to claim free memory. Using ReclaimAll is more aggressive.
  ::partition_alloc::MemoryReclaimer::Instance()->ReclaimAll();
}
}  // namespace

namespace {
content::ContentMainRunner* GetContentMainRunner() {
  static base::NoDestructor<std::unique_ptr<content::ContentMainRunner>>
      main_runner{content::ContentMainRunner::Create()};
  return main_runner->get();
}
}  // namespace

class AppEventRunnerImpl : public AppEventRunner,
                           public CobaltLifecycleManagerObserver {
 public:
  AppEventRunnerImpl() {
    CobaltLifecycleManager::GetInstance()->AddObserver(this);
  }
  ~AppEventRunnerImpl() override {
    CobaltLifecycleManager::GetInstance()->RemoveObserver(this);
  }

  PendingAck pending_ack() const override {
    base::AutoLock lock(lock_);
    return pending_ack_;
  }

  bool HasValidPlatformWindow() const override {
    return content::Shell::GetPlatform()->HasPlatformWindow();
  }

  void WaitForPendingInitialWindow() override {
    auto* client = cobalt::CobaltContentBrowserClient::Get();
    if (!client) {
      return;
    }
    auto* main_parts = static_cast<cobalt::CobaltBrowserMainParts*>(
        client->shell_browser_main_parts());
    if (!main_parts || !main_parts->has_pending_initial_window()) {
      return;
    }
    base::ScopedAllowBaseSyncPrimitivesOutsideBlockingScope allow_blocking;
    base::RunLoop run_loop(base::RunLoop::Type::kNestableTasksAllowed);
    bool completed = false;
    base::CancelableOnceClosure on_window_created(base::BindOnce(
        [](bool* completed, base::OnceClosure quit) {
          *completed = true;
          std::move(quit).Run();
        },
        &completed, run_loop.QuitClosure()));
    main_parts->SetInitialWindowCreatedCallback(on_window_created.callback());
    base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
        FROM_HERE, run_loop.QuitClosure(), kInitialWindowTimeout);
    run_loop.Run();
    if (!completed) {
      LOG(WARNING) << "Timed out waiting for pending initial window after "
                   << kInitialWindowTimeout.InMilliseconds() << " ms.";
    }
  }

  void InitializeSystem() override {
#if !BUILDFLAG(IS_ANDROID)
    exit_manager_ = std::make_unique<base::AtExitManager>();
#endif
  }

  void CreateMainDelegate(std::optional<int64_t> startup_timestamp,
                          bool is_visible,
                          const char* initial_deep_link) override {
    content_main_delegate_ = std::make_unique<cobalt::CobaltMainDelegate>(
        startup_timestamp, initial_deep_link,
        false /* is_content_browsertests */, is_visible);
  }

  std::vector<content::WebContents*> GetWebContents() override {
    std::vector<content::WebContents*> result;
    for (auto* shell : content::Shell::windows()) {
      result.push_back(shell->web_contents());
    }
    return result;
  }

  cobalt::CobaltMainDelegate* GetMainDelegate() override {
    return content_main_delegate_.get();
  }

  void DoStart(const SbEvent* event) override {
    SbEventStartData* data = static_cast<SbEventStartData*>(event->data);
    InitializeSystem();
#if BUILDFLAG(IS_STARBOARD)
    platform_event_source_ =
        std::make_unique<ui::PlatformEventSourceStarboard>();
#endif

    if (data) {
      Run(event->timestamp, is_visible(), data->argument_count,
          const_cast<const char**>(data->argument_values), data->link);
    } else {
      Run(event->timestamp, is_visible(), 0, nullptr, nullptr);
    }

#if BUILDFLAG(USE_EVERGREEN)
    // Log Loader App Metrics.
    cobalt::browser::RecordLoaderAppMetrics();
#endif
  }

  void DoStop() override {
    base::ScopedAllowBaseSyncPrimitivesOutsideBlockingScope allow_blocking;

#if BUILDFLAG(IS_STARBOARD)
    // The in-process renderer main thread is not joined during teardown, so
    // stop it from running more work before the objects it uses are destroyed.
    RequestRendererThreadPark();
#endif  // BUILDFLAG(IS_STARBOARD)

    content::Shell::OnStop();

    content::Shell::Shutdown();

    base::RunLoop().RunUntilIdle();

    if (content_main_delegate_) {
      content_main_delegate_->Shutdown();
    }

#if BUILDFLAG(IS_STARBOARD)
    // Wait here, not earlier: the shutdown above is what releases a renderer
    // that is blocked on the browser. On timeout, teardown proceeds anyway.
    if (!WaitUntilRendererThreadParked(kRendererParkTimeout)) {
      LOG(WARNING) << "Renderer main thread still busy after "
                   << kRendererParkTimeout.InMilliseconds()
                   << " ms; continuing teardown.";
    }
#endif  // BUILDFLAG(IS_STARBOARD)

#if !BUILDFLAG(IS_ANDROID)
    // Must be called after content_main_delegate_->Shutdown() to prevent
    // unregistering the main thread from the SequenceManager which
    // happens with the destruction of the BrowserTaskExecutor. If the order
    // is reversed the SequenceManager complains (fails DCHECK) that the
    // ContentMainRunnerImpl::Shutdown() is happening on the wrong thread as
    // no longer recognizes the main thread as a valid TaskEnvironment.
    if (main_runner_) {
      main_runner_->Shutdown();
    }
#endif

    // Flush all open stdio streams before the process exits.
    std::fflush(nullptr);

    // Destroy only after main_runner_/ContentMainRunnerImpl is shutdown
    // as the delegate is used internally.
    content_main_delegate_.reset();
    exit_manager_.reset();

#if BUILDFLAG(IS_STARBOARD)
    platform_event_source_.reset();
#endif
  }

  void DoBlur() override {
    content::Shell::OnBlur();
    auto* client = cobalt::CobaltContentBrowserClient::Get();
    if (client) {
      client->FlushCookiesAndLocalStorageOnPause();
    }
#if BUILDFLAG(IS_STARBOARD)
    if (platform_event_source_) {
      platform_event_source_->DispatchFocusEvent(false);
    }
#else
    // Other platforms route events differently, e.g. on AndroidTV
    // focus is handled natively via Activity and View lifecycle callbacks
    // (e.g. CobaltActivity.onResume) which propagate directly to Chromium's
    // WindowAndroid.
#endif
    WaitForAck(PendingAck::kBlur);
  }

  void DoFocus() override {
    if (auto* client = cobalt::CobaltContentBrowserClient::Get()) {
      client->ResumeStabilityPmaFlushTimer();
    }
#if BUILDFLAG(IS_STARBOARD)
    if (platform_event_source_) {
      platform_event_source_->DispatchFocusEvent(true);
    }
#else
    // On Android, focus is handled natively via Activity and View lifecycle
    // callbacks (e.g. CobaltActivity.onResume) which propagate directly to
    // Chromium's WindowAndroid.
#endif
    content::Shell::OnFocus();
  }

  void DoConceal() override {
    content::Shell::OnConceal();
    WaitForAck(PendingAck::kConceal);

    // Run memory pressure notification and partition alloc reclamation in a
    // posted task. This prevents slowing down the synchronous conceal step.
    // We are guaranteed that this task will be executed before any subsequent
    // DoFreeze() returns, because DoFreeze invokes a blocking RunLoop inside
    // WaitForAck(PendingAck::kCookieFlush) which will drain this task queue.
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE,
        base::BindOnce(
            [](AppEventRunner* runner) {
              DCHECK(!runner->is_visible());
              if (!runner->is_visible()) {
                base::MemoryPressureListener::NotifyMemoryPressure(
                    base::MemoryPressureListener::
                        MEMORY_PRESSURE_LEVEL_CRITICAL);
                // Chromium's memory pressure listeners are invoked
                // asynchronously on all threads. Explicitly calling
                // ReclaimAll here forces PartitionAlloc to
                // synchronously purge its thread caches for the main
                // thread right now, avoiding relying solely on the
                // asynchronous signal propagation.
                ::partition_alloc::MemoryReclaimer::Instance()->ReclaimAll();
              }
            },
            this));
  }

  void DoReveal() override {
    content::Shell::OnReveal();
    // Without a platform window, the frames can't become visible, so a reveal
    // ACK would never come. In that case AppEventDelegate conceals the
    // application again anyway.
    if (HasValidPlatformWindow()) {
      WaitForAck(PendingAck::kReveal);
    }
  }

  void DoFreeze(base::OnceClosure callback) override {
    content::Shell::OnFreeze();
    WaitForAck(PendingAck::kFreeze);
    WaitForAck(PendingAck::kCookieFlush);
    std::move(callback).Run();
#if BUILDFLAG(USE_EVERGREEN)
    cobalt::updater::UpdaterModule* updater_module =
        cobalt::updater::UpdaterModule::GetInstance();
    if (updater_module) {
      updater_module->Suspend();
    }
#endif
  }

  void DoUnfreeze() override {
    content::Shell::OnUnfreeze();
    WaitForAck(PendingAck::kUnfreeze);
#if BUILDFLAG(USE_EVERGREEN)
    cobalt::updater::UpdaterModule* updater_module =
        cobalt::updater::UpdaterModule::GetInstance();
    if (updater_module) {
      updater_module->Resume();
    }
#endif
  }

  void OnInput(const SbEvent* event) override {
    CHECK(is_running());
#if BUILDFLAG(IS_STARBOARD)
    if (platform_event_source_) {
      platform_event_source_->HandleEvent(event);
    }
#else
    // On Android, input is handled natively via standard View event listeners
    // (e.g. CobaltActivity.onKeyDown) which are converted directly to
    // Chromium Motion/KeyEvents.
#endif
  }

  void OnLink(const SbEvent* event) override {
    CHECK(is_running());
    auto link = static_cast<const char*>(event->data);
    if (link) {
      cobalt::browser::DeepLinkManager::GetInstance()->OnDeepLink(link);
    }
  }

  void OnLowMemory(const SbEvent* event) override {
    CHECK(is_running());
    {
      const base::TimeTicks now = base::TimeTicks::Now();
      base::AutoLock lock(low_memory_lock_);
      if (!last_low_memory_time_.is_null()) {
        base::UmaHistogramCustomTimes(
            "Cobalt.Memory.StarboardLowMemoryInterval",
            now - last_low_memory_time_, base::Milliseconds(100),
            base::Minutes(10), 50);
      }
      last_low_memory_time_ = now;
    }

    bool routed_to_monitor = false;
#if BUILDFLAG(IS_STARBOARD)
    if (base::FeatureList::IsEnabled(
            base::features::kCobaltAdaptiveMemoryPressureBackoff)) {
      routed_to_monitor =
          cobalt::memory::StarboardOsSignalEvaluator::TryHandleLowMemory(
              base::BindOnce(&RunLocalLowMemoryReclaim));
    }
#endif
    if (!routed_to_monitor) {
      base::MemoryPressureListener::NotifyMemoryPressure(
          base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_CRITICAL);
      RunLocalLowMemoryReclaim();
    }

    if (event->data) {
      auto mem_cb = reinterpret_cast<SbEventCallback>(event->data);
      mem_cb(nullptr);
    }
  }

  void OnAccessibilityTextToSpeechSettingsChanged(
      const SbEvent* event) override {
    CHECK(is_running());
    if (event->data) {
      auto* enabled = static_cast<const bool*>(event->data);
      cobalt::browser::H5vccAccessibilityManager::GetInstance()
          ->OnTextToSpeechStateChanged(*enabled);
    }
  }

  void OnWindowSizeChanged(const SbEvent* event) override {
    CHECK(is_running());
#if BUILDFLAG(IS_STARBOARD)
    if (platform_event_source_) {
      platform_event_source_->HandleWindowSizeChangedEvent(event);
    }
#else
    // On Android, window size changes are handled natively via View
    // onSizeChanged/onConfigurationChanged which update Chromium's
    // WindowAndroid and viewport directly.
#endif
  }

  void OnOsNetworkConnectedDisconnected(const SbEvent* event) override {
    CHECK(is_running());
    auto* notifier = content::GetNetworkChangeNotifier();
    if (notifier) {
      auto* passive_notifier =
          static_cast<net::NetworkChangeNotifierPassive*>(notifier);
      net::NetworkChangeNotifier::ConnectionType type =
          event->type == kSbEventTypeOsNetworkConnected
              ? net::NetworkChangeNotifier::CONNECTION_UNKNOWN
              : net::NetworkChangeNotifier::CONNECTION_NONE;
      net::NetworkChangeNotifier::ConnectionSubtype subtype =
          event->type == kSbEventTypeOsNetworkConnected
              ? net::NetworkChangeNotifier::SUBTYPE_UNKNOWN
              : net::NetworkChangeNotifier::SUBTYPE_NONE;
      passive_notifier->OnConnectionChanged(type);
      passive_notifier->OnConnectionSubtypeChanged(type, subtype);
      if (event->type == kSbEventTypeOsNetworkConnected) {
        passive_notifier->OnIPAddressChanged();
      }
    }
  }

  void OnDateTimeConfigurationChanged(const SbEvent* event) override {
    CHECK(is_running());
#if BUILDFLAG(IS_STARBOARD)
    device::NotifyTimeZoneChangeStarboard();
#else
    // Android handles network and time zone changes natively via
    // ConnectivityManager and TimeZoneChangeReceiver.
#endif
  }

 private:
  int Run(std::optional<int64_t> startup_timestamp,
          bool is_visible,
          int argc,
          const char** argv,
          const char* initial_deep_link) {
    CreateMainDelegate(startup_timestamp, is_visible, initial_deep_link);
    content::ContentMainParams params(GetMainDelegate());
#if BUILDFLAG(IS_STARBOARD)
    cobalt::CommandLinePreprocessor init_cmd_line(argc, argv);
    const auto& init_argv = init_cmd_line.argv();

    std::vector<const char*> args;
    for (const auto& arg : init_argv) {
      args.push_back(arg.c_str());
    }

#if BUILDFLAG(COBALT_IS_RELEASE_BUILD)
    logging::SetMinLogLevel(logging::LOGGING_FATAL);

    // In Gold builds, we enforce that this URL points strictly to YouTube TV.
    if (!init_argv.empty()) {
      // CommandLinePreprocessor makes the startup URL is the last argument.
      const std::string& startup_url = init_argv.back();
      if (startup_url.find(::switches::kDefaultURL) != 0) {
        LOG(WARNING) << "Invalid Gold startup URL. Rerouting to deep link: "
                     << startup_url;

        // Override the deep link if the platform didn't provide one already.
        if (!initial_deep_link) {
          initial_deep_link = startup_url.c_str();
        }

        // Sanitize the startup URL that the Chromium sandbox will boot with.
        args.back() = ::switches::kDefaultURL;
      }
    }
#endif

#endif

    if (initial_deep_link) {
      auto* manager = cobalt::browser::DeepLinkManager::GetInstance();
      manager->set_deep_link(initial_deep_link);
    }

    // This expression exists to ensure that we apply the argument overrides
    // only on the main process, not on spawned processes such as the zygote.
#if !BUILDFLAG(IS_ANDROID)
#if BUILDFLAG(IS_STARBOARD)
    if ((argc >= 1 && !strcmp(argv[0], "/proc/self/exe")) ||
        ((argc >= 2) && !strcmp(argv[1], "--type=zygote"))) {
      params.argc = argc;
      params.argv = argv;
    } else {
      params.argc = args.size();
      params.argv = args.data();
    }
#else
    params.argc = argc;
    params.argv = argv;
#endif
#endif

    main_runner_ = GetContentMainRunner();
    return content::RunContentProcess(std::move(params), main_runner_);
  }

  std::unique_ptr<base::AtExitManager> exit_manager_;
  // We own and manage the lifecycle of the ContentMainRunner. On non-Android
  // platforms we explicitly shut it down in DoStop().
  content::ContentMainRunner* main_runner_ = nullptr;

  std::unique_ptr<cobalt::CobaltMainDelegate> content_main_delegate_;

#if BUILDFLAG(IS_STARBOARD)
  std::unique_ptr<ui::PlatformEventSourceStarboard> platform_event_source_;
#endif

  void OnCookieFlushComplete() {
    base::AutoLock lock(lock_);
    if (quit_closure_) {
      std::move(quit_closure_).Run();
    }
  }

  void WaitForAck(PendingAck ack_type) {
    base::ScopedAllowBaseSyncPrimitivesOutsideBlockingScope allow_blocking;
    base::AutoLock lock(lock_);
    pending_ack_ = ack_type;

    base::RunLoop run_loop(base::RunLoop::Type::kNestableTasksAllowed);
    quit_closure_ = run_loop.QuitClosure();

    if (ack_type == PendingAck::kCookieFlush) {
      auto* client = cobalt::CobaltContentBrowserClient::Get();
      if (client) {
        // Release lock_ so a synchronous flush completion callback (e.g. when
        // no primary StoragePartition or LegacyStorageWriter exists yet) does
        // not re-enter lock_.
        base::AutoUnlock unlock(lock_);
        client->FlushCookiesAndLocalStorage(
            base::BindOnce(&AppEventRunnerImpl::OnCookieFlushComplete,
                           base::Unretained(this)));
      } else {
        quit_closure_.Reset();
        pending_ack_ = PendingAck::kNone;
        return;
      }
    } else {
      for (auto* web_contents : GetWebContents()) {
        CobaltLifecycleManager::GetInstance()->StartWaitingForAck(web_contents,
                                                                  ack_type);
      }
    }

    if (quit_closure_) {
      base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
          FROM_HERE, run_loop.QuitClosure(), kTransitionTimeout);

      base::AutoUnlock unlock(lock_);
      run_loop.Run();
    }
    if (quit_closure_) {
      LOG(WARNING) << "WaitForAck timed out: timeout(msec)="
                   << kTransitionTimeout.InMilliseconds()
                   << ", ack_type=" << ack_type;
      quit_closure_.Reset();
    }
    pending_ack_ = PendingAck::kNone;
  }

  // CobaltLifecycleManagerObserver implementation.
  void OnAllFramesVisible(content::WebContents* web_contents) override {
    base::AutoLock lock(lock_);
    if (pending_ack_ == PendingAck::kReveal) {
      if (quit_closure_) {
        std::move(quit_closure_).Run();
      }
    }
  }

  // Called by CobaltLifecycleManager when the full conceal sequence (renderer
  // frame ACKs, platform window unmapping, and GPU resource/EGLDisplay
  // teardown) has completed, unblocking WaitForAck(PendingAck::kConceal).
  void OnConcealCompleted(content::WebContents* web_contents) override {
    base::AutoLock lock(lock_);
    if (pending_ack_ == PendingAck::kConceal) {
      if (quit_closure_) {
        std::move(quit_closure_).Run();
      }
    }
  }

  void OnAllFramesBlurred(content::WebContents* web_contents) override {
    base::AutoLock lock(lock_);
    if (pending_ack_ == PendingAck::kBlur) {
      if (quit_closure_) {
        std::move(quit_closure_).Run();
      }
    }
  }

  void OnAllFramesResumed(content::WebContents* web_contents) override {
    base::AutoLock lock(lock_);
    if (pending_ack_ == PendingAck::kUnfreeze) {
      if (quit_closure_) {
        std::move(quit_closure_).Run();
      }
    }
  }

  void OnAllFramesFrozen(content::WebContents* web_contents) override {
    base::AutoLock lock(lock_);
    if (pending_ack_ == PendingAck::kFreeze) {
      if (quit_closure_) {
        std::move(quit_closure_).Run();
      }
    }
  }

  mutable base::Lock lock_;
  base::OnceClosure quit_closure_;
  PendingAck pending_ack_ = PendingAck::kNone;
  base::Lock low_memory_lock_;
  base::TimeTicks last_low_memory_time_ GUARDED_BY(low_memory_lock_);
};

void AppEventRunner::OnStart(const SbEvent* event) {
  CHECK(!is_running());
  CHECK(!is_visible());
  CHECK(!is_focused());
  CHECK(is_frozen());
  set_is_running(true);
  set_is_visible(event->type == kSbEventTypeStart);
  set_is_focused(event->type == kSbEventTypeStart);
  set_is_frozen(false);
  DoStart(event);
}

void AppEventRunner::OnStop() {
  CHECK(is_running());
  CHECK(!is_visible());
  CHECK(!is_focused());
  CHECK(is_frozen());

  DoStop();

  set_is_running(false);
}

void AppEventRunner::OnBlur() {
  CHECK(is_running());
  CHECK(is_visible());
  CHECK(is_focused());

  DoBlur();

  set_is_focused(false);
}

void AppEventRunner::OnFocus() {
  CHECK(is_running());
  CHECK(is_visible());
  CHECK(!is_focused());

  DoFocus();

  set_is_focused(true);
}

void AppEventRunner::OnConceal() {
  CHECK(is_running());
  CHECK(is_visible());
  CHECK(!is_focused());

  DoConceal();

  set_is_visible(false);
}

void AppEventRunner::OnReveal() {
  CHECK(is_running());
  CHECK(!is_visible());
  CHECK(!is_focused());

  DoReveal();

  set_is_visible(true);
}

void AppEventRunner::OnFreeze(base::OnceClosure callback) {
  CHECK(is_running());
  CHECK(!is_visible());
  CHECK(!is_focused());
  CHECK(!is_frozen());

  DoFreeze(base::BindOnce(
      [](base::OnceClosure cb, AppEventRunner* runner) {
        runner->set_is_frozen(true);
        std::move(cb).Run();
      },
      std::move(callback), base::Unretained(this)));
}

void AppEventRunner::OnUnfreeze() {
  CHECK(is_running());
  CHECK(!is_visible());
  CHECK(!is_focused());
  CHECK(is_frozen());

  DoUnfreeze();
  set_is_frozen(false);
}

std::unique_ptr<AppEventRunner> AppEventRunner::Create() {
  return std::make_unique<AppEventRunnerImpl>();
}

}  // namespace cobalt
