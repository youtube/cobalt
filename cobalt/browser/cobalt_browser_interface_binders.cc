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

#include "cobalt/browser/cobalt_browser_interface_binders.h"

#include <optional>
#include <utility>

#include "base/feature_list.h"
#include "base/functional/bind.h"
#include "base/functional/callback.h"
#include "base/logging.h"
#include "cobalt/browser/cobalt_content_browser_client.h"
#include "cobalt/browser/crash_annotator/public/mojom/crash_annotator.mojom.h"
#include "cobalt/browser/features.h"
#include "cobalt/browser/h5vcc_accessibility/h5vcc_accessibility_impl.h"
#include "cobalt/browser/h5vcc_accessibility/public/mojom/h5vcc_accessibility.mojom.h"
#include "cobalt/browser/h5vcc_experiments/h5vcc_experiments_impl.h"
#include "cobalt/browser/h5vcc_experiments/public/mojom/h5vcc_experiments.mojom.h"
#include "cobalt/browser/h5vcc_memory/h5vcc_memory_impl.h"
#include "cobalt/browser/h5vcc_memory/public/mojom/h5vcc_memory.mojom.h"
#include "cobalt/browser/h5vcc_metrics/h5vcc_metrics_impl.h"
#include "cobalt/browser/h5vcc_metrics/public/mojom/h5vcc_metrics.mojom.h"
#include "cobalt/browser/h5vcc_native_stability/h5vcc_native_stability_impl.h"
#include "cobalt/browser/h5vcc_native_stability/public/mojom/h5vcc_native_stability.mojom.h"
#include "cobalt/browser/h5vcc_runtime/h5vcc_runtime_impl.h"
#include "cobalt/browser/h5vcc_runtime/public/mojom/h5vcc_runtime.mojom.h"
#include "cobalt/browser/h5vcc_settings/h5vcc_settings_impl.h"
#include "cobalt/browser/h5vcc_settings/public/mojom/h5vcc_settings.mojom.h"
#include "cobalt/browser/h5vcc_storage/h5vcc_storage_impl.h"
#include "cobalt/browser/h5vcc_storage/public/mojom/h5vcc_storage.mojom.h"
#include "cobalt/browser/h5vcc_system/h5vcc_system_impl_base.h"
#include "cobalt/browser/h5vcc_system/public/mojom/h5vcc_system.mojom.h"
#include "cobalt/browser/h5vcc_updater/public/mojom/h5vcc_updater.mojom.h"
#include "cobalt/browser/performance/performance_impl.h"
#include "cobalt/browser/performance/public/mojom/performance.mojom.h"
#include "cobalt/build/configs/buildflags.h"
#include "cobalt/media/service/mojom/platform_window_provider.mojom.h"
#include "cobalt/media/service/platform_window_provider_service.h"
#include "content/public/browser/render_frame_host.h"
#include "mojo/public/cpp/bindings/pending_receiver.h"
#include "url/origin.h"

#if BUILDFLAG(USE_EVERGREEN)
#include "cobalt/browser/h5vcc_updater/h5vcc_updater_impl.h"

#if !BUILDFLAG(COBALT_IS_RELEASE_BUILD)
#include "cobalt/browser/h5vcc_updater/h5vcc_updater_sideloading_impl.h"
#endif  // !BUILDFLAG(COBALT_IS_RELEASE_BUILD)
#include "cobalt/browser/h5vcc_updater/public/mojom/h5vcc_updater.mojom.h"
#endif  // BUILDFLAG(USE_EVERGREEN)

#if BUILDFLAG(IS_ANDROIDTV)
#include "services/service_manager/public/cpp/interface_provider.h"
#else
#include "cobalt/browser/crash_annotator/crash_annotator_impl.h"
#endif  // BUILDFLAG(IS_ANDROIDTV)

#if BUILDFLAG(ENABLE_NATIVE_ON_SCREEN_KEYBOARD)
#include "cobalt/browser/on_screen_keyboard/on_screen_keyboard_impl.h"
#include "cobalt/browser/on_screen_keyboard/public/mojom/on_screen_keyboard.mojom.h"
#include "cobalt/shell/browser/shell.h"
#include "content/public/browser/web_contents.h"
#include "mojo/public/cpp/bindings/message.h"
#endif  // BUILDFLAG(ENABLE_NATIVE_ON_SCREEN_KEYBOARD)

#if BUILDFLAG(ENABLE_IN_APP_DIAL)
#include "cobalt/browser/dial/dial_server_impl.h"
#include "cobalt/browser/dial/public/mojom/in_app_dial.mojom.h"
#endif  // BUILDFLAG(ENABLE_IN_APP_DIAL)

#include "cobalt/browser/h5vcc_platform_service/h5vcc_platform_service_manager_impl.h"
#include "cobalt/browser/h5vcc_platform_service/public/mojom/h5vcc_platform_service.mojom.h"

