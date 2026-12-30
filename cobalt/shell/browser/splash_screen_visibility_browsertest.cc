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

#include <algorithm>
#include <memory>
#include <optional>
#include <vector>

#include "base/command_line.h"
#include "base/functional/bind.h"
#include "base/run_loop.h"
#include "base/test/scoped_feature_list.h"
#include "cobalt/browser/features.h"
#include "cobalt/shell/browser/shell.h"
#include "cobalt/shell/browser/shell_platform_delegate.h"
#include "cobalt/testing/browser_tests/browser/test_shell.h"
#include "cobalt/testing/browser_tests/content_browser_test.h"
#include "content/public/browser/visibility.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_contents_observer.h"
#include "content/public/common/content_switches.h"
#include "content/public/test/browser_test.h"
#include "content/public/test/browser_test_utils.h"
#include "net/test/embedded_test_server/embedded_test_server.h"
#include "net/test/embedded_test_server/http_request.h"
#include "net/test/embedded_test_server/http_response.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "ui/aura/client/focus_client.h"
#include "ui/aura/window.h"
#include "ui/aura/window_tree_host.h"
#include "ui/events/event.h"
#include "ui/events/event_sink.h"
#include "ui/events/keycodes/dom/dom_code.h"
#include "ui/events/keycodes/keyboard_codes.h"
#include "url/gurl.h"

namespace content {

namespace {

constexpr char kStartupVisibilityPath[] = "/startup_visibility.html";

std::unique_ptr<net::test_server::HttpResponse> HandleStartupVisibilityRequest(
    const net::test_server::HttpRequest& request) {
  if (request.relative_url != kStartupVisibilityPath) {
    return nullptr;
  }
  auto response = std::make_unique<net::test_server::BasicHttpResponse>();
  response->set_code(net::HTTP_OK);
  response->set_content_type("text/html");
  response->set_content(R"(<!doctype html>
<html>
<head>
<script>
  window.__initialVisibility = document.visibilityState;
  window.__visibilityChanges = [];
  window.__receivedKeys = [];
  document.addEventListener('visibilitychange', () => {
    window.__visibilityChanges.push(document.visibilityState);
  });
  document.addEventListener('keydown', (event) => {
    window.__receivedKeys.push(event.key);
    if (window.__resolveNextKey) {
      const resolve = window.__resolveNextKey;
      window.__resolveNextKey = null;
      resolve(event.key);
    }
  });
</script>
</head>
<body>Main Page</body>
</html>)");
  return response;
}

// Records every WebContents visibility transition on the UI thread for the
// observed WebContents lifetime.
class VisibilityHistoryObserver : public WebContentsObserver {
 public:
  explicit VisibilityHistoryObserver(WebContents* web_contents)
      : WebContentsObserver(web_contents) {}

  void OnVisibilityChanged(Visibility visibility) override {
    seen_visibilities_.push_back(visibility);
  }

  const std::vector<Visibility>& seen_visibilities() const {
    return seen_visibilities_;
  }

 private:
  std::vector<Visibility> seen_visibilities_;
};

// Blocks on a RunLoop on the UI thread until the observed WebContents is
// destroyed (used to wait deterministically for splash screen dismissal).
class WebContentsDestroyedWaiter : public WebContentsObserver {
 public:
  explicit WebContentsDestroyedWaiter(WebContents* web_contents)
      : WebContentsObserver(web_contents) {}

  void Wait() {
    if (destroyed_) {
      return;
    }
    run_loop_.Run();
  }

  void WebContentsDestroyed() override {
    destroyed_ = true;
    run_loop_.Quit();
  }

 private:
  bool destroyed_ = false;
  base::RunLoop run_loop_;
};

// Blocks on a RunLoop on the UI thread until the observed WebContents reaches
// |target_visibility|.
class WebContentsVisibilityWaiter : public WebContentsObserver {
 public:
  WebContentsVisibilityWaiter(WebContents* web_contents,
                              Visibility target_visibility)
      : WebContentsObserver(web_contents),
        target_visibility_(target_visibility) {}

  void Wait() {
    if (!web_contents() ||
        web_contents()->GetVisibility() == target_visibility_) {
      return;
    }
    run_loop_.Run();
  }

  void OnVisibilityChanged(Visibility visibility) override {
    if (visibility == target_visibility_) {
      run_loop_.Quit();
    }
  }

