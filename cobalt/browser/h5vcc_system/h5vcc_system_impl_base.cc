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

#include "cobalt/browser/h5vcc_system/h5vcc_system_impl_base.h"

#include "base/metrics/histogram_functions.h"
#include "base/metrics/histogram_macros.h"
#include "build/build_config.h"
#if BUILDFLAG(IS_STARBOARD)
#include "base/barrier_closure.h"
#endif
#include "cobalt/shell/browser/shell.h"
#include "cobalt/shell/browser/shell_content_browser_client.h"
#include "content/public/browser/browser_thread.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/storage_partition.h"
#include "content/public/browser/web_contents.h"
#include "services/network/public/mojom/cookie_manager.mojom.h"

#if BUILDFLAG(IS_ANDROIDTV)
#include "starboard/android/shared/starboard_bridge.h"

using ::starboard::StarboardBridge;
#endif

namespace h5vcc_system {

namespace {
// Accessed solely on the Browser UI thread.
SbWindow g_primary_sb_window = kSbWindowInvalid;
}  // namespace

// static
void H5vccSystemImpl::SetPrimarySbWindow(SbWindow window) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  g_primary_sb_window = window;
}

// static
SbWindow H5vccSystemImpl::GetPrimarySbWindow() {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  return g_primary_sb_window;
}

H5vccSystemImpl::H5vccSystemImpl(
    content::RenderFrameHost& render_frame_host,
    mojo::PendingReceiver<mojom::H5vccSystem> receiver)
    : content::DocumentService<mojom::H5vccSystem>(render_frame_host,
                                                   std::move(receiver)) {
  DETACH_FROM_THREAD(thread_checker_);
}

H5vccSystemImpl::~H5vccSystemImpl() {
  CHECK_CALLED_ON_VALID_THREAD(thread_checker_);

#if BUILDFLAG(IS_ANDROIDTV)
  // (Kabuki reload): This destructor is used as the primary signal to close
  // all active h5vcc platform services when the generic H5vcc C++
  // object is destroyed during a normal JavaScript page unload/reload.
  JNIEnv* env = base::android::AttachCurrentThread();
  StarboardBridge* starboard_bridge = StarboardBridge::GetInstance();
  starboard_bridge->CloseAllCobaltService(env);
#endif
}

void H5vccSystemImpl::Create(
    content::RenderFrameHost* render_frame_host,
    mojo::PendingReceiver<mojom::H5vccSystem> receiver) {
  new H5vccSystemImpl(*render_frame_host, std::move(receiver));
}

void H5vccSystemImpl::Exit() {
  CHECK_CALLED_ON_VALID_THREAD(thread_checker_);
  // Same logic as CobaltContentBrowserClient::FlushCookiesAndLocalStorage().
  // Consider moving to a utility that both can call.
  //
  // When the client is calling h5vcc.system.exit() in production or for
  // testing, the application may suspend, close, or do nothing. Regardless of
  // which exit strategy is performed, we want to flush the cookies and
  // localStorage. Similarly if an app is suspended or closed through the
  // platform handlers (for Android this is the Activity.onPause() and for
  // starboard platforms this could be in the lifecycle event handler
  // SbEventHandle()). If the client application called h5vcc.system.exit(),
  // it is likely but not guaranteed that another flush operation will occur.
  // For this reason, we'll need to flush cookies and localStorage both here and
  // and in platform-specific lifecycle handlers.
  // Sequencing exit strategy after flushing delays performing exit strategy by
  // 20ms when tested on a chromecast.
  auto start_time = std::make_unique<base::ElapsedTimer>();
  auto on_flush_complete =
      base::BindOnce(&H5vccSystemImpl::OnFlushCookiesComplete,
                     weak_factory_.GetWeakPtr(), std::move(start_time));
  auto* storage_partition = render_frame_host().GetStoragePartition();
  CHECK(storage_partition);
  // Flushes localStorage.
  base::ElapsedTimer local_storage_flush_timer;
  storage_partition->Flush();
  UMA_HISTOGRAM_TIMES("Cobalt.Storage.Exit.LocalStorageFlushSchedulingDuration",
                      local_storage_flush_timer.Elapsed());
  auto* cookie_manager = storage_partition->GetCookieManagerForBrowserProcess();
  CHECK(cookie_manager);
#if BUILDFLAG(IS_STARBOARD)
  if (auto* browser_client = content::ShellContentBrowserClient::Get()) {
    base::RepeatingClosure barrier =
        base::BarrierClosure(2, std::move(on_flush_complete));
    browser_client->FlushLegacyStorage(barrier);
    cookie_manager->FlushCookieStore(barrier);
    return;
  }
#endif
  cookie_manager->FlushCookieStore(std::move(on_flush_complete));
}

void H5vccSystemImpl::OnFlushCookiesComplete(
    std::unique_ptr<base::ElapsedTimer> timer) {
  CHECK_CALLED_ON_VALID_THREAD(thread_checker_);
  UMA_HISTOGRAM_TIMES("Cobalt.Storage.Exit.CookieFlushDuration",
                      timer->Elapsed());
  PerformExitStrategy();
}

void H5vccSystemImpl::NotifyMainReady() {
  CHECK_CALLED_ON_VALID_THREAD(thread_checker_);
  // Only count the main frame of the main WebContents.
  if (!render_frame_host().IsInPrimaryMainFrame()) {
    return;
  }
  // `Shell::OnMainReady()` records per-window `SplashScreenMetrics`, whereas
  // `OnBrowserStartupComplete()` releases the process-wide
  // `ContentBrowserClient::PostAfterStartupTask()` / `BEST_EFFORT` queues.
  content::Shell* shell = content::Shell::FromWebContents(
      content::WebContents::FromRenderFrameHost(&render_frame_host()));
  if (shell) {
    shell->OnMainReady();
    if (auto* browser_client = content::ShellContentBrowserClient::Get()) {
      browser_client->OnBrowserStartupComplete();
    }
  }
}

}  // namespace h5vcc_system
