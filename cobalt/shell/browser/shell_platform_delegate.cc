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

#include "cobalt/shell/browser/shell_platform_delegate.h"

#include <utility>

#include "base/barrier_closure.h"
#include "base/logging.h"
#include "base/threading/hang_watcher.h"
#include "build/build_config.h"
#include "build/buildflag.h"
#include "cobalt/browser/lifecycle/cobalt_lifecycle_manager.h"
#include "cobalt/shell/browser/native_splash_video_player.h"
#include "cobalt/shell/browser/shell.h"
#include "content/public/browser/gpu_utils.h"
#include "content/public/browser/javascript_dialog_manager.h"
#include "content/public/browser/media_player_utils.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/render_widget_host.h"
#include "content/public/browser/render_widget_host_view.h"
#include "content/public/browser/visibility.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_contents_observer.h"
#include "media/starboard/starboard_renderer.h"
#if defined(USE_AURA) && BUILDFLAG(IS_STARBOARD)
#include "ui/aura/window_tree_host_platform.h"
#include "ui/ozone/platform/starboard/platform_window_starboard.h"
#endif

namespace content {

namespace {
#if defined(USE_AURA) && BUILDFLAG(IS_STARBOARD)
ui::PlatformWindowStarboard* GetPlatformWindowStarboard(Shell* shell) {
  auto* native_view = shell->web_contents()->GetNativeView();
  if (!native_view) {
    return nullptr;
  }
  auto* root_window = native_view->GetRootWindow();
  if (!root_window) {
    return nullptr;
  }
  auto* host = root_window->GetHost();
  if (!host) {
    return nullptr;
  }
  auto* host_platform = static_cast<aura::WindowTreeHostPlatform*>(host);
  return static_cast<ui::PlatformWindowStarboard*>(
      host_platform->platform_window());
}
#endif

// Destroys every SbPlayer, then runs `done`: those of the StarboardRenderers,
// and that of the native splash screen video, which Shell::OnConceal() stops.
void DestroyAllSbPlayers(base::OnceClosure done) {
  base::RepeatingClosure barrier = base::BarrierClosure(2, std::move(done));
  media::StarboardRenderer::FlushAndSuspendActiveRenderers(barrier);
  NativeSplashVideoPlayer::WhenSbPlayersDestroyed(barrier);
}
}  // namespace

class ShellPlatformDelegate::WebContentsTracker final
    : public content::WebContentsObserver {
 public:
  WebContentsTracker(content::WebContents* web_contents,
                     ShellPlatformDelegate* delegate)
      : content::WebContentsObserver(web_contents), delegate_(delegate) {}
  ~WebContentsTracker() override = default;

  void WebContentsDestroyed() override {
    delegate_->RemoveWebContentsToReveal(web_contents());
  }

 private:
  ShellPlatformDelegate* delegate_;
};

void ShellPlatformDelegate::WebContentsTrackerDeleter::operator()(
    WebContentsTracker* ptr) const {
  delete ptr;
}

void ShellPlatformDelegate::TrackWebContentsToReveal(
    content::WebContents* web_contents) {
  web_contents_to_reveal_[web_contents] =
      std::unique_ptr<WebContentsTracker, WebContentsTrackerDeleter>(
          new WebContentsTracker(web_contents, this));
}

void ShellPlatformDelegate::RemoveWebContentsToReveal(
    content::WebContents* web_contents) {
  web_contents_to_reveal_.erase(web_contents);
  pending_reveal_web_contents_.erase(web_contents);

  if (is_visible_ && IsWaitingForRevealAck() &&
      pending_reveal_web_contents_.empty()) {
    OnAllFramesVisible(nullptr);
  } else if (!is_visible_) {
    // If concealing, delegate to OnAllFramesConcealed which handles erasing
    // from pending_conceal_web_contents_, unregistering the observer, and
    // triggering CleanupGpuProcessOnUI once all pending windows are gone.
    OnAllFramesConcealed(web_contents);
  }
}

void ShellPlatformDelegate::AddWebContentsToRevealForTesting(
    content::WebContents* web_contents) {
  TrackWebContentsToReveal(web_contents);
}

bool ShellPlatformDelegate::IsVisible() const {
  return is_visible_;
}

bool ShellPlatformDelegate::IsFrozen() const {
  return is_frozen_;
}

void ShellPlatformDelegate::SetUnfreezeCallback(base::OnceClosure callback) {
  unfreeze_callback_ = std::move(callback);
}

void ShellPlatformDelegate::OnBlur() {
  if (!IsVisible()) {
    return;
  }
  for (auto* shell : Shell::windows()) {
    if (shell->web_contents()) {
      auto* rwh =
          shell->web_contents()->GetPrimaryMainFrame()->GetRenderWidgetHost();
      if (rwh) {
        rwh->Blur();
      }
    }
  }
}

void ShellPlatformDelegate::OnFocus() {
  if (!IsVisible()) {
    return;
  }
  if (IsWaitingForRevealAck()) {
    deferred_focus_ = true;
    return;
  }
  for (auto* shell : Shell::windows()) {
    shell->Focus();
  }
}

void ShellPlatformDelegate::OnConceal() {
  if (!IsVisible()) {
    return;
  }
  weak_factory_.InvalidateWeakPtrs();

  // Suspend hang watching while concealed; GPU channels may be torn down.
  base::HangWatcher::Suspend();

  // A reveal that couldn't create a platform window never gets its Reveal ACK.
  // Stop waiting for it.
  pending_reveal_web_contents_.clear();
  if (IsWaitingForRevealAck()) {
    ClearWaitingForRevealAck();
    deferred_focus_ = false;
    cobalt::CobaltLifecycleManager::GetInstance()->RemoveObserver(
        static_cast<cobalt::CobaltLifecycleManagerObserver*>(this));
  }

  // Rebuild both from the current Shells.
  web_contents_to_reveal_.clear();
  pending_conceal_web_contents_.clear();
  for (auto* shell : Shell::windows()) {
    // Show every WebContents again on the next reveal, which waits for a
    // Reveal ACK from each. Include hidden ones, such as the main
    // WebContents while the splash screen is up.
    TrackWebContentsToReveal(shell->web_contents());
    // Wait for a Conceal ACK only from visible ones. A hidden one doesn't
    // change state, so it never sends one.
    if (shell->web_contents()->GetVisibility() ==
        content::Visibility::VISIBLE) {
      pending_conceal_web_contents_.insert(shell->web_contents());
    }
    // Trigger logical JS conceal.
    shell->web_contents()->WasHidden();
    // Note: ConcealShell() is called asynchronously inside
    // OnAllFramesConcealed() after all frames have completed their deactivation
    // ACKs.

    // Suspend all media players, audio-only ones included, so that their
    // SbPlayers are released while concealed (b/568868974). As in Chrome
    // Android's SuspendedTab, the page is hidden before its players are
    // suspended. The suspend completes asynchronously; the media barrier
    // (StarboardRenderer::FlushAndSuspendActiveRenderers()) force-suspends any
    // StarboardRenderer that is still alive before the window is destroyed.
    // Players resume when the page is shown again.
    content::SuspendAllMediaPlayers(shell->web_contents());
  }

  if (pending_conceal_web_contents_.empty()) {
    is_visible_ = false;
    // Ensure every SbPlayer is destroyed, the StarboardRenderers' and the
    // native splash screen video's, before ConcealShell destroys the SbWindow
    // and CleanupGpuProcessOnUI terminates the EGLDisplay.
    DestroyAllSbPlayers(
        base::BindOnce(&ShellPlatformDelegate::CompleteConcealAfterMediaBarrier,
                       weak_factory_.GetWeakPtr(), nullptr));
    return;
  }

  // Register as lifecycle manager observer to receive OnAllFramesConcealed
  // callback!
  cobalt::CobaltLifecycleManager::GetInstance()->AddObserver(
      static_cast<cobalt::CobaltLifecycleManagerObserver*>(this));
}

void ShellPlatformDelegate::OnReveal() {
  if (IsVisible()) {
    return;
  }
  weak_factory_.InvalidateWeakPtrs();

  content::RestoreGpuProcessOnUI();
  base::HangWatcher::Resume();
  pending_reveal_web_contents_.clear();
  bool started_waiting = false;
  for (auto* shell : Shell::windows()) {
    if (web_contents_to_reveal_.count(shell->web_contents())) {
      pending_reveal_web_contents_.insert(shell->web_contents());
      if (!started_waiting) {
        waiting_for_reveal_ack_ = true;
        cobalt::CobaltLifecycleManager::GetInstance()->AddObserver(
            static_cast<cobalt::CobaltLifecycleManagerObserver*>(this));
        started_waiting = true;
      }
#if defined(USE_AURA) && BUILDFLAG(IS_STARBOARD)
      auto* platform_window = GetPlatformWindowStarboard(shell);
      if (platform_window) {
        platform_window->SetWaitingForRevealAck(true);
      }
#endif
    }
    RevealShell(shell);
  }
  // Clear the concealed state in StarboardRenderer after RevealShell() has
  // created the new SbWindow so subsequent playback or pipeline resume requests
  // can create new SbPlayer instances. Skip resuming if SbWindowCreate() failed
  // (!HasPlatformWindow()), since the lifecycle controller immediately
  // re-conceals.
  if (HasPlatformWindow()) {
    media::StarboardRenderer::ResumeActiveRenderers();
  }
  is_visible_ = true;
}

void ShellPlatformDelegate::OnFreeze() {
  CHECK(!IsVisible());
  is_frozen_ = true;

  // In frozen state the process may not be scheduled for execution, so we
  // tell the hang watcher to ignore this period of inactivity.
  // Note: HangWatcher was already suspended in OnConceal().
  base::HangWatcher::Suspend();
  for (auto* shell : Shell::windows()) {
    shell->web_contents()->SetPageFrozen(true);
  }
}

void ShellPlatformDelegate::OnUnfreeze() {
  CHECK(!IsVisible());
  is_frozen_ = false;

  // Keep HangWatcher suspended while hidden; it resumes if/when revealed.

  // Restore GPU process on UI early so that renderer IPCs (e.g.
  // EstablishGpuChannel) are no longer blocked by the backgrounded GPU service.
  content::RestoreGpuProcessOnUI();

  for (auto* shell : Shell::windows()) {
    shell->web_contents()->SetPageFrozen(false);
  }

  if (auto callback = std::move(unfreeze_callback_)) {
    std::move(callback).Run();
  }
}

void ShellPlatformDelegate::OnStop() {}

void ShellPlatformDelegate::DidCloseLastWindow() {
#if BUILDFLAG(IS_ANDROID) && !BUILDFLAG(IS_STARBOARD)
  // Android's application lifecycle owns shutdown. An Activity can be destroyed
  // and recreated while the browser process stays alive; release its Shell and
  // WebContents without tearing down the platform needed by the next Activity.
#else
  Shell::Shutdown();
#endif
}

std::unique_ptr<JavaScriptDialogManager>
ShellPlatformDelegate::CreateJavaScriptDialogManager(Shell* shell) {
  return nullptr;
}

bool ShellPlatformDelegate::HandlePointerLockRequest(
    Shell* shell,
    WebContents* web_contents,
    bool user_gesture,
    bool last_unlocked_by_target) {
  return false;
}

bool ShellPlatformDelegate::ShouldAllowRunningInsecureContent(Shell* shell) {
  return false;
}

void ShellPlatformDelegate::OnPageVisibilityVisible(Shell* shell) {
  waiting_for_reveal_ack_ = false;
#if defined(USE_AURA) && BUILDFLAG(IS_STARBOARD)
  auto* platform_window = GetPlatformWindowStarboard(shell);
  if (platform_window) {
    platform_window->SetWaitingForRevealAck(false);
  }
  auto* native_view = shell->web_contents()->GetNativeView();
  if (native_view) {
    if (native_view->GetRootWindow()) {
      native_view->GetRootWindow()->Show();
    }
    native_view->Show();
  }
#endif
  shell->web_contents()->WasShown();
}

bool ShellPlatformDelegate::IsWaitingForRevealAck() const {
  bool new_is_waiting = false;
#if defined(USE_AURA) && BUILDFLAG(IS_STARBOARD)
  auto* shell = Shell::windows().empty() ? nullptr : Shell::windows().front();
  if (shell) {
    auto* platform_window = GetPlatformWindowStarboard(shell);
    if (platform_window) {
      new_is_waiting = platform_window->IsWaitingForRevealAck();
    }
  }
#endif
  // We check both the internal flag and the platform window state.
  // The platform window needs to track this state to block focus events
  // synchronously. However, during early resume stages, the platform window
  // might not be accessible, so we must also maintain the state internally
  // in ShellPlatformDelegate to avoid losing it.
  // We cannot simply assume it is true when the platform window is
  // inaccessible, because that is also the case during initial startup, where
  // we are NOT waiting for a reveal ACK and must not block focus.
  // Furthermore, we need the local flag to override the platform window state
  // if it holds a stale 'false' value (e.g., if it was non-null but not yet
  // updated when queried).
  return waiting_for_reveal_ack_ || new_is_waiting;
}

void ShellPlatformDelegate::ClearWaitingForRevealAck() {
  waiting_for_reveal_ack_ = false;
#if defined(USE_AURA) && BUILDFLAG(IS_STARBOARD)
  for (auto* shell : Shell::windows()) {
    auto* platform_window = GetPlatformWindowStarboard(shell);
    if (platform_window) {
      platform_window->SetWaitingForRevealAck(false);
    }
  }
#endif
}

#if defined(USE_AURA) && BUILDFLAG(IS_STARBOARD)
void ShellPlatformDelegate::OnProactiveMapWindow(
    content::WebContents* web_contents) {
  Shell* shell = Shell::FromWebContents(web_contents);
  if (shell) {
    SetContentsOnReveal(shell);
    MapWindowShell(shell);
  }
}
#endif

void ShellPlatformDelegate::OnAllFramesVisible(
    content::WebContents* web_contents) {
  if (web_contents) {
    pending_reveal_web_contents_.erase(web_contents);
  }

  if (pending_reveal_web_contents_.empty()) {
    ClearWaitingForRevealAck();
    is_visible_ = true;

    // If an OS focus event arrived while we were waiting, apply it now that
    // all pages are ready.
    if (deferred_focus_) {
      for (auto* w : Shell::windows()) {
        w->Focus();
      }
      deferred_focus_ = false;
    }

    // Stop observing once all expected windows have completed reveal.
    cobalt::CobaltLifecycleManager::GetInstance()->RemoveObserver(
        static_cast<cobalt::CobaltLifecycleManagerObserver*>(this));
  }
}

void ShellPlatformDelegate::OnAllFramesConcealed(
    content::WebContents* web_contents) {
  if (web_contents) {
    pending_conceal_web_contents_.erase(web_contents);
  }

  if (pending_conceal_web_contents_.empty()) {
    cobalt::CobaltLifecycleManager::GetInstance()->RemoveObserver(
        static_cast<cobalt::CobaltLifecycleManagerObserver*>(this));
    is_visible_ = false;
    weak_factory_.InvalidateWeakPtrs();

    base::WeakPtr<content::WebContents> wc_weak =
        web_contents ? web_contents->GetWeakPtr() : nullptr;
    // Wait for every SbPlayer to be destroyed, the StarboardRenderers' and the
    // native splash screen video's, before unmapping the platform window
    // (SbWindowDestroy) and tearing down GPU/EGL resources.
    DestroyAllSbPlayers(
        base::BindOnce(&ShellPlatformDelegate::CompleteConcealAfterMediaBarrier,
                       weak_factory_.GetWeakPtr(), wc_weak));
  }
}

void ShellPlatformDelegate::CompleteConcealAfterMediaBarrier(
    base::WeakPtr<content::WebContents> web_contents) {
  if (is_visible_) {
    return;
  }

  for (auto* shell : Shell::windows()) {
    ConcealShell(shell);
  }

  content::CleanupGpuProcessOnUI(base::BindOnce(
      [](base::WeakPtr<content::WebContents> wc) {
        cobalt::CobaltLifecycleManager::GetInstance()->OnConcealCompleted(
            wc ? wc.get() : nullptr);
      },
      web_contents));
}

#if !defined(USE_AURA) || !BUILDFLAG(IS_STARBOARD)
bool ShellPlatformDelegate::HasPlatformWindow() const {
  return true;
}

void ShellPlatformDelegate::DidCreateOrAttachWebContents(
    Shell* shell,
    WebContents* web_contents) {
  if (!is_visible_) {
    TrackWebContentsToReveal(web_contents);
  }
}
#endif

}  // namespace content