 private:
  Visibility target_visibility_;
  base::RunLoop run_loop_;
};

void DispatchNativeKeyPress(aura::Window* host_window,
                            ui::KeyboardCode key_code,
                            ui::DomCode dom_code) {
  ASSERT_NE(host_window, nullptr);
  ASSERT_NE(host_window->GetHost(), nullptr);
  ui::EventSink* sink = host_window->GetHost()->GetEventSink();
  ASSERT_NE(sink, nullptr);

  ui::KeyEvent key_down(ui::EventType::kKeyPressed, key_code, dom_code,
                        ui::EF_NONE);
  EXPECT_FALSE(sink->OnEventFromSource(&key_down).dispatcher_destroyed);
  ui::KeyEvent key_up(ui::EventType::kKeyReleased, key_code, dom_code,
                      ui::EF_NONE);
  EXPECT_FALSE(sink->OnEventFromSource(&key_up).dispatcher_destroyed);
}

// Returns true if |splash_window| is stacked above |main_window| inside
// |host_window|'s Aura child hierarchy (accounting for NativeViewHostAura's
// intermediate clipping windows).
bool IsStackedAboveInHost(aura::Window* host_window,
                          aura::Window* splash_window,
                          aura::Window* main_window) {
  if (!host_window || !splash_window || !main_window) {
    return false;
  }
  auto find_direct_child = [host_window](aura::Window* descendant) {
    aura::Window* current = descendant;
    while (current && current->parent() != host_window) {
      current = current->parent();
    }
    return current;
  };
  aura::Window* splash_child = find_direct_child(splash_window);
  aura::Window* main_child = find_direct_child(main_window);
  if (!splash_child || !main_child || splash_child == main_child) {
    return false;
  }
  const auto& children = host_window->children();
  auto splash_it = std::find(children.begin(), children.end(), splash_child);
  auto main_it = std::find(children.begin(), children.end(), main_child);
  return splash_it != children.end() && main_it != children.end() &&
         splash_it > main_it;
}

// Base browsertest fixture configuring the splash screen timeout and an
// embedded test server page that records bootstrap visibility state and key
// events.
class SplashScreenVisibilityBrowserTestBase : public ContentBrowserTest {
 public:
  explicit SplashScreenVisibilityBrowserTestBase(
      const char* splash_timeout,
      bool enable_video_splash = false) {
    std::vector<base::test::FeatureRefAndParams> enabled_features = {
        {cobalt::features::kSplashScreenConfig,
         {{cobalt::features::kSplashScreenTimeoutParam.name, splash_timeout}}}};
    std::vector<base::test::FeatureRef> disabled_features = {
        cobalt::features::kDisableSplashScreen};
    if (enable_video_splash) {
      enabled_features.push_back(
          {cobalt::features::kForceVideoSplashScreen, {}});
      enabled_features.push_back(
          {cobalt::features::kHideMainPageDuringVideoSplashScreen, {}});
    } else {
      disabled_features.push_back(cobalt::features::kForceVideoSplashScreen);
    }
    scoped_feature_list_.InitWithFeaturesAndParameters(enabled_features,
                                                       disabled_features);
  }

  void SetUpInProcessBrowserTestFixture() override {
    ContentBrowserTest::SetUpInProcessBrowserTestFixture();
    // BrowserTestBase unconditionally disables Aura occlusion backgrounding;
    // remove the switch here so Visibility::OCCLUDED -> PageVisibilityState::
    // kHidden is actually exercised if ScopedExclude regresses.
    base::CommandLine::ForCurrentProcess()->RemoveSwitch(
        switches::kDisableBackgroundingOccludedWindowsForTesting);
  }

  void SetUpOnMainThread() override {
    ContentBrowserTest::SetUpOnMainThread();
    embedded_test_server()->RegisterRequestHandler(
        base::BindRepeating(&HandleStartupVisibilityRequest));
    ASSERT_TRUE(embedded_test_server()->Start());
  }