namespace cobalt {

namespace {

void BindPlatformWindowProvider(
    content::RenderFrameHost* rfh,
    mojo::PendingReceiver<media::mojom::PlatformWindowProvider> receiver) {
#if BUILDFLAG(IS_STARBOARD)
  if (auto* client = CobaltContentBrowserClient::Get()) {
    client->AddPendingWindowReceiver(std::move(receiver));
  }
#endif
}

template <typename Interface>
using FrameBinder =
    base::RepeatingCallback<void(content::RenderFrameHost*,
                                 mojo::PendingReceiver<Interface>)>;

// Runs `binder` if `render_frame_host` may use the Cobalt-specific interfaces
// (see MayUseCobaltInterfaces()). Otherwise the receiver is dropped, which
// closes the pipe, like the binders of the interfaces that a platform doesn't
// support.
template <typename Interface>
void BindForFirstPartyFrame(const FrameBinder<Interface>& binder,
                            content::RenderFrameHost* render_frame_host,
                            mojo::PendingReceiver<Interface> receiver) {
  if (!MayUseCobaltInterfaces(render_frame_host)) {
    VLOG(1) << "Ignoring " << Interface::Name_
            << " request from a frame that is cross-origin to its outermost "
               "main frame.";
    return;
  }
  binder.Run(render_frame_host, std::move(receiver));
}

// Registers `binder` for the frames that may use the Cobalt-specific
// interfaces. The interface stays registered for the other frames: if it
// wasn't, a request for it would disconnect the BrowserInterfaceBroker of the
// frame.
template <typename Interface>
void AddFirstPartyBinder(
    mojo::BinderMapWithContext<content::RenderFrameHost*>* binder_map,
    FrameBinder<Interface> binder) {
  binder_map->Add<Interface>(base::BindRepeating(
      &BindForFirstPartyFrame<Interface>, std::move(binder)));
}

}  // namespace

bool MayUseCobaltInterfaces(content::RenderFrameHost* render_frame_host) {
  if (!base::FeatureList::IsEnabled(
          features::kCobaltFirstPartyFrameInterfaces)) {
    return true;
  }
  content::RenderFrameHost* main_frame =
      render_frame_host->GetOutermostMainFrame();
  // A frame that is same-origin with its main frame can reach the interfaces
  // of the main frame anyway.
  return render_frame_host == main_frame ||
         render_frame_host->GetLastCommittedOrigin().IsSameOriginWith(
             main_frame->GetLastCommittedOrigin());
}

#if BUILDFLAG(IS_ANDROIDTV)
template <typename Interface>
void ForwardToJavaFrame(content::RenderFrameHost* render_frame_host,
                        mojo::PendingReceiver<Interface> receiver) {
  render_frame_host->GetJavaInterfaces()->GetInterface(std::move(receiver));
}
#endif  // BUILDFLAG(IS_ANDROIDTV)

void PopulateCobaltFrameBinders(
    std::optional<int64_t> app_startup_timestamp,
    content::RenderFrameHost* render_frame_host,
    mojo::BinderMapWithContext<content::RenderFrameHost*>* binder_map) {
// We want to use the Java Mojo implementation for 1P ATV only.
#if BUILDFLAG(IS_ANDROIDTV)
  AddFirstPartyBinder<crash_annotator::mojom::CrashAnnotator>(
      binder_map,
      base::BindRepeating(
          &ForwardToJavaFrame<crash_annotator::mojom::CrashAnnotator>));
#else
  AddFirstPartyBinder<crash_annotator::mojom::CrashAnnotator>(
      binder_map,
      base::BindRepeating(&crash_annotator::CrashAnnotatorImpl::Create));
#endif  // BUILDFLAG(IS_ANDROIDTV)
  AddFirstPartyBinder<h5vcc_accessibility::mojom::H5vccAccessibilityBrowser>(
      binder_map, base::BindRepeating(
                      &h5vcc_accessibility::H5vccAccessibilityImpl::Create));
  AddFirstPartyBinder<h5vcc_experiments::mojom::H5vccExperiments>(
      binder_map,
      base::BindRepeating(&h5vcc_experiments::H5vccExperimentsImpl::Create));
  AddFirstPartyBinder<h5vcc_memory::mojom::H5vccMemory>(
      binder_map, base::BindRepeating(&h5vcc_memory::H5vccMemoryImpl::Create));
  AddFirstPartyBinder<h5vcc_metrics::mojom::H5vccMetrics>(
      binder_map,
      base::BindRepeating(&h5vcc_metrics::H5vccMetricsImpl::Create));
  AddFirstPartyBinder<h5vcc_system::mojom::H5vccSystem>(
      binder_map, base::BindRepeating(&h5vcc_system::H5vccSystemImpl::Create));
  AddFirstPartyBinder<h5vcc_runtime::mojom::H5vccRuntime>(
      binder_map,
      base::BindRepeating(&h5vcc_runtime::H5vccRuntimeImpl::Create));
  AddFirstPartyBinder<h5vcc_settings::mojom::H5vccSettings>(
      binder_map,
      base::BindRepeating(&h5vcc_settings::H5vccSettingsImpl::Create));
  AddFirstPartyBinder<performance::mojom::CobaltPerformance>(
      binder_map, base::BindRepeating(&performance::PerformanceImpl::Create,
                                      app_startup_timestamp));
#if BUILDFLAG(USE_EVERGREEN)
  binder_map->Add<h5vcc_updater::mojom::H5vccUpdater>(
      base::BindRepeating(&h5vcc_updater::H5vccUpdaterImpl::Create));
#else
  // Always register a binder for H5vccUpdater to prevent the browser
  // from killing the Mojo connection if the renderer probes for this interface.
  // If this is not registered, it disconnects the overall
  // BrowserInterfaceBroker for the frame.
  binder_map->Add<h5vcc_updater::mojom::H5vccUpdater>(base::BindRepeating(
      [](content::RenderFrameHost*,
         mojo::PendingReceiver<h5vcc_updater::mojom::H5vccUpdater>) {
        VLOG(1) << "Ignoring H5vccUpdater request for non-Evergreen build.";
      }));
#endif

  // Always register a binder for H5vccUpdaterSideloading to prevent the browser
  // from killing the Mojo connection if the renderer probes for this interface.
  // If this is not registered, it disconnects the overall
  // BrowserInterfaceBroker for the frame.
#if BUILDFLAG(USE_EVERGREEN) && !BUILDFLAG(COBALT_IS_RELEASE_BUILD)
  binder_map->Add<h5vcc_updater::mojom::H5vccUpdaterSideloading>(
      base::BindRepeating(&h5vcc_updater::H5vccUpdaterSideloadingImpl::Create));
#else
  binder_map->Add<
      h5vcc_updater::mojom::H5vccUpdaterSideloading>(base::BindRepeating(
      [](content::RenderFrameHost*,
         mojo::PendingReceiver<h5vcc_updater::mojom::H5vccUpdaterSideloading>) {
        VLOG(1) << "Ignoring H5vccUpdaterSideloading request.";
      }));
#endif

#if BUILDFLAG(ENABLE_NATIVE_ON_SCREEN_KEYBOARD)
  AddFirstPartyBinder<on_screen_keyboard::mojom::OnScreenKeyboard>(
      binder_map,
      base::BindRepeating(
          [](content::RenderFrameHost* render_frame_host,
             mojo::PendingReceiver<on_screen_keyboard::mojom::OnScreenKeyboard>
                 receiver) {
            auto* web_contents =
                content::WebContents::FromRenderFrameHost(render_frame_host);
            auto* shell = content::Shell::FromWebContents(web_contents);
            if (!shell) {
              mojo::ReportBadMessage(
                  "Could not find Shell instance for OnScreenKeyboard");
              return;
            }
            on_screen_keyboard::OnScreenKeyboardImpl::GetOrCreate(
                web_contents, shell->GetPlatformOnScreenKeyboard())
                ->Bind(std::move(receiver));
          }));
#endif  // BUILDFLAG(ENABLE_NATIVE_ON_SCREEN_KEYBOARD)

#if BUILDFLAG(ENABLE_IN_APP_DIAL)
  AddFirstPartyBinder<in_app_dial::mojom::DialServer>(
      binder_map, base::BindRepeating(&in_app_dial::DialServerImpl::Create));
#endif  // BUILDFLAG(ENABLE_IN_APP_DIAL)

  AddFirstPartyBinder<h5vcc_storage::mojom::H5vccStorage>(
      binder_map,
      base::BindRepeating(&h5vcc_storage::H5vccStorageImpl::Create));
#if BUILDFLAG(USE_EVERGREEN) || BUILDFLAG(IS_ANDROIDTV) || \
    BUILDFLAG(IS_IOS_TVOS)
  AddFirstPartyBinder<h5vcc_native_stability::mojom::H5vccNativeStability>(
      binder_map,
      base::BindRepeating(
          &h5vcc_native_stability::H5vccNativeStabilityImpl::Create));
#else
  // For platforms not (yet) supporting native stability reporting, register
  // a stub binder that ignores binding requests and drops the receiver. This
  // prevents the browser from terminating the frame's Mojo broker if the
  // interface is requested, while ensuring no disk I/O or state modification
  // occurs on unsupported platforms.
  binder_map->Add<h5vcc_native_stability::mojom::H5vccNativeStability>(
      base::BindRepeating(
          [](content::RenderFrameHost*,
             mojo::PendingReceiver<
                 h5vcc_native_stability::mojom::H5vccNativeStability>) {
            VLOG(1) << "Ignoring H5vccNativeStability request for "
                    << "unsupported platform build.";
          }));
#endif
  // Not specific to the web application: media playback in any frame needs it.
  binder_map->Add<media::mojom::PlatformWindowProvider>(
      base::BindRepeating(&BindPlatformWindowProvider));
  AddFirstPartyBinder<
      h5vcc_platform_service::mojom::H5vccPlatformServiceManager>(
      binder_map,
      base::BindRepeating(&h5vcc_platform_service::
                              H5vccPlatformServiceManagerImpl::GetOrCreate));
}

}  // namespace cobalt