 private:
  base::test::ScopedFeatureList scoped_feature_list_;
};

// Fixture using a short splash timeout so normal startup and dismissal run
// end-to-end quickly.
class SplashScreenVisibilityBrowserTest
    : public SplashScreenVisibilityBrowserTestBase {
 public:
  SplashScreenVisibilityBrowserTest()
      : SplashScreenVisibilityBrowserTestBase("200ms") {}
};

// Fixture using a long splash timeout so conceal and re-overlay transitions
// execute deterministically before automatic splash dismissal.
class SplashScreenVisibilityLongTimeoutBrowserTest
    : public SplashScreenVisibilityBrowserTestBase {
 public:
  SplashScreenVisibilityLongTimeoutBrowserTest()
      : SplashScreenVisibilityBrowserTestBase("30s") {}
};

// Fixture enabling video splash + HideMainPageDuringVideoSplashScreen with a
// long timeout so conceal and reveal run while the main page is hidden waiting
// for the splash timer.
class SplashScreenVisibilityVideoConcealRevealBrowserTest
    : public SplashScreenVisibilityBrowserTestBase {
 public:
  SplashScreenVisibilityVideoConcealRevealBrowserTest()
      : SplashScreenVisibilityBrowserTestBase("30s",
                                              /*enable_video_splash=*/true) {}

  void SetUpOnMainThread() override {
    Shell::SetCanSplashScreenPlayVideoForTesting(true);
    SplashScreenVisibilityBrowserTestBase::SetUpOnMainThread();
  }

  void TearDownOnMainThread() override {
    Shell::SetCanSplashScreenPlayVideoForTesting(std::nullopt);
    SplashScreenVisibilityBrowserTestBase::TearDownOnMainThread();
  }
};

// User journey: A user launches Cobalt in the foreground with the native splash
// screen enabled. While the splash screen overlays the window and until it
// dismisses, the main web app must stay visible (never hidden or occluded by
// Aura occlusion tracking) so it boots as a foreground launch with
// document.visibilityState == "visible" and no spurious visibilitychange
// transitions.
IN_PROC_BROWSER_TEST_F(SplashScreenVisibilityBrowserTest,
                       MainWebContentsStaysVisibleDuringSplashScreen) {
  ASSERT_NE(shell(), nullptr);
  ASSERT_NE(shell()->web_contents(), nullptr);
  ASSERT_NE(shell()->splash_screen_web_contents(), nullptr);

  VisibilityHistoryObserver visibility_observer(shell()->web_contents());
  WebContentsDestroyedWaiter splash_destroyed_waiter(
      shell()->splash_screen_web_contents());

  const GURL page_url = embedded_test_server()->GetURL(kStartupVisibilityPath);
  shell()->LoadURL(page_url);

  aura::Window* host_window = Shell::GetPlatform()->GetNativeWindow(shell());
  aura::Window* main_window = shell()->web_contents()->GetNativeView();
  aura::Window* splash_window =
      shell()->splash_screen_web_contents()->GetNativeView();
  ASSERT_NE(host_window, nullptr);
  ASSERT_NE(main_window, nullptr);
  ASSERT_NE(splash_window, nullptr);

  // Splash must be stacked visually on top of main, yet main must remain
  // unoccluded and visible because the splash window is excluded from Aura
  // occlusion tracking.
  EXPECT_TRUE(IsStackedAboveInHost(host_window, splash_window, main_window));
  EXPECT_EQ(main_window->GetOcclusionState(),
            aura::Window::OcclusionState::VISIBLE);
  EXPECT_EQ(shell()->web_contents()->GetVisibility(), Visibility::VISIBLE);

  EXPECT_TRUE(WaitForLoadStop(shell()->web_contents()));
  splash_destroyed_waiter.Wait();

  EXPECT_EQ(shell()->splash_screen_web_contents(), nullptr);
  EXPECT_EQ(shell()->web_contents()->GetVisibility(), Visibility::VISIBLE);
  EXPECT_EQ(main_window->GetOcclusionState(),
            aura::Window::OcclusionState::VISIBLE);

  for (Visibility visibility : visibility_observer.seen_visibilities()) {
    EXPECT_EQ(visibility, Visibility::VISIBLE);
  }

  EXPECT_EQ("visible",
            EvalJs(shell()->web_contents(), "window.__initialVisibility"));
  EXPECT_EQ(
      0, EvalJs(shell()->web_contents(), "window.__visibilityChanges.length"));
}

// User journey: A user launches Cobalt in the foreground and the OS conceals
// and reveals the window while the splash screen is still displayed. Concealing
// the widget must still hide the main WebContents (excluding the splash window
// from occlusion must not suppress widget-level conceal), and re-displaying the
// splash overlay on reveal must keep the splash stacked above main without
// duplicating Aura occlusion exclusion.
IN_PROC_BROWSER_TEST_F(SplashScreenVisibilityLongTimeoutBrowserTest,
                       ConcealAndReoverlayDuringSplashScreen) {
  ASSERT_NE(shell(), nullptr);
  ASSERT_NE(shell()->web_contents(), nullptr);
  ASSERT_NE(shell()->splash_screen_web_contents(), nullptr);

  const GURL page_url = embedded_test_server()->GetURL(kStartupVisibilityPath);
  shell()->LoadURL(page_url);
  ASSERT_TRUE(WaitForLoadStop(shell()->web_contents()));
  ASSERT_NE(shell()->splash_screen_web_contents(), nullptr);

  aura::Window* host_window = Shell::GetPlatform()->GetNativeWindow(shell());
  aura::Window* main_window = shell()->web_contents()->GetNativeView();
  ASSERT_NE(host_window, nullptr);
  ASSERT_NE(main_window, nullptr);

  EXPECT_EQ(shell()->web_contents()->GetVisibility(), Visibility::VISIBLE);

  // Hiding the shell's host Aura window (as happens during conceal) hides the
  // main WebContents even though the splash window is excluded from Aura
  // occlusion tracking. Using the Aura host window rather than ConcealShell()
  // avoids tearing down the native SbWindow without a full GPU/EGL cleanup
  // cycle on Starboard platforms.
  host_window->Hide();
  EXPECT_EQ(shell()->web_contents()->GetVisibility(), Visibility::HIDDEN);

  // Re-displaying the splash overlay (as on reveal during splash) restores
  // visibility without hitting a duplicate ScopedExclude DCHECK and keeps
  // splash stacked above the existing main WebView.
  Shell::GetPlatform()->LoadSplashScreenContents(shell());

  aura::Window* splash_window =
      shell()->splash_screen_web_contents()->GetNativeView();
  ASSERT_NE(splash_window, nullptr);
  EXPECT_TRUE(IsStackedAboveInHost(host_window, splash_window, main_window));
  EXPECT_EQ(main_window->GetOcclusionState(),
            aura::Window::OcclusionState::VISIBLE);
  EXPECT_EQ(shell()->web_contents()->GetVisibility(), Visibility::VISIBLE);
}

// User journey: A user presses keys while the splash screen overlays the main
// page during startup, and then presses keys after the splash screen dismisses.
// Native Aura keyboard focus must stay on the splash view (even if the main
// page calls window.focus()) so key events never reach the main page until
// dismissal, after which focus moves to the main page and key events arrive.
IN_PROC_BROWSER_TEST_F(SplashScreenVisibilityLongTimeoutBrowserTest,
                       KeyEventsStayOnSplashUntilDismissal) {
  ASSERT_NE(shell(), nullptr);
  ASSERT_NE(shell()->web_contents(), nullptr);
  ASSERT_NE(shell()->splash_screen_web_contents(), nullptr);

  WebContentsDestroyedWaiter splash_destroyed_waiter(
      shell()->splash_screen_web_contents());

  const GURL page_url = embedded_test_server()->GetURL(kStartupVisibilityPath);
  shell()->LoadURL(page_url);
  ASSERT_TRUE(WaitForLoadStop(shell()->web_contents()));
  ASSERT_TRUE(WaitForLoadStop(shell()->splash_screen_web_contents()));
  ASSERT_NE(shell()->splash_screen_web_contents(), nullptr);

  aura::Window* host_window = Shell::GetPlatform()->GetNativeWindow(shell());
  aura::Window* main_window = shell()->web_contents()->GetNativeView();
  aura::Window* splash_window =
      shell()->splash_screen_web_contents()->GetNativeView();
  ASSERT_NE(host_window, nullptr);
  ASSERT_NE(main_window, nullptr);
  ASSERT_NE(splash_window, nullptr);

  aura::client::FocusClient* focus_client =
      aura::client::GetFocusClient(host_window);
  ASSERT_NE(focus_client, nullptr);

  // Native Aura focus must be on the splash window, not the main window.
  aura::Window* focused_during_splash = focus_client->GetFocusedWindow();
  ASSERT_NE(focused_during_splash, nullptr);
  EXPECT_TRUE(splash_window->Contains(focused_during_splash));
  EXPECT_FALSE(main_window->Contains(focused_during_splash));

  // Main-page window.focus() must not steal focus away from the splash overlay.
  ASSERT_TRUE(ExecJs(shell()->web_contents(), "window.focus();"));
  EXPECT_TRUE(splash_window->Contains(focus_client->GetFocusedWindow()));

  // Native Aura key events while the splash is up must land on the splash
  // screen and never reach the main page.
  ASSERT_TRUE(ExecJs(shell()->splash_screen_web_contents(), R"(
      window.__splashKeyPromise = new Promise((resolve) => {
        document.addEventListener('keydown', (event) => resolve(event.key),
                                  {once: true});
      });
      true;
  )"));
  DispatchNativeKeyPress(host_window, ui::VKEY_A, ui::DomCode::US_A);
  EXPECT_EQ("a", EvalJs(shell()->splash_screen_web_contents(),
                        "window.__splashKeyPromise"));
  EXPECT_EQ(0, EvalJs(shell()->web_contents(), "window.__receivedKeys.length"));

  // Dismiss the splash screen via its normal close path and wait for teardown.
  ASSERT_TRUE(ExecJs(shell()->splash_screen_web_contents(), "window.close();"));
  splash_destroyed_waiter.Wait();
  ASSERT_EQ(shell()->splash_screen_web_contents(), nullptr);

  // Native Aura focus must now be on the main window and deliver key events.
  aura::Window* focused_after_dismiss = focus_client->GetFocusedWindow();
  ASSERT_NE(focused_after_dismiss, nullptr);
  EXPECT_TRUE(main_window->Contains(focused_after_dismiss));

  ASSERT_TRUE(ExecJs(shell()->web_contents(), R"(
      window.__nextKeyPromise = new Promise((resolve) => {
        window.__resolveNextKey = resolve;
      });
      true;
  )"));
  DispatchNativeKeyPress(host_window, ui::VKEY_A, ui::DomCode::US_A);
  EXPECT_EQ("a", EvalJs(shell()->web_contents(), "window.__nextKeyPromise"));
}

// User journey: A user launches Cobalt with video splash and
// HideMainPageDuringVideoSplashScreen enabled, the main page finishes loading
// and is hidden while waiting for the splash timer, and the OS conceals and
// reveals the window before the timer expires. Re-showing the widget on reveal
// must keep the main page HIDDEN until the splash screen dismisses, avoiding
// video decoder contention, and then restore the main page to VISIBLE on
// dismissal.
IN_PROC_BROWSER_TEST_F(SplashScreenVisibilityVideoConcealRevealBrowserTest,
                       ConcealAndRevealWhileMainHiddenForVideoSplash) {
  ASSERT_NE(shell(), nullptr);
  ASSERT_NE(shell()->web_contents(), nullptr);
  ASSERT_NE(shell()->splash_screen_web_contents(), nullptr);

  WebContentsVisibilityWaiter hidden_waiter(shell()->web_contents(),
                                            Visibility::HIDDEN);
  WebContentsDestroyedWaiter splash_destroyed_waiter(
      shell()->splash_screen_web_contents());

  const GURL page_url = embedded_test_server()->GetURL(kStartupVisibilityPath);
  shell()->LoadURL(page_url);
  ASSERT_TRUE(WaitForLoadStop(shell()->web_contents()));
  ASSERT_TRUE(WaitForLoadStop(shell()->splash_screen_web_contents()));

  // Wait for ScheduleSwitchToMainWebContents() to hide the main page while the
  // 30s video splash timer is running.
  hidden_waiter.Wait();
  ASSERT_NE(shell()->splash_screen_web_contents(), nullptr);
  ASSERT_TRUE(shell()->is_hiding_main_page_for_splash());
  ASSERT_EQ(shell()->web_contents()->GetVisibility(), Visibility::HIDDEN);

  aura::Window* host_window = Shell::GetPlatform()->GetNativeWindow(shell());
  aura::Window* main_window = shell()->web_contents()->GetNativeView();
  ASSERT_NE(host_window, nullptr);
  ASSERT_NE(main_window, nullptr);

  // Simulate conceal followed by reveal while still waiting for the video
  // splash timer (SetContentsOnReveal -> LoadSplashScreenContents +
  // MapWindowShell -> Show).
  host_window->Hide();
  EXPECT_EQ(shell()->web_contents()->GetVisibility(), Visibility::HIDDEN);

  Shell::GetPlatform()->LoadSplashScreenContents(shell());
  host_window->Show();

  // Showing the widget must not unhide the main page before splash dismissal.
  EXPECT_EQ(main_window->GetOcclusionState(),
            aura::Window::OcclusionState::HIDDEN);
  EXPECT_EQ(shell()->web_contents()->GetVisibility(), Visibility::HIDDEN);

  // Dismissing the splash screen restores the main WebView and marks it
  // visible again.
  ASSERT_TRUE(ExecJs(shell()->splash_screen_web_contents(), "window.close();"));
  splash_destroyed_waiter.Wait();
  ASSERT_EQ(shell()->splash_screen_web_contents(), nullptr);
  EXPECT_FALSE(shell()->is_hiding_main_page_for_splash());
  EXPECT_EQ(main_window->GetOcclusionState(),
            aura::Window::OcclusionState::VISIBLE);
  EXPECT_EQ(shell()->web_contents()->GetVisibility(), Visibility::VISIBLE);
}

}  // namespace

}  // namespace content
