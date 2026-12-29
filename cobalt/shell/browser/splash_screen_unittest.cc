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

#include <memory>
#include <string>
#include <vector>

#include "base/test/metrics/histogram_tester.h"
#include "base/test/scoped_feature_list.h"
#include "build/build_config.h"
#include "cobalt/browser/features.h"
#include "cobalt/browser/lifecycle/cobalt_lifecycle_manager.h"
#include "cobalt/shell/browser/shell.h"
#include "cobalt/shell/browser/shell_test_support.h"
#include "cobalt/shell/browser/splash_cache_reader.h"
#include "cobalt/shell/browser/splash_screen_metrics.h"
#include "cobalt/shell/browser/splash_screen_web_contents_observer.h"
#include "cobalt/shell/common/shell_switches.h"
#include "content/browser/aggregation_service/aggregatable_report.h"
#include "content/public/browser/media_player_id.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/navigation_entry.h"
#include "content/public/browser/web_contents_observer.h"
#include "content/public/common/content_features.h"
#include "content/test/test_web_contents.h"
#include "testing/gmock/include/gmock/gmock.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "url/gurl.h"

#if BUILDFLAG(USE_STARBOARD_MEDIA)
#include "media/base/starboard/sbmedia_interface.h"
#include "media/starboard/mock_sbplayer_interface.h"
#include "media/starboard/sbplayer_interface.h"
#include "starboard/media.h"
#include "starboard/player.h"
#endif  // BUILDFLAG(USE_STARBOARD_MEDIA)

using testing::_;

namespace content {

// Stub required to satisfy linker dependencies when the aggregation service
// is not linked in this unit test target.
void AggregatableReport::Provider::SetDisableEncryptionForTestingTool(
    bool should_disable) {}

class SplashScreenTest : public ShellTestBase {
 public:
  SplashScreenTest() {
    // The tests are for the image splash screen, unless they enable the video
    // one, which some platforms enable by default, e.g., tvOS.
    scoped_feature_list_.InitAndDisableFeature(
        cobalt::features::kForceVideoSplashScreen);
  }

  void SetUp() override {
    ShellTestBase::SetUp();
    // splash.html plays its video, unless a test says otherwise.
    Shell::SetCanSplashScreenPlayVideoForTesting(true);
    InitializeShell(true /* is_visible */);
    // Each test is a new launch that starts at t=0.
    SplashScreenMetrics::ResetForTesting();
    SplashScreenMetrics::SetAppStartTime(base::TimeTicks::Now());
  }

  void TearDown() override {
    SplashScreenMetrics::ResetForTesting();
    Shell::SetCanSplashScreenPlayVideoForTesting(std::nullopt);
    ShellTestBase::TearDown();
  }

 protected:
  void CallLoadProgressChanged(Shell* shell, double progress) {
    shell->LoadProgressChanged(progress);
  }

  void CallLoadSplashScreenWebContents(Shell* shell) {
    shell->LoadSplashScreenWebContents();
  }

  void CallClosingSplashScreenWebContents(Shell* shell) {
    shell->ClosingSplashScreenWebContents();
  }

  void CallDidStopLoading(Shell* shell) { shell->DidStopLoading(); }

  void CallOnSplashScreenLoadComplete(Shell* shell) {
    shell->OnSplashScreenLoadComplete();
  }

  void CallDidFirstVisuallyNonEmptyPaint(Shell* shell) {
    shell->DidFirstVisuallyNonEmptyPaint();
  }

  void CallOnSplashScreenVideoStarted(Shell* shell) {
    shell->OnSplashScreenVideoStarted();
  }

  void CallOnSplashScreenVideoSupportChecked(Shell* shell,
                                             bool can_play_video) {
    shell->OnSplashScreenVideoSupportChecked(can_play_video);
  }

  void CallOnNativeSplashVideoFirstFrame(Shell* shell) {
    shell->OnNativeSplashVideoFirstFrame();
  }

  void CallOnNativeSplashVideoEnded(Shell* shell) {
    shell->OnNativeSplashVideoEnded();
  }

  // As if the splash screen video started playing natively.
  void SetAwaitingNativeSplashVideoFirstFrame(Shell* shell) {
    shell->awaiting_splash_video_first_frame_ = true;
  }

  // As with NativeVideoSplashScreen, until the video plays natively.
  void ShowNativeSplashVideoHole(Shell* shell) {
    shell->LoadSplashScreenURL(Shell::SplashScreenPage::kNativeVideoHole);
    shell->awaiting_splash_video_first_frame_ = true;
  }

  void CallOnNativeSplashVideoError(Shell* shell,
                                    NativeSplashVideoPlayer::Error error) {
    shell->OnNativeSplashVideoError(error);
  }

  // As when the app is concealed.
  void CallStopNativeSplashVideo(Shell* shell) {
    shell->StopNativeSplashVideo();
  }

  // As when the splash screen's page reports its load progress.
  void CallSplashScreenLoadProgressChanged(Shell* shell, double progress) {
    static_cast<WebContentsObserver*>(GetSplashScreenWebContentsObserver(shell))
        ->LoadProgressChanged(progress);
  }

  Shell::State GetSplashState(Shell* shell) { return shell->splash_state_; }

  bool IsMainFrameLoaded(Shell* shell) { return shell->is_main_frame_loaded_; }

  bool HasSwitchedToMainFrame(Shell* shell) {
    return shell->has_switched_to_main_frame_;
  }

  WebContents* GetSplashScreenWebContents(Shell* shell) {
    return shell->splash_screen_web_contents_.get();
  }

  SplashScreenWebContentsObserver* GetSplashScreenWebContentsObserver(
      Shell* shell) {
    return shell->splash_screen_web_contents_observer_.get();
  }

  // Returns the URL the splash screen WebContents is navigating to.
  GURL GetPendingSplashScreenURL(Shell* shell) {
    NavigationEntry* entry =
        GetSplashScreenWebContents(shell)->GetController().GetPendingEntry();
    return entry ? entry->GetURL() : GURL();
  }

  Shell* CreateShell(std::unique_ptr<WebContents> web_contents,
                     std::unique_ptr<WebContents> splash_contents,
                     const std::string& topic = "") {
    EXPECT_CALL(*platform_, SetContents(_));
    Shell* shell =
        new Shell(std::move(web_contents), std::move(splash_contents),
                  /*should_set_delegate=*/false, topic,
                  /*skip_for_testing=*/true);
    platform_->CreatePlatformWindow(shell, gfx::Size(1920, 1080));
    Shell::FinishShellInitialization(shell);
    return shell;
  }

  Shell* CreateShellWithSplashScreen(const std::string& topic = "") {
    WebContents::CreateParams create_params(browser_context());
    create_params.desired_renderer_state =
        WebContents::CreateParams::kNoRendererProcess;
    return CreateShell(
        std::unique_ptr<WebContents>(TestWebContents::Create(create_params)),
        std::unique_ptr<WebContents>(TestWebContents::Create(create_params)),
        topic);
  }

  void ExpectStateUninitialized(Shell* shell) {
    EXPECT_EQ(GetSplashState(shell), Shell::STATE_SPLASH_SCREEN_UNINITIALIZED);
  }

  void ExpectStateInitialized(Shell* shell) {
    EXPECT_EQ(GetSplashState(shell), Shell::STATE_SPLASH_SCREEN_INITIALIZED);
  }

  void ExpectStateStarted(Shell* shell) {
    EXPECT_EQ(GetSplashState(shell), Shell::STATE_SPLASH_SCREEN_STARTED);
  }

  void ExpectStateEnded(Shell* shell) {
    EXPECT_EQ(GetSplashState(shell), Shell::STATE_SPLASH_SCREEN_ENDED);
  }

 private:
  base::test::ScopedFeatureList scoped_feature_list_;
};

TEST_F(SplashScreenTest, ParallelLoading) {
  WebContents::CreateParams create_params(browser_context());
  create_params.desired_renderer_state =
      WebContents::CreateParams::kNoRendererProcess;
  std::unique_ptr<WebContents> web_contents(
      TestWebContents::Create(create_params));
  std::unique_ptr<WebContents> splash_contents(
      TestWebContents::Create(create_params));

  EXPECT_CALL(*platform_, CreatePlatformWindow(_, _));
  Shell* shell =
      CreateShell(std::move(web_contents), std::move(splash_contents));

  ExpectStateInitialized(shell);
  EXPECT_CALL(*platform_, LoadSplashScreenContents(shell));
  CallLoadSplashScreenWebContents(shell);
  ExpectStateStarted(shell);
  CallOnSplashScreenLoadComplete(shell);
  EXPECT_CALL(*platform_, UpdateContents(shell)).Times(0);
  CallLoadProgressChanged(shell, 1.0);
  EXPECT_TRUE(IsMainFrameLoaded(shell));
  EXPECT_FALSE(HasSwitchedToMainFrame(shell));
  EXPECT_CALL(*platform_, UpdateContents(shell)).Times(1);
  task_environment()->FastForwardBy(base::Milliseconds(1600));
  EXPECT_TRUE(HasSwitchedToMainFrame(shell));
  EXPECT_EQ(GetSplashScreenWebContents(shell), nullptr);
  EXPECT_CALL(*platform_, DestroyShell(shell));
  EXPECT_CALL(*platform_, CleanUp(shell));
  shell->Close();
}

TEST_F(SplashScreenTest, EarlyMainContentLoad) {
  WebContents::CreateParams create_params(browser_context());
  create_params.desired_renderer_state =
      WebContents::CreateParams::kNoRendererProcess;
  std::unique_ptr<WebContents> web_contents(
      TestWebContents::Create(create_params));
  std::unique_ptr<WebContents> splash_contents(
      TestWebContents::Create(create_params));

  EXPECT_CALL(*platform_, CreatePlatformWindow(_, _));
  Shell* shell =
      CreateShell(std::move(web_contents), std::move(splash_contents));

  EXPECT_CALL(*platform_, LoadSplashScreenContents(shell));
  CallLoadSplashScreenWebContents(shell);
  CallOnSplashScreenLoadComplete(shell);
  CallLoadProgressChanged(shell, 1.0);
  EXPECT_FALSE(HasSwitchedToMainFrame(shell));
  EXPECT_CALL(*platform_, UpdateContents(shell)).Times(1);
  task_environment()->FastForwardBy(base::Milliseconds(1600));
  EXPECT_TRUE(HasSwitchedToMainFrame(shell));
  EXPECT_CALL(*platform_, DestroyShell(shell));
  EXPECT_CALL(*platform_, CleanUp(shell));
  shell->Close();
}

TEST_F(SplashScreenTest, SplashClosesBeforeMainLoad) {
  WebContents::CreateParams create_params(browser_context());
  create_params.desired_renderer_state =
      WebContents::CreateParams::kNoRendererProcess;
  std::unique_ptr<WebContents> web_contents(
      TestWebContents::Create(create_params));
  std::unique_ptr<WebContents> splash_contents(
      TestWebContents::Create(create_params));

  EXPECT_CALL(*platform_, CreatePlatformWindow(_, _));
  Shell* shell =
      CreateShell(std::move(web_contents), std::move(splash_contents));

  CallLoadSplashScreenWebContents(shell);
  CallClosingSplashScreenWebContents(shell);
  ExpectStateEnded(shell);
  EXPECT_FALSE(HasSwitchedToMainFrame(shell));
  EXPECT_CALL(*platform_, UpdateContents(shell)).Times(1);
  CallLoadProgressChanged(shell, 1.0);
  EXPECT_TRUE(HasSwitchedToMainFrame(shell));
  EXPECT_CALL(*platform_, DestroyShell(shell));
  EXPECT_CALL(*platform_, CleanUp(shell));
  shell->Close();
}

TEST_F(SplashScreenTest, MainContentLoadAfterSplashEnd) {
  WebContents::CreateParams create_params(browser_context());
  create_params.desired_renderer_state =
      WebContents::CreateParams::kNoRendererProcess;
  std::unique_ptr<WebContents> web_contents(
      TestWebContents::Create(create_params));
  std::unique_ptr<WebContents> splash_contents(
      TestWebContents::Create(create_params));

  EXPECT_CALL(*platform_, CreatePlatformWindow(_, _));
  Shell* shell =
      CreateShell(std::move(web_contents), std::move(splash_contents));

  CallLoadSplashScreenWebContents(shell);
  CallClosingSplashScreenWebContents(shell);
  ExpectStateEnded(shell);
  EXPECT_CALL(*platform_, UpdateContents(shell)).Times(1);
  CallLoadProgressChanged(shell, 1.0);
  EXPECT_TRUE(HasSwitchedToMainFrame(shell));
  EXPECT_CALL(*platform_, DestroyShell(shell));
  EXPECT_CALL(*platform_, CleanUp(shell));
  shell->Close();
}

#if defined(USE_AURA) && BUILDFLAG(IS_STARBOARD)
// Verifies that a reveal while the splash screen is still up shows the splash
// screen again, not the main WebContents.
TEST_F(SplashScreenTest, RevealDuringSplashShowsSplash) {
  EXPECT_CALL(*platform_, CreatePlatformWindow(_, _));
  Shell* shell = CreateShellWithSplashScreen();
  CallLoadSplashScreenWebContents(shell);
  ExpectStateStarted(shell);

  EXPECT_CALL(*platform_, LoadSplashScreenContents(shell));
  EXPECT_CALL(*platform_, SetContents(_)).Times(0);
  static_cast<cobalt::CobaltLifecycleManagerObserver*>(platform_.get())
      ->OnProactiveMapWindow(shell->web_contents());
  testing::Mock::VerifyAndClearExpectations(platform_.get());

  EXPECT_CALL(*platform_, DestroyShell(shell));
  EXPECT_CALL(*platform_, CleanUp(shell));
  shell->Close();
}

// Verifies that a reveal after the switch to the main WebContents shows it.
TEST_F(SplashScreenTest, RevealAfterSplashShowsMain) {
  EXPECT_CALL(*platform_, CreatePlatformWindow(_, _));
  Shell* shell = CreateShellWithSplashScreen();
  CallLoadSplashScreenWebContents(shell);
  CallClosingSplashScreenWebContents(shell);
  EXPECT_CALL(*platform_, UpdateContents(shell));
  CallLoadProgressChanged(shell, 1.0);
  EXPECT_TRUE(HasSwitchedToMainFrame(shell));

  EXPECT_CALL(*platform_, LoadSplashScreenContents(_)).Times(0);
  EXPECT_CALL(*platform_, SetContents(shell));
  static_cast<cobalt::CobaltLifecycleManagerObserver*>(platform_.get())
      ->OnProactiveMapWindow(shell->web_contents());
  testing::Mock::VerifyAndClearExpectations(platform_.get());

  EXPECT_CALL(*platform_, DestroyShell(shell));
  EXPECT_CALL(*platform_, CleanUp(shell));
  shell->Close();
}
#endif  // defined(USE_AURA) && BUILDFLAG(IS_STARBOARD)

TEST_F(SplashScreenTest, DestroyShellWhileSwitching) {
  WebContents::CreateParams create_params(browser_context());
  create_params.desired_renderer_state =
      WebContents::CreateParams::kNoRendererProcess;
  std::unique_ptr<WebContents> web_contents(
      TestWebContents::Create(create_params));
  std::unique_ptr<WebContents> splash_contents(
      TestWebContents::Create(create_params));

  EXPECT_CALL(*platform_, CreatePlatformWindow(_, _));
  Shell* shell =
      CreateShell(std::move(web_contents), std::move(splash_contents));

  CallLoadSplashScreenWebContents(shell);
  CallOnSplashScreenLoadComplete(shell);
  CallLoadProgressChanged(shell, 1.0);
  EXPECT_CALL(*platform_, DestroyShell(shell));
  EXPECT_CALL(*platform_, CleanUp(shell));
  shell->Close();
  // Fast forward time to trigger any pending tasks.
  task_environment()->FastForwardBy(base::Milliseconds(1600));
}

TEST_F(SplashScreenTest, MainContentLoadFailure) {
  WebContents::CreateParams create_params(browser_context());
  create_params.desired_renderer_state =
      WebContents::CreateParams::kNoRendererProcess;
  std::unique_ptr<WebContents> web_contents(
      TestWebContents::Create(create_params));
  std::unique_ptr<WebContents> splash_contents(
      TestWebContents::Create(create_params));

  EXPECT_CALL(*platform_, CreatePlatformWindow(_, _));
  Shell* shell =
      CreateShell(std::move(web_contents), std::move(splash_contents));
  CallLoadSplashScreenWebContents(shell);
  CallLoadProgressChanged(shell, 0.5);
  task_environment()->FastForwardBy(base::Milliseconds(1600));
  EXPECT_FALSE(IsMainFrameLoaded(shell));
  EXPECT_FALSE(HasSwitchedToMainFrame(shell));
  EXPECT_NE(GetSplashScreenWebContents(shell), nullptr);
  EXPECT_CALL(*platform_, DestroyShell(shell));
  EXPECT_CALL(*platform_, CleanUp(shell));
  shell->Close();
}

TEST_F(SplashScreenTest, NoSplashScreen) {
  WebContents::CreateParams create_params(browser_context());
  create_params.desired_renderer_state =
      WebContents::CreateParams::kNoRendererProcess;
  std::unique_ptr<WebContents> web_contents(
      TestWebContents::Create(create_params));

  Shell* shell = CreateShell(std::move(web_contents), nullptr);

  EXPECT_FALSE(
      IsMainFrameLoaded(shell));  // This flag is only set in splash flow
  EXPECT_FALSE(HasSwitchedToMainFrame(shell));
  task_environment()->FastForwardBy(base::Milliseconds(1600));
  ExpectStateUninitialized(shell);
  EXPECT_CALL(*platform_, DestroyShell(shell));
  EXPECT_CALL(*platform_, CleanUp(shell));
  shell->Close();
}

TEST_F(SplashScreenTest, SplashClosesDuringDelay) {
  WebContents::CreateParams create_params(browser_context());
  create_params.desired_renderer_state =
      WebContents::CreateParams::kNoRendererProcess;
  std::unique_ptr<WebContents> web_contents(
      TestWebContents::Create(create_params));
  std::unique_ptr<WebContents> splash_contents(
      TestWebContents::Create(create_params));

  EXPECT_CALL(*platform_, CreatePlatformWindow(_, _));
  Shell* shell =
      CreateShell(std::move(web_contents), std::move(splash_contents));

  CallLoadSplashScreenWebContents(shell);
  CallLoadProgressChanged(shell, 1.0);
  EXPECT_TRUE(IsMainFrameLoaded(shell));
  EXPECT_FALSE(HasSwitchedToMainFrame(shell));
  EXPECT_CALL(*platform_, UpdateContents(shell)).Times(1);
  CallClosingSplashScreenWebContents(shell);
  ExpectStateEnded(shell);
  EXPECT_TRUE(HasSwitchedToMainFrame(shell));
  task_environment()->FastForwardBy(base::Milliseconds(1600));
  EXPECT_CALL(*platform_, DestroyShell(shell));
  EXPECT_CALL(*platform_, CleanUp(shell));
  shell->Close();
}

TEST_F(SplashScreenTest, MultipleLoadProgressEvents) {
  WebContents::CreateParams create_params(browser_context());
  create_params.desired_renderer_state =
      WebContents::CreateParams::kNoRendererProcess;
  std::unique_ptr<WebContents> web_contents(
      TestWebContents::Create(create_params));
  std::unique_ptr<WebContents> splash_contents(
      TestWebContents::Create(create_params));

  EXPECT_CALL(*platform_, CreatePlatformWindow(_, _));
  Shell* shell =
      CreateShell(std::move(web_contents), std::move(splash_contents));

  CallLoadSplashScreenWebContents(shell);
  CallOnSplashScreenLoadComplete(shell);
  CallLoadProgressChanged(shell, 0.5);
  EXPECT_FALSE(IsMainFrameLoaded(shell));
  CallLoadProgressChanged(shell, 1.0);
  EXPECT_TRUE(IsMainFrameLoaded(shell));
  EXPECT_CALL(*platform_, UpdateContents(shell)).Times(1);
  task_environment()->FastForwardBy(base::Milliseconds(1600));
  EXPECT_TRUE(HasSwitchedToMainFrame(shell));
  EXPECT_CALL(*platform_, DestroyShell(shell));
  EXPECT_CALL(*platform_, CleanUp(shell));
  shell->Close();
}

TEST_F(SplashScreenTest, SplashTimeoutExceededBeforeMainLoad) {
  WebContents::CreateParams create_params(browser_context());
  create_params.desired_renderer_state =
      WebContents::CreateParams::kNoRendererProcess;
  std::unique_ptr<WebContents> web_contents(
      TestWebContents::Create(create_params));
  std::unique_ptr<WebContents> splash_contents(
      TestWebContents::Create(create_params));

  EXPECT_CALL(*platform_, CreatePlatformWindow(_, _));
  Shell* shell =
      CreateShell(std::move(web_contents), std::move(splash_contents));
  CallLoadSplashScreenWebContents(shell);
  CallOnSplashScreenLoadComplete(shell);
  task_environment_.FastForwardBy(base::Milliseconds(2000));
  EXPECT_CALL(*platform_, UpdateContents(shell)).Times(1);
  CallLoadProgressChanged(shell, 1.0);
  task_environment()->RunUntilIdle();
  EXPECT_TRUE(HasSwitchedToMainFrame(shell));
  EXPECT_CALL(*platform_, DestroyShell(shell));
  EXPECT_CALL(*platform_, CleanUp(shell));
  shell->Close();
}

TEST_F(SplashScreenTest, MainContentLoadBeforeSplashStart) {
  WebContents::CreateParams create_params(browser_context());
  create_params.desired_renderer_state =
      WebContents::CreateParams::kNoRendererProcess;
  std::unique_ptr<WebContents> web_contents(
      TestWebContents::Create(create_params));
  std::unique_ptr<WebContents> splash_contents(
      TestWebContents::Create(create_params));

  EXPECT_CALL(*platform_, CreatePlatformWindow(_, _));
  Shell* shell =
      CreateShell(std::move(web_contents), std::move(splash_contents));

  CallLoadProgressChanged(shell, 1.0);
  EXPECT_CALL(*platform_, LoadSplashScreenContents(shell));
  CallLoadSplashScreenWebContents(shell);
  CallOnSplashScreenLoadComplete(shell);
  EXPECT_CALL(*platform_, UpdateContents(shell)).Times(1);
  task_environment()->FastForwardBy(base::Milliseconds(2000));
  EXPECT_TRUE(HasSwitchedToMainFrame(shell));
  EXPECT_CALL(*platform_, DestroyShell(shell));
  EXPECT_CALL(*platform_, CleanUp(shell));
  shell->Close();
}

TEST_F(SplashScreenTest, MainContentDidStopLoadingFallback) {
  WebContents::CreateParams create_params(browser_context());
  create_params.desired_renderer_state =
      WebContents::CreateParams::kNoRendererProcess;
  std::unique_ptr<WebContents> web_contents(
      TestWebContents::Create(create_params));
  std::unique_ptr<WebContents> splash_contents(
      TestWebContents::Create(create_params));

  EXPECT_CALL(*platform_, CreatePlatformWindow(_, _));
  Shell* shell =
      CreateShell(std::move(web_contents), std::move(splash_contents));

  CallLoadSplashScreenWebContents(shell);
  CallOnSplashScreenLoadComplete(shell);
  CallLoadProgressChanged(shell, 0.9);
  EXPECT_FALSE(IsMainFrameLoaded(shell));
  EXPECT_FALSE(HasSwitchedToMainFrame(shell));
  CallDidStopLoading(shell);
  EXPECT_TRUE(IsMainFrameLoaded(shell));
  EXPECT_CALL(*platform_, UpdateContents(shell)).Times(1);
  task_environment()->FastForwardBy(base::Milliseconds(1600));
  EXPECT_TRUE(HasSwitchedToMainFrame(shell));
  EXPECT_CALL(*platform_, DestroyShell(shell));
  EXPECT_CALL(*platform_, CleanUp(shell));
  shell->Close();
}

TEST_F(SplashScreenTest, PreloadSkipsSplashScreen) {
  // Re-initialize Shell in a hidden (preloaded) state for this test.
  ClearPlatform();
  Shell::Shutdown();
  InitializeShell(false /* is_visible */);

  // Attempt to create a window with a splash screen requested.
  Shell* shell = Shell::CreateNewWindow(
      browser_context(), GURL("about:blank"), nullptr, gfx::Size(),
      true /* create_splash_screen_web_contents */);

  // Verify that the main contents exist but the splash screen was skipped.
  ASSERT_NE(shell->web_contents(), nullptr);
  EXPECT_EQ(shell->splash_screen_web_contents(), nullptr);
  ExpectStateUninitialized(shell);

  // Verify that the main contents are initially hidden.
  EXPECT_EQ(shell->web_contents()->GetVisibility(), Visibility::HIDDEN);

  EXPECT_CALL(*platform_, DestroyShell(shell));
  EXPECT_CALL(*platform_, CleanUp(shell));
  shell->Close();
}

TEST_F(SplashScreenTest, SplashTimerStartsOnLoadComplete) {
  WebContents::CreateParams create_params(browser_context_.get());
  create_params.desired_renderer_state =
      WebContents::CreateParams::kNoRendererProcess;
  std::unique_ptr<WebContents> web_contents(
      TestWebContents::Create(create_params));
  std::unique_ptr<WebContents> splash_contents(
      TestWebContents::Create(create_params));
  Shell* shell =
      CreateShell(std::move(web_contents), std::move(splash_contents));
  CallLoadSplashScreenWebContents(shell);
  CallLoadProgressChanged(shell, 1.0);
  EXPECT_TRUE(IsMainFrameLoaded(shell));
  task_environment_.FastForwardBy(base::Seconds(10));
  EXPECT_FALSE(HasSwitchedToMainFrame(shell));
  CallOnSplashScreenLoadComplete(shell);
  EXPECT_FALSE(HasSwitchedToMainFrame(shell));
  EXPECT_CALL(*platform_, UpdateContents(shell)).Times(1);
  task_environment_.FastForwardBy(base::Milliseconds(1600));
  EXPECT_TRUE(HasSwitchedToMainFrame(shell));
  shell->Close();
}

TEST_F(SplashScreenTest,
       HideSystemSplashScreenOnSplashDidFirstVisuallyNonEmptyPaint) {
  Shell::ResetSystemSplashScreenForTesting();
  WebContents::CreateParams create_params(browser_context());
  create_params.desired_renderer_state =
      WebContents::CreateParams::kNoRendererProcess;
  std::unique_ptr<WebContents> splash_contents(
      TestWebContents::Create(create_params));
  SplashScreenWebContentsObserver observer(
      splash_contents.get(), /*on_load_complete=*/base::DoNothing(),
      /*on_startup_event=*/base::DoNothing());

  // First paint of splash screen should trigger system splash dismissal.
  observer.DidFirstVisuallyNonEmptyPaint();

  // Subsequent calls should be safe no-ops.
  observer.DidFirstVisuallyNonEmptyPaint();
}

TEST_F(
    SplashScreenTest,
    HideSystemSplashScreenOnMainDidFirstVisuallyNonEmptyPaintWhenSplashSkipped) {
  Shell::ResetSystemSplashScreenForTesting();
  WebContents::CreateParams create_params(browser_context());
  create_params.desired_renderer_state =
      WebContents::CreateParams::kNoRendererProcess;
  std::unique_ptr<WebContents> web_contents(
      TestWebContents::Create(create_params));
  Shell* shell = CreateShell(std::move(web_contents), nullptr);

  // When splash is omitted, first paint on the main page dismisses the system
  // splash.
  CallDidFirstVisuallyNonEmptyPaint(shell);

  // Subsequent calls should be safe no-ops.
  CallDidFirstVisuallyNonEmptyPaint(shell);
  shell->Close();
}

TEST_F(SplashScreenTest,
       HideSystemSplashScreenWhenSplashScreenFeatureDisabled) {
  Shell::ResetSystemSplashScreenForTesting();
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndEnableFeature(
      cobalt::features::kDisableSplashScreen);
  EXPECT_FALSE(switches::ShouldCreateSplashScreen());

  EXPECT_CALL(*platform_, SetContents(_));
  Shell* shell =
      Shell::CreateNewWindow(browser_context(), GURL("about:blank"), nullptr,
                             gfx::Size(), switches::ShouldCreateSplashScreen());

  ASSERT_NE(shell->web_contents(), nullptr);
  EXPECT_EQ(shell->splash_screen_web_contents(), nullptr);

  // When splash is disabled by feature/flag, first paint on the main page
  // dismisses the system splash.
  CallDidFirstVisuallyNonEmptyPaint(shell);

  // Subsequent calls should be safe no-ops.
  CallDidFirstVisuallyNonEmptyPaint(shell);

  EXPECT_CALL(*platform_, DestroyShell(shell));
  EXPECT_CALL(*platform_, CleanUp(shell));
  shell->Close();
}

TEST_F(SplashScreenTest, SplashTimeoutFromFeatureParam) {
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndEnableFeatureWithParameters(
      cobalt::features::kSplashScreenConfig,
      {{cobalt::features::kSplashScreenTimeoutParam.name, "3s"}});
  Shell* shell = CreateShellWithSplashScreen();

  CallLoadSplashScreenWebContents(shell);
  CallOnSplashScreenLoadComplete(shell);
  CallLoadProgressChanged(shell, 1.0);
  EXPECT_TRUE(IsMainFrameLoaded(shell));

  // The default 1500ms timeout is overridden by the feature param.
  EXPECT_CALL(*platform_, UpdateContents(shell)).Times(0);
  task_environment()->FastForwardBy(base::Milliseconds(2900));
  EXPECT_FALSE(HasSwitchedToMainFrame(shell));

  EXPECT_CALL(*platform_, UpdateContents(shell)).Times(1);
  task_environment()->FastForwardBy(base::Milliseconds(200));
  EXPECT_TRUE(HasSwitchedToMainFrame(shell));

  EXPECT_CALL(*platform_, DestroyShell(shell));
  EXPECT_CALL(*platform_, CleanUp(shell));
  shell->Close();
}

TEST_F(SplashScreenTest, NativeVideoFirstFrameStartsSplashTimer) {
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndEnableFeatureWithParameters(
      cobalt::features::kSplashScreenConfig,
      {{cobalt::features::kSplashScreenTimeoutParam.name, "3s"}});
  Shell* shell = CreateShellWithSplashScreen();

  CallLoadSplashScreenWebContents(shell);
  CallLoadProgressChanged(shell, 1.0);
  EXPECT_TRUE(IsMainFrameLoaded(shell));
  task_environment()->FastForwardBy(base::Seconds(10));
  EXPECT_FALSE(HasSwitchedToMainFrame(shell));

  // The video shows before the transparent splash screen page finishes
  // loading, so the timeout counts from its first frame.
  CallOnNativeSplashVideoFirstFrame(shell);
  task_environment()->FastForwardBy(base::Milliseconds(1000));
  CallOnSplashScreenLoadComplete(shell);

  EXPECT_CALL(*platform_, UpdateContents(shell)).Times(0);
  task_environment()->FastForwardBy(base::Milliseconds(1900));
  EXPECT_FALSE(HasSwitchedToMainFrame(shell));

  EXPECT_CALL(*platform_, UpdateContents(shell)).Times(1);
  task_environment()->FastForwardBy(base::Milliseconds(200));
  EXPECT_TRUE(HasSwitchedToMainFrame(shell));

  EXPECT_CALL(*platform_, DestroyShell(shell));
  EXPECT_CALL(*platform_, CleanUp(shell));
  shell->Close();
}

TEST_F(SplashScreenTest, NativeVideoEndKeepsSplashScreenUntilTimeout) {
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndEnableFeatureWithParameters(
      cobalt::features::kSplashScreenConfig,
      {{cobalt::features::kSplashScreenTimeoutParam.name, "3s"}});
  Shell* shell = CreateShellWithSplashScreen();

  CallLoadSplashScreenWebContents(shell);
  CallOnNativeSplashVideoFirstFrame(shell);
  task_environment()->FastForwardBy(base::Milliseconds(1300));
  CallOnNativeSplashVideoEnded(shell);

  // The last frame of the video stays up until the timeout.
  task_environment()->FastForwardBy(base::Milliseconds(1600));
  ExpectStateStarted(shell);
  task_environment()->FastForwardBy(base::Milliseconds(200));
  ExpectStateEnded(shell);
  EXPECT_FALSE(HasSwitchedToMainFrame(shell));

  // The main frame then shows as soon as it loads.
  EXPECT_CALL(*platform_, UpdateContents(shell)).Times(1);
  CallLoadProgressChanged(shell, 1.0);
  EXPECT_TRUE(HasSwitchedToMainFrame(shell));

  EXPECT_CALL(*platform_, DestroyShell(shell));
  EXPECT_CALL(*platform_, CleanUp(shell));
  shell->Close();
}

TEST_F(SplashScreenTest, NativeVideoPageLoadWaitsForFirstFrame) {
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndEnableFeatureWithParameters(
      cobalt::features::kSplashScreenConfig,
      {{cobalt::features::kSplashScreenTimeoutParam.name, "3s"}});
  Shell* shell = CreateShellWithSplashScreen();

  CallLoadSplashScreenWebContents(shell);
  SetAwaitingNativeSplashVideoFirstFrame(shell);
  // The page of the video loads before the video shows anything.
  CallOnSplashScreenLoadComplete(shell);
  CallLoadProgressChanged(shell, 1.0);
  task_environment()->FastForwardBy(base::Milliseconds(1000));
  CallOnNativeSplashVideoFirstFrame(shell);

  // The timeout counts from the first frame.
  EXPECT_CALL(*platform_, UpdateContents(shell)).Times(0);
  task_environment()->FastForwardBy(base::Milliseconds(2900));
  EXPECT_FALSE(HasSwitchedToMainFrame(shell));

  EXPECT_CALL(*platform_, UpdateContents(shell)).Times(1);
  task_environment()->FastForwardBy(base::Milliseconds(200));
  EXPECT_TRUE(HasSwitchedToMainFrame(shell));

  EXPECT_CALL(*platform_, DestroyShell(shell));
  EXPECT_CALL(*platform_, CleanUp(shell));
  shell->Close();
}

TEST_F(SplashScreenTest, NativeVideoFirstFrameWaitIsBounded) {
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndEnableFeatureWithParameters(
      cobalt::features::kSplashScreenConfig,
      {{cobalt::features::kSplashScreenTimeoutParam.name, "3s"}});
  Shell* shell = CreateShellWithSplashScreen();

  CallLoadSplashScreenWebContents(shell);
  SetAwaitingNativeSplashVideoFirstFrame(shell);
  CallOnSplashScreenLoadComplete(shell);
  CallLoadProgressChanged(shell, 1.0);

  // Without a first frame, the timeout starts 2 s after the page loaded.
  EXPECT_CALL(*platform_, UpdateContents(shell)).Times(0);
  task_environment()->FastForwardBy(base::Milliseconds(4900));
  EXPECT_FALSE(HasSwitchedToMainFrame(shell));

  EXPECT_CALL(*platform_, UpdateContents(shell)).Times(1);
  task_environment()->FastForwardBy(base::Milliseconds(200));
  EXPECT_TRUE(HasSwitchedToMainFrame(shell));

  EXPECT_CALL(*platform_, DestroyShell(shell));
  EXPECT_CALL(*platform_, CleanUp(shell));
  shell->Close();
}

TEST_F(SplashScreenTest, NativeVideoErrorBeforeFirstFrameSwitchesToMainFrame) {
  Shell* shell = CreateShellWithSplashScreen();
  CallLoadSplashScreenWebContents(shell);
  ShowNativeSplashVideoHole(shell);

  // There's no other splash screen to fall back to: the main frame shows
  // instead, even if it hasn't loaded yet.
  EXPECT_CALL(*platform_, UpdateContents(shell)).Times(1);
  CallOnNativeSplashVideoError(shell,
                               NativeSplashVideoPlayer::Error::kPlaybackError);
  EXPECT_FALSE(IsMainFrameLoaded(shell));
  EXPECT_TRUE(HasSwitchedToMainFrame(shell));
  EXPECT_EQ(GetSplashScreenWebContents(shell), nullptr);

  EXPECT_CALL(*platform_, DestroyShell(shell));
  EXPECT_CALL(*platform_, CleanUp(shell));
  shell->Close();
}

TEST_F(SplashScreenTest, NativeVideoErrorAfterFirstFrameKeepsTheVideo) {
  Shell* shell = CreateShellWithSplashScreen();

  CallLoadSplashScreenWebContents(shell);
  ShowNativeSplashVideoHole(shell);
  CallOnNativeSplashVideoFirstFrame(shell);
  CallOnNativeSplashVideoError(
      shell, NativeSplashVideoPlayer::Error::kPlaybackErrorAfterFirstFrame);

  // The page isn't reloaded, which would restart the video.
  EXPECT_EQ(
      GetPendingSplashScreenURL(shell),
      GURL(std::string(switches::kSplashScreenURL) + "?native_video=true"));

  // The splash screen still ends 1.5 s after the first frame.
  CallLoadProgressChanged(shell, 1.0);
  EXPECT_CALL(*platform_, UpdateContents(shell)).Times(0);
  task_environment()->FastForwardBy(base::Milliseconds(1400));
  EXPECT_FALSE(HasSwitchedToMainFrame(shell));

  EXPECT_CALL(*platform_, UpdateContents(shell)).Times(1);
  task_environment()->FastForwardBy(base::Milliseconds(200));
  EXPECT_TRUE(HasSwitchedToMainFrame(shell));

  EXPECT_CALL(*platform_, DestroyShell(shell));
  EXPECT_CALL(*platform_, CleanUp(shell));
  shell->Close();
}

// Like splash.html when the platform doesn't play VP9: the image shows instead
// of the video, and its duration counts from when its page has loaded.
TEST_F(SplashScreenTest, NativeVideoUnsupportedShowsTheImage) {
  Shell* shell = CreateShellWithSplashScreen();
  CallLoadSplashScreenWebContents(shell);
  ShowNativeSplashVideoHole(shell);
  CallOnSplashScreenLoadComplete(shell);

  EXPECT_CALL(*platform_, UpdateContents(shell)).Times(0);
  CallOnNativeSplashVideoError(shell,
                               NativeSplashVideoPlayer::Error::kUnsupported);
  EXPECT_FALSE(HasSwitchedToMainFrame(shell));
  EXPECT_EQ(
      GetPendingSplashScreenURL(shell),
      GURL(std::string(switches::kSplashScreenURL) + "?force_image=true"));

  CallSplashScreenLoadProgressChanged(shell, 1.0);
  CallLoadProgressChanged(shell, 1.0);
  task_environment()->FastForwardBy(base::Milliseconds(1400));
  EXPECT_FALSE(HasSwitchedToMainFrame(shell));

  EXPECT_CALL(*platform_, UpdateContents(shell)).Times(1);
  task_environment()->FastForwardBy(base::Milliseconds(200));
  EXPECT_TRUE(HasSwitchedToMainFrame(shell));

  EXPECT_CALL(*platform_, DestroyShell(shell));
  EXPECT_CALL(*platform_, CleanUp(shell));
  shell->Close();
}

#if BUILDFLAG(USE_STARBOARD_MEDIA)
namespace {

class FakeSbMediaInterface : public media::SbMediaInterface {
 public:
  SbMediaSupportType CanPlayMimeAndKeySystem(
      const char* mime,
      const char* key_system) const override {
    return kSbMediaSupportTypeProbably;
  }
  bool CanChangeType(const char* current_mime,
                     const char* new_mime) const override {
    return false;
  }
  int GetAudioOutputCount() const override { return 0; }
  bool GetAudioConfiguration(
      int output_index,
      SbMediaAudioConfiguration* out_configuration) const override {
    return false;
  }
  int GetBufferAllocationUnit() const override { return 0; }
  int GetAudioBufferBudget() const override { return 0; }
  int64_t GetBufferGarbageCollectionDurationThreshold() const override {
    return 0;
  }
  int GetInitialBufferCapacity() const override { return 0; }
  bool IsBufferPoolAllocateOnDemand() const override { return false; }
  int GetVideoBufferBudget(SbMediaVideoCodec codec,
                           int resolution_width,
                           int resolution_height,
                           int bits_per_pixel) const override {
    return 0;
  }
};

class ScopedSbMediaInterfaceForTesting {
 public:
  explicit ScopedSbMediaInterfaceForTesting(
      media::SbMediaInterface* interface) {
    media::SetSbMediaInterfaceForTesting(interface);
  }
  ScopedSbMediaInterfaceForTesting(const ScopedSbMediaInterfaceForTesting&) =
      delete;
  ScopedSbMediaInterfaceForTesting& operator=(
      const ScopedSbMediaInterfaceForTesting&) = delete;
  ~ScopedSbMediaInterfaceForTesting() {
    media::SetSbMediaInterfaceForTesting(nullptr);
  }
};

}  // namespace

// Without EnableCachedSplashFile, e.g., by default or in Finch's crash safe
// mode, the native video splash screen doesn't read the video that the WebApp
// cached, which is recorded as skipped, and plays the built-in video instead.
TEST_F(SplashScreenTest,
       NativeVideoWithoutCachedSplashFilePlaysTheBuiltInVideo) {
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitWithFeatureStates(
      {{features::kNativeVideoSplashScreen, true},
       {cobalt::features::kEnableCachedSplashFile, false}});
  // The video checks codec support and plays with fake/mock Starboard APIs.
  FakeSbMediaInterface sbmedia;
  ScopedSbMediaInterfaceForTesting scoped_sbmedia(&sbmedia);
  testing::NiceMock<media::MockSbPlayerInterface> sbplayer;
  ON_CALL(sbplayer, Create(_, _, _, _, _, _, _, _))
      .WillByDefault(testing::InvokeWithoutArgs([] {
        return reinterpret_cast<SbPlayer>(new media::MockSbPlayer());
      }));
  media::ScopedSbPlayerInterfaceForTesting scoped_sbplayer(&sbplayer);
  base::HistogramTester histogram_tester;
  Shell* shell = CreateShellWithSplashScreen();

  CallLoadSplashScreenWebContents(shell);
  task_environment()->RunUntilIdle();

  histogram_tester.ExpectUniqueSample(
      "Cobalt.SplashScreen.FetchedFromCache",
      SplashScreenFetchedState::kSkippedCachedAssets, 1);
  // NativeSplashVideoOutcome::kStarted: the built-in video plays natively.
  histogram_tester.ExpectBucketCount("Cobalt.SplashScreen.NativeVideo.Outcome",
                                     0, 1);
  EXPECT_FALSE(HasSwitchedToMainFrame(shell));

  EXPECT_CALL(*platform_, DestroyShell(shell));
  EXPECT_CALL(*platform_, CleanUp(shell));
  shell->Close();
  // The SbPlayer is destroyed on the player's thread, before the mocks.
  task_environment()->RunUntilIdle();
}
#endif  // BUILDFLAG(USE_STARBOARD_MEDIA)

TEST_F(SplashScreenTest, ConcealSwitchesFromTheNativeVideoToTheMainFrame) {
  Shell* shell = CreateShellWithSplashScreen();

  CallLoadSplashScreenWebContents(shell);
  ShowNativeSplashVideoHole(shell);

  // The video hole would show the cleared video surface once revealed, so the
  // main frame shows instead, even if it hasn't loaded yet.
  EXPECT_CALL(*platform_, UpdateContents(shell)).Times(1);
  CallStopNativeSplashVideo(shell);
  EXPECT_FALSE(IsMainFrameLoaded(shell));
  EXPECT_TRUE(HasSwitchedToMainFrame(shell));
  EXPECT_EQ(GetSplashScreenWebContents(shell), nullptr);

  EXPECT_CALL(*platform_, DestroyShell(shell));
  EXPECT_CALL(*platform_, CleanUp(shell));
  shell->Close();
}

TEST_F(SplashScreenTest, MainFrameLoadAfterTheConcealSwitchKeepsItShown) {
  // The video splash screen hides the main frame until the switch.
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndEnableFeature(
      cobalt::features::kForceVideoSplashScreen);
  Shell* shell = CreateShellWithSplashScreen();

  CallLoadSplashScreenWebContents(shell);
  ShowNativeSplashVideoHole(shell);
  CallOnNativeSplashVideoFirstFrame(shell);
  EXPECT_CALL(*platform_, UpdateContents(shell)).Times(1);
  CallStopNativeSplashVideo(shell);
  EXPECT_EQ(shell->web_contents()->GetVisibility(), Visibility::VISIBLE);

  // The main frame loads after the switch, e.g., once the app is revealed: it
  // stays shown.
  CallLoadProgressChanged(shell, 1.0);
  task_environment()->FastForwardBy(base::Seconds(3));
  EXPECT_EQ(shell->web_contents()->GetVisibility(), Visibility::VISIBLE);

  EXPECT_CALL(*platform_, DestroyShell(shell));
  EXPECT_CALL(*platform_, CleanUp(shell));
  shell->Close();
}

TEST_F(SplashScreenTest,
       SplashTimerAfterTheConcealSwitchKeepsTheMainFrameShown) {
  // The video splash screen hides the main frame until the switch.
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndEnableFeature(
      cobalt::features::kForceVideoSplashScreen);
  Shell* shell = CreateShellWithSplashScreen();

  // The page loads, and waits for the video's first frame within a limit.
  CallLoadSplashScreenWebContents(shell);
  ShowNativeSplashVideoHole(shell);
  CallOnSplashScreenLoadComplete(shell);
  CallLoadProgressChanged(shell, 1.0);
  EXPECT_CALL(*platform_, UpdateContents(shell)).Times(1);
  CallStopNativeSplashVideo(shell);

  // The limit passes after the switch: the main frame stays shown.
  task_environment()->FastForwardBy(base::Seconds(3));
  EXPECT_EQ(shell->web_contents()->GetVisibility(), Visibility::VISIBLE);

  EXPECT_CALL(*platform_, DestroyShell(shell));
  EXPECT_CALL(*platform_, CleanUp(shell));
  shell->Close();
}

TEST_F(SplashScreenTest, ConcealKeepsTheHtmlVideoWaitingForItsFirstFrame) {
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndEnableFeature(
      cobalt::features::kForceVideoSplashScreen);
  Shell* shell = CreateShellWithSplashScreen();

  CallLoadSplashScreenWebContents(shell);
  CallOnSplashScreenLoadComplete(shell);
  CallLoadProgressChanged(shell, 1.0);
  CallStopNativeSplashVideo(shell);
  task_environment()->FastForwardBy(base::Milliseconds(500));
  CallOnSplashScreenVideoStarted(shell);

  // The splash screen still starts with the HTML video's first frame.
  EXPECT_CALL(*platform_, UpdateContents(shell)).Times(0);
  task_environment()->FastForwardBy(base::Milliseconds(1400));
  EXPECT_FALSE(HasSwitchedToMainFrame(shell));

  EXPECT_CALL(*platform_, UpdateContents(shell)).Times(1);
  task_environment()->FastForwardBy(base::Milliseconds(200));
  EXPECT_TRUE(HasSwitchedToMainFrame(shell));

  EXPECT_CALL(*platform_, DestroyShell(shell));
  EXPECT_CALL(*platform_, CleanUp(shell));
  shell->Close();
}

TEST_F(SplashScreenTest, VideoPageLoadWaitsForFirstFrame) {
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitWithFeaturesAndParameters(
      {{cobalt::features::kForceVideoSplashScreen, {}},
       {cobalt::features::kSplashScreenConfig,
        {{cobalt::features::kSplashScreenTimeoutParam.name, "3s"}}}},
      {});
  Shell* shell = CreateShellWithSplashScreen();

  CallLoadSplashScreenWebContents(shell);
  // The page loads before its video shows anything.
  CallOnSplashScreenLoadComplete(shell);
  CallLoadProgressChanged(shell, 1.0);
  task_environment()->FastForwardBy(base::Milliseconds(1000));
  CallOnSplashScreenVideoStarted(shell);

  // The timeout counts from the first frame.
  EXPECT_CALL(*platform_, UpdateContents(shell)).Times(0);
  task_environment()->FastForwardBy(base::Milliseconds(2900));
  EXPECT_FALSE(HasSwitchedToMainFrame(shell));

  EXPECT_CALL(*platform_, UpdateContents(shell)).Times(1);
  task_environment()->FastForwardBy(base::Milliseconds(200));
  EXPECT_TRUE(HasSwitchedToMainFrame(shell));

  EXPECT_CALL(*platform_, DestroyShell(shell));
  EXPECT_CALL(*platform_, CleanUp(shell));
  shell->Close();
}

TEST_F(SplashScreenTest, VideoFirstFrameWaitIsBounded) {
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitWithFeaturesAndParameters(
      {{cobalt::features::kForceVideoSplashScreen, {}},
       {cobalt::features::kSplashScreenConfig,
        {{cobalt::features::kSplashScreenTimeoutParam.name, "3s"}}}},
      {});
  Shell* shell = CreateShellWithSplashScreen();

  CallLoadSplashScreenWebContents(shell);
  CallOnSplashScreenLoadComplete(shell);
  CallLoadProgressChanged(shell, 1.0);

  // Without a first frame, the timeout starts 2 s after the page loaded.
  EXPECT_CALL(*platform_, UpdateContents(shell)).Times(0);
  task_environment()->FastForwardBy(base::Milliseconds(4900));
  EXPECT_FALSE(HasSwitchedToMainFrame(shell));

  EXPECT_CALL(*platform_, UpdateContents(shell)).Times(1);
  task_environment()->FastForwardBy(base::Milliseconds(200));
  EXPECT_TRUE(HasSwitchedToMainFrame(shell));

  EXPECT_CALL(*platform_, DestroyShell(shell));
  EXPECT_CALL(*platform_, CleanUp(shell));
  shell->Close();
}

TEST_F(SplashScreenTest, VideoSplashScreenWithoutVideoStartsWithPageLoad) {
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitWithFeaturesAndParameters(
      {{cobalt::features::kForceVideoSplashScreen, {}},
       {cobalt::features::kSplashScreenConfig,
        {{cobalt::features::kSplashScreenTimeoutParam.name, "3s"}}}},
      {});
  // E.g., without VP9, splash.html shows its image instead.
  Shell::SetCanSplashScreenPlayVideoForTesting(false);
  Shell* shell = CreateShellWithSplashScreen();

  CallLoadSplashScreenWebContents(shell);
  task_environment()->RunUntilIdle();
  CallOnSplashScreenLoadComplete(shell);
  CallLoadProgressChanged(shell, 1.0);

  // As for the image, the timeout counts from the page's load.
  EXPECT_CALL(*platform_, UpdateContents(shell)).Times(0);
  task_environment()->FastForwardBy(base::Milliseconds(2900));
  EXPECT_FALSE(HasSwitchedToMainFrame(shell));

  EXPECT_CALL(*platform_, UpdateContents(shell)).Times(1);
  task_environment()->FastForwardBy(base::Milliseconds(200));
  EXPECT_TRUE(HasSwitchedToMainFrame(shell));

  EXPECT_CALL(*platform_, DestroyShell(shell));
  EXPECT_CALL(*platform_, CleanUp(shell));
  shell->Close();
}

TEST_F(SplashScreenTest, VideoSupportCheckedAfterPageLoad) {
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitWithFeaturesAndParameters(
      {{cobalt::features::kForceVideoSplashScreen, {}},
       {cobalt::features::kSplashScreenConfig,
        {{cobalt::features::kSplashScreenTimeoutParam.name, "3s"}}}},
      {});
  Shell* shell = CreateShellWithSplashScreen();

  CallLoadSplashScreenWebContents(shell);
  CallOnSplashScreenLoadComplete(shell);
  CallLoadProgressChanged(shell, 1.0);
  // Shell only learns that the page shows its image after the page loaded.
  task_environment()->FastForwardBy(base::Milliseconds(1000));
  CallOnSplashScreenVideoSupportChecked(shell, false);

  // The timeout counts from then, rather than 2 s after the page loaded.
  EXPECT_CALL(*platform_, UpdateContents(shell)).Times(0);
  task_environment()->FastForwardBy(base::Milliseconds(2900));
  EXPECT_FALSE(HasSwitchedToMainFrame(shell));

  EXPECT_CALL(*platform_, UpdateContents(shell)).Times(1);
  task_environment()->FastForwardBy(base::Milliseconds(200));
  EXPECT_TRUE(HasSwitchedToMainFrame(shell));

  EXPECT_CALL(*platform_, DestroyShell(shell));
  EXPECT_CALL(*platform_, CleanUp(shell));
  shell->Close();
}

TEST_F(SplashScreenTest, VideoSplashScreenHidesMainPageUntilSwitch) {
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndEnableFeature(
      cobalt::features::kForceVideoSplashScreen);
  Shell* shell = CreateShellWithSplashScreen();

  CallLoadSplashScreenWebContents(shell);
  CallOnSplashScreenLoadComplete(shell);
  CallOnSplashScreenVideoStarted(shell);
  CallLoadProgressChanged(shell, 1.0);
  EXPECT_EQ(shell->web_contents()->GetVisibility(), Visibility::HIDDEN);

  EXPECT_CALL(*platform_, UpdateContents(shell)).Times(1);
  task_environment()->FastForwardBy(base::Milliseconds(1600));
  EXPECT_TRUE(HasSwitchedToMainFrame(shell));
  EXPECT_EQ(shell->web_contents()->GetVisibility(), Visibility::VISIBLE);

  EXPECT_CALL(*platform_, DestroyShell(shell));
  EXPECT_CALL(*platform_, CleanUp(shell));
  shell->Close();
}

TEST_F(SplashScreenTest,
       VideoSplashScreenKeepsMainPageVisibleIfHidingDisabled) {
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitWithFeatures(
      {cobalt::features::kForceVideoSplashScreen},
      {cobalt::features::kHideMainPageDuringVideoSplashScreen});
  Shell* shell = CreateShellWithSplashScreen();

  CallLoadSplashScreenWebContents(shell);
  CallOnSplashScreenLoadComplete(shell);
  CallOnSplashScreenVideoStarted(shell);
  CallLoadProgressChanged(shell, 1.0);
  EXPECT_EQ(shell->web_contents()->GetVisibility(), Visibility::VISIBLE);

  EXPECT_CALL(*platform_, UpdateContents(shell)).Times(1);
  task_environment()->FastForwardBy(base::Milliseconds(1600));
  EXPECT_TRUE(HasSwitchedToMainFrame(shell));
  EXPECT_EQ(shell->web_contents()->GetVisibility(), Visibility::VISIBLE);

  EXPECT_CALL(*platform_, DestroyShell(shell));
  EXPECT_CALL(*platform_, CleanUp(shell));
  shell->Close();
}

TEST_F(SplashScreenTest, ImageSplashScreenStartsWithPageLoad) {
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitWithFeaturesAndParameters(
      {{cobalt::features::kSplashScreenConfig,
        {{cobalt::features::kSplashScreenTimeoutParam.name, "3s"}}}},
      {cobalt::features::kForceVideoSplashScreen});
  Shell* shell = CreateShellWithSplashScreen();

  CallLoadSplashScreenWebContents(shell);
  CallOnSplashScreenLoadComplete(shell);
  CallLoadProgressChanged(shell, 1.0);
  // A video starting in the page of the image doesn't restart the timeout.
  task_environment()->FastForwardBy(base::Milliseconds(1000));
  CallOnSplashScreenVideoStarted(shell);

  EXPECT_CALL(*platform_, UpdateContents(shell)).Times(0);
  task_environment()->FastForwardBy(base::Milliseconds(1900));
  EXPECT_FALSE(HasSwitchedToMainFrame(shell));

  EXPECT_CALL(*platform_, UpdateContents(shell)).Times(1);
  task_environment()->FastForwardBy(base::Milliseconds(200));
  EXPECT_TRUE(HasSwitchedToMainFrame(shell));

  EXPECT_CALL(*platform_, DestroyShell(shell));
  EXPECT_CALL(*platform_, CleanUp(shell));
  shell->Close();
}

TEST_F(SplashScreenTest, SplashUrlDefaultsToBuiltInSplashScreen) {
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndDisableFeature(
      cobalt::features::kForceVideoSplashScreen);
  Shell* shell = CreateShellWithSplashScreen();

  CallLoadSplashScreenWebContents(shell);
  // No "timeout" query param, as SplashScreenConfig is disabled.
  EXPECT_EQ(
      GetPendingSplashScreenURL(shell),
      GURL(std::string(switches::kSplashScreenURL) + "?force_image=true"));

  EXPECT_CALL(*platform_, DestroyShell(shell));
  EXPECT_CALL(*platform_, CleanUp(shell));
  shell->Close();
}

#if !BUILDFLAG(COBALT_IS_RELEASE_BUILD)
TEST_F(SplashScreenTest, SplashUrlFromFeatureParam) {
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitWithFeaturesAndParameters(
      {{cobalt::features::kSplashScreenConfig,
        {{cobalt::features::kSplashScreenUrlParam.name,
          "https://www.example.com/splash.html"}}}},
      {cobalt::features::kForceVideoSplashScreen});
  Shell* shell = CreateShellWithSplashScreen(/*topic=*/"music");

  CallLoadSplashScreenWebContents(shell);
  // The "force_image", "cache" and "timeout" query params are still appended.
  EXPECT_EQ(GetPendingSplashScreenURL(shell),
            GURL("https://www.example.com/splash.html"
                 "?force_image=true&cache=music&timeout=1500"));

  EXPECT_CALL(*platform_, DestroyShell(shell));
  EXPECT_CALL(*platform_, CleanUp(shell));
  shell->Close();
}

TEST_F(SplashScreenTest, InvalidSplashUrlFallsBackToBuiltInSplashScreen) {
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitWithFeaturesAndParameters(
      {{cobalt::features::kSplashScreenConfig,
        {{cobalt::features::kSplashScreenUrlParam.name, "not a url"}}}},
      {cobalt::features::kForceVideoSplashScreen});
  Shell* shell = CreateShellWithSplashScreen();

  CallLoadSplashScreenWebContents(shell);
  EXPECT_EQ(GetPendingSplashScreenURL(shell),
            GURL(std::string(switches::kSplashScreenURL) +
                 "?force_image=true&timeout=1500"));

  EXPECT_CALL(*platform_, DestroyShell(shell));
  EXPECT_CALL(*platform_, CleanUp(shell));
  shell->Close();
}
#else   // !BUILDFLAG(COBALT_IS_RELEASE_BUILD)
TEST_F(SplashScreenTest, SplashUrlIgnoredInGoldBuilds) {
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitWithFeaturesAndParameters(
      {{cobalt::features::kSplashScreenConfig,
        {{"SplashScreenConfig_url", "https://www.example.com/splash.html"}}}},
      {cobalt::features::kForceVideoSplashScreen});
  Shell* shell = CreateShellWithSplashScreen();

  CallLoadSplashScreenWebContents(shell);
  // The "SplashScreenConfig_url" param doesn't exist in gold builds, so the
  // built-in splash screen is always used.
  EXPECT_EQ(GetPendingSplashScreenURL(shell),
            GURL(std::string(switches::kSplashScreenURL) +
                 "?force_image=true&timeout=1500"));

  EXPECT_CALL(*platform_, DestroyShell(shell));
  EXPECT_CALL(*platform_, CleanUp(shell));
  shell->Close();
}
#endif  // !BUILDFLAG(COBALT_IS_RELEASE_BUILD)

TEST_F(SplashScreenTest, SplashTimeoutPassedToSplashScreen) {
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitWithFeaturesAndParameters(
      {{cobalt::features::kSplashScreenConfig,
        {{cobalt::features::kSplashScreenTimeoutParam.name, "3s"}}}},
      {cobalt::features::kForceVideoSplashScreen});
  Shell* shell = CreateShellWithSplashScreen();

  CallLoadSplashScreenWebContents(shell);
  // The splash screen gets the timeout in ms, so it stays up until then.
  EXPECT_EQ(GetPendingSplashScreenURL(shell),
            GURL(std::string(switches::kSplashScreenURL) +
                 "?force_image=true&timeout=3000"));

  EXPECT_CALL(*platform_, DestroyShell(shell));
  EXPECT_CALL(*platform_, CleanUp(shell));
  shell->Close();
}

TEST_F(SplashScreenTest, StartupMetricsForImageSplashScreen) {
  base::HistogramTester histogram_tester;
  Shell* shell = CreateShellWithSplashScreen();

  CallLoadSplashScreenWebContents(shell);  // t=0
  task_environment()->FastForwardBy(base::Milliseconds(100));
  CallOnSplashScreenLoadComplete(shell);  // t=100
  task_environment()->FastForwardBy(base::Milliseconds(50));
  GetSplashScreenWebContentsObserver(shell)
      ->DidFirstVisuallyNonEmptyPaint();  // t=150
  task_environment()->FastForwardBy(base::Milliseconds(250));
  // The main WebContents loads at t=400, so the switch happens when the 1500ms
  // minimum duration elapses at t=1600.
  CallLoadProgressChanged(shell, 1.0);

  EXPECT_CALL(*platform_, UpdateContents(shell)).Times(1);
  task_environment()->FastForwardBy(base::Milliseconds(1300));
  EXPECT_TRUE(HasSwitchedToMainFrame(shell));

  histogram_tester.ExpectUniqueTimeSample(
      "Cobalt.SplashScreen.Time.PageLoad.Image", base::Milliseconds(100), 1);
  histogram_tester.ExpectUniqueTimeSample(
      "Cobalt.SplashScreen.Time.LoadedToContentShown.Image",
      base::Milliseconds(50), 1);
  histogram_tester.ExpectUniqueTimeSample(
      "Cobalt.SplashScreen.Time.ContentShownToSwitch.Image",
      base::Milliseconds(1450), 1);
  histogram_tester.ExpectUniqueTimeSample(
      "Cobalt.SplashScreen.Time.MainLoadedToSwitch.Image",
      base::Milliseconds(1200), 1);
  histogram_tester.ExpectUniqueTimeSample(
      "Cobalt.Startup.Timeline.MainVisible.Image", base::Milliseconds(1600), 1);
  histogram_tester.ExpectUniqueSample(
      "Cobalt.SplashScreen.ContentEndedBeforeSwitch.Image", false, 1);
  histogram_tester.ExpectUniqueSample(
      "Cobalt.SplashScreen.SwitchTrigger.Image",
      SplashScreenMetrics::SwitchTrigger::kTimer, 1);
  histogram_tester.ExpectTotalCount("Cobalt.Startup.Timeline.MainReady.Image",
                                    0);

  task_environment()->FastForwardBy(base::Milliseconds(500));
  shell->OnMainReady();  // t=2200
  histogram_tester.ExpectUniqueTimeSample(
      "Cobalt.Startup.Timeline.MainReady.Image", base::Milliseconds(2200), 1);

  EXPECT_CALL(*platform_, DestroyShell(shell));
  EXPECT_CALL(*platform_, CleanUp(shell));
  shell->Close();
}

TEST_F(SplashScreenTest, StartupMetricsForVideoSplashScreen) {
  base::HistogramTester histogram_tester;
  Shell* shell = CreateShellWithSplashScreen();
  const WebContentsObserver::MediaPlayerInfo video(/*has_video=*/true,
                                                   /*has_audio=*/false);
  const MediaPlayerId player_id = MediaPlayerId::CreateMediaPlayerIdForTests();

  CallLoadSplashScreenWebContents(shell);
  CallOnSplashScreenLoadComplete(shell);  // t=0
  task_environment()->FastForwardBy(base::Milliseconds(200));
  GetSplashScreenWebContentsObserver(shell)->MediaStartedPlaying(
      video, player_id);  // t=200
  task_environment()->FastForwardBy(base::Milliseconds(500));
  // Only reaching the end of the video counts as the content ending.
  GetSplashScreenWebContentsObserver(shell)->MediaStoppedPlaying(
      video, player_id,
      WebContentsObserver::MediaStoppedReason::kUnspecified);  // t=700
  task_environment()->FastForwardBy(base::Milliseconds(500));
  GetSplashScreenWebContentsObserver(shell)->MediaStoppedPlaying(
      video, player_id,
      WebContentsObserver::MediaStoppedReason::kReachedEndOfStream);  // t=1200
  // The main WebContents loads at t=1200, so the switch happens when the
  // 1500ms minimum duration elapses at t=1500.
  CallLoadProgressChanged(shell, 1.0);

  EXPECT_CALL(*platform_, UpdateContents(shell)).Times(1);
  task_environment()->FastForwardBy(base::Milliseconds(400));
  EXPECT_TRUE(HasSwitchedToMainFrame(shell));

  histogram_tester.ExpectUniqueTimeSample(
      "Cobalt.SplashScreen.Time.LoadedToContentShown.Video",
      base::Milliseconds(200), 1);
  histogram_tester.ExpectUniqueTimeSample(
      "Cobalt.SplashScreen.Time.ContentShownToSwitch.Video",
      base::Milliseconds(1300), 1);
  histogram_tester.ExpectUniqueTimeSample(
      "Cobalt.SplashScreen.Time.MainLoadedToSwitch.Video",
      base::Milliseconds(300), 1);
  histogram_tester.ExpectUniqueTimeSample(
      "Cobalt.Startup.Timeline.SplashContentEnded.Video",
      base::Milliseconds(1200), 1);
  histogram_tester.ExpectUniqueSample(
      "Cobalt.SplashScreen.ContentEndedBeforeSwitch.Video", true, 1);
  histogram_tester.ExpectUniqueSample(
      "Cobalt.SplashScreen.SwitchTrigger.Video",
      SplashScreenMetrics::SwitchTrigger::kTimer, 1);
  histogram_tester.ExpectTotalCount("Cobalt.SplashScreen.SwitchTrigger.Image",
                                    0);

  EXPECT_CALL(*platform_, DestroyShell(shell));
  EXPECT_CALL(*platform_, CleanUp(shell));
  shell->Close();
}

TEST_F(SplashScreenTest, StartupMetricsForNativeVideoSplashScreen) {
  base::HistogramTester histogram_tester;
  Shell* shell = CreateShellWithSplashScreen();

  CallLoadSplashScreenWebContents(shell);
  ShowNativeSplashVideoHole(shell);
  CallOnSplashScreenLoadComplete(shell);  // t=0
  task_environment()->FastForwardBy(base::Milliseconds(200));
  // The page's video hole doesn't play: the video played natively reports its
  // own first frame and end.
  CallOnNativeSplashVideoFirstFrame(shell);  // t=200
  task_environment()->FastForwardBy(base::Milliseconds(500));
  CallLoadProgressChanged(shell, 1.0);  // t=700
  task_environment()->FastForwardBy(base::Milliseconds(500));
  // The splash screen closes when the video ends, before the 1500ms minimum
  // duration elapses.
  EXPECT_CALL(*platform_, UpdateContents(shell)).Times(1);
  CallOnNativeSplashVideoEnded(shell);  // t=1200
  EXPECT_TRUE(HasSwitchedToMainFrame(shell));

  histogram_tester.ExpectUniqueTimeSample(
      "Cobalt.SplashScreen.Time.LoadedToContentShown.Video",
      base::Milliseconds(200), 1);
  histogram_tester.ExpectUniqueTimeSample(
      "Cobalt.SplashScreen.Time.ContentShownToSwitch.Video",
      base::Milliseconds(1000), 1);
  histogram_tester.ExpectUniqueTimeSample(
      "Cobalt.Startup.Timeline.SplashContentEnded.Video",
      base::Milliseconds(1200), 1);
  histogram_tester.ExpectUniqueSample(
      "Cobalt.SplashScreen.ContentEndedBeforeSwitch.Video", true, 1);
  histogram_tester.ExpectUniqueSample(
      "Cobalt.SplashScreen.SwitchTrigger.Video",
      SplashScreenMetrics::SwitchTrigger::kSplashClosed, 1);
  histogram_tester.ExpectTotalCount("Cobalt.SplashScreen.SwitchTrigger.Image",
                                    0);

  EXPECT_CALL(*platform_, DestroyShell(shell));
  EXPECT_CALL(*platform_, CleanUp(shell));
  shell->Close();
}

TEST_F(SplashScreenTest, StartupMetricsWithoutSplashScreen) {
  base::HistogramTester histogram_tester;
  WebContents::CreateParams create_params(browser_context());
  create_params.desired_renderer_state =
      WebContents::CreateParams::kNoRendererProcess;
  Shell* shell = CreateShell(
      std::unique_ptr<WebContents>(TestWebContents::Create(create_params)),
      /*splash_contents=*/nullptr);

  task_environment()->FastForwardBy(base::Milliseconds(300));
  CallDidFirstVisuallyNonEmptyPaint(shell);  // t=300
  task_environment()->FastForwardBy(base::Milliseconds(200));
  CallLoadProgressChanged(shell, 1.0);  // t=500

  // Without a splash screen, the main WebContents is visible from its first
  // paint.
  histogram_tester.ExpectUniqueTimeSample(
      "Cobalt.Startup.Timeline.MainVisible.NoSplash", base::Milliseconds(300),
      1);
  histogram_tester.ExpectUniqueTimeSample(
      "Cobalt.Startup.Timeline.MainLoaded.NoSplash", base::Milliseconds(500),
      1);
  EXPECT_TRUE(
      histogram_tester.GetTotalCountsForPrefix("Cobalt.SplashScreen.").empty());

  EXPECT_CALL(*platform_, DestroyShell(shell));
  EXPECT_CALL(*platform_, CleanUp(shell));
  shell->Close();
}

TEST_F(SplashScreenTest, StartupMetricsNotRecordedAfterConceal) {
  base::HistogramTester histogram_tester;
  Shell* shell = CreateShellWithSplashScreen();

  CallLoadSplashScreenWebContents(shell);
  CallOnSplashScreenLoadComplete(shell);
  // Timings that include time in the background aren't recorded. The platform
  // side of concealing isn't needed for this test.
  EXPECT_CALL(*platform_, OnConceal()).WillOnce(testing::Return());
  Shell::OnConceal();
  CallClosingSplashScreenWebContents(shell);
  EXPECT_CALL(*platform_, UpdateContents(shell)).Times(1);
  CallLoadProgressChanged(shell, 1.0);
  EXPECT_TRUE(HasSwitchedToMainFrame(shell));

  EXPECT_TRUE(
      histogram_tester.GetTotalCountsForPrefix("Cobalt.SplashScreen.").empty());
  EXPECT_TRUE(
      histogram_tester.GetTotalCountsForPrefix("Cobalt.Startup.Timeline.")
          .empty());

  EXPECT_CALL(*platform_, DestroyShell(shell));
  EXPECT_CALL(*platform_, CleanUp(shell));
  shell->Close();
}

TEST_F(SplashScreenTest, StartupMetricsNotRecordedAfterNativeVideoError) {
  base::HistogramTester histogram_tester;
  Shell* shell = CreateShellWithSplashScreen();

  CallLoadSplashScreenWebContents(shell);
  ShowNativeSplashVideoHole(shell);
  CallOnSplashScreenLoadComplete(shell);
  // The launch loses its splash screen early, so its timings aren't comparable
  // to the others'.
  EXPECT_CALL(*platform_, UpdateContents(shell)).Times(1);
  CallOnNativeSplashVideoError(shell,
                               NativeSplashVideoPlayer::Error::kPlaybackError);
  CallLoadProgressChanged(shell, 1.0);
  shell->OnMainReady();
  EXPECT_TRUE(HasSwitchedToMainFrame(shell));

  // Only the outcome of the video is recorded.
  EXPECT_THAT(histogram_tester.GetTotalCountsForPrefix("Cobalt.SplashScreen."),
              testing::ElementsAre(
                  testing::Pair("Cobalt.SplashScreen.NativeVideo.Outcome", 1)));
  EXPECT_TRUE(
      histogram_tester.GetTotalCountsForPrefix("Cobalt.Startup.Timeline.")
          .empty());

  EXPECT_CALL(*platform_, DestroyShell(shell));
  EXPECT_CALL(*platform_, CleanUp(shell));
  shell->Close();
}

// When the platform doesn't play the video natively, the image shows instead,
// and the launch is recorded as an image launch, as with splash.html without
// VP9.
TEST_F(SplashScreenTest, StartupMetricsForUnsupportedNativeVideo) {
  base::HistogramTester histogram_tester;
  Shell* shell = CreateShellWithSplashScreen();

  CallLoadSplashScreenWebContents(shell);
  ShowNativeSplashVideoHole(shell);
  CallOnNativeSplashVideoError(shell,
                               NativeSplashVideoPlayer::Error::kUnsupported);
  CallSplashScreenLoadProgressChanged(shell, 1.0);
  CallLoadProgressChanged(shell, 1.0);
  EXPECT_CALL(*platform_, UpdateContents(shell)).Times(1);
  task_environment()->FastForwardBy(base::Milliseconds(1600));
  EXPECT_TRUE(HasSwitchedToMainFrame(shell));

  histogram_tester.ExpectUniqueSample(
      "Cobalt.SplashScreen.SwitchTrigger.Image",
      SplashScreenMetrics::SwitchTrigger::kTimer, 1);
  histogram_tester.ExpectTotalCount("Cobalt.SplashScreen.SwitchTrigger.Video",
                                    0);
  histogram_tester.ExpectTotalCount("Cobalt.Startup.Timeline.MainVisible.Image",
                                    1);

  EXPECT_CALL(*platform_, DestroyShell(shell));
  EXPECT_CALL(*platform_, CleanUp(shell));
  shell->Close();
}

namespace {

// Records WebContents visibility changes on the UI thread for the observed
// WebContents lifetime.
class VisibilityChangeRecorder : public WebContentsObserver {
 public:
  explicit VisibilityChangeRecorder(WebContents* web_contents)
      : WebContentsObserver(web_contents) {}

  void OnVisibilityChanged(Visibility visibility) override {
    visibilities_.push_back(visibility);
  }

  const std::vector<Visibility>& visibilities() const { return visibilities_; }

 private:
  std::vector<Visibility> visibilities_;
};

}  // namespace

// User journey: A user launches Cobalt in the foreground with video splash
// enabled, kHideMainPageDuringVideoSplashScreen disabled, and the main page
// finishes loading before the 1500ms minimum splash duration elapses. While
// waiting for the timer to dismiss the splash screen, the main WebContents must
// remain visible with no HIDDEN or OCCLUDED transitions.
TEST_F(SplashScreenTest, VideoSplashKeepsMainVisibleWhileWaitingForTimer) {
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitWithFeatures(
      {cobalt::features::kForceVideoSplashScreen},
      {cobalt::features::kHideMainPageDuringVideoSplashScreen});

  Shell* shell = CreateShellWithSplashScreen();
  VisibilityChangeRecorder recorder(shell->web_contents());

  CallLoadSplashScreenWebContents(shell);
  CallOnSplashScreenLoadComplete(shell);
  CallOnSplashScreenVideoStarted(shell);
  task_environment()->FastForwardBy(base::Milliseconds(500));
  CallLoadProgressChanged(shell, 1.0);

  EXPECT_EQ(shell->web_contents()->GetVisibility(), Visibility::VISIBLE);
  EXPECT_FALSE(HasSwitchedToMainFrame(shell));

  EXPECT_CALL(*platform_, UpdateContents(shell)).Times(1);
  task_environment()->FastForwardBy(base::Milliseconds(1100));
  EXPECT_TRUE(HasSwitchedToMainFrame(shell));
  EXPECT_EQ(shell->web_contents()->GetVisibility(), Visibility::VISIBLE);
  EXPECT_THAT(recorder.visibilities(), testing::Each(Visibility::VISIBLE));

  EXPECT_CALL(*platform_, DestroyShell(shell));
  EXPECT_CALL(*platform_, CleanUp(shell));
  shell->Close();
}

// User journey: A user launches Cobalt in the foreground with video splash and
// kHideMainPageDuringVideoSplashScreen enabled, and the main page finishes
// loading after the 1500ms minimum splash duration has already elapsed
// (remaining_delay == 0). Scheduling and executing the immediate switch must
// not trigger a 0ms hidden/shown cycle on the main WebContents.
TEST_F(SplashScreenTest, VideoSplashKeepsMainVisibleWhenMinDurationElapsed) {
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitWithFeatures(
      {cobalt::features::kForceVideoSplashScreen,
       cobalt::features::kHideMainPageDuringVideoSplashScreen},
      {});

  Shell* shell = CreateShellWithSplashScreen();
  VisibilityChangeRecorder recorder(shell->web_contents());

  CallLoadSplashScreenWebContents(shell);
  CallOnSplashScreenLoadComplete(shell);
  CallOnSplashScreenVideoStarted(shell);
  task_environment()->FastForwardBy(base::Milliseconds(2000));

  EXPECT_CALL(*platform_, UpdateContents(shell)).Times(1);
  CallLoadProgressChanged(shell, 1.0);
  EXPECT_EQ(shell->web_contents()->GetVisibility(), Visibility::VISIBLE);

  task_environment()->RunUntilIdle();
  EXPECT_TRUE(HasSwitchedToMainFrame(shell));
  EXPECT_EQ(shell->web_contents()->GetVisibility(), Visibility::VISIBLE);
  EXPECT_THAT(recorder.visibilities(), testing::Each(Visibility::VISIBLE));

  EXPECT_CALL(*platform_, DestroyShell(shell));
  EXPECT_CALL(*platform_, CleanUp(shell));
  shell->Close();
}

// User journey: A user launches Cobalt with video splash and
// kHideMainPageDuringVideoSplashScreen enabled and the OS conceals the app
// before the splash screen finishes. Completing the switch to the main
// WebContents while concealed must not call WasShown() or transition the main
// WebContents back to VISIBLE.
TEST_F(SplashScreenTest, ConcealedDuringVideoSplashDoesNotShowMainOnSwitch) {
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitWithFeatures(
      {cobalt::features::kForceVideoSplashScreen,
       cobalt::features::kHideMainPageDuringVideoSplashScreen},
      {});

  Shell* shell = CreateShellWithSplashScreen();
  CallLoadSplashScreenWebContents(shell);
  CallOnSplashScreenLoadComplete(shell);
  CallOnSplashScreenVideoStarted(shell);

  // Simulate OS conceal while the video splash screen is still active.
  platform_->SetIsVisible(false);
  shell->web_contents()->WasHidden();
  ASSERT_EQ(shell->web_contents()->GetVisibility(), Visibility::HIDDEN);

  CallLoadProgressChanged(shell, 1.0);
  EXPECT_CALL(*platform_, UpdateContents(shell)).Times(1);
  task_environment()->FastForwardBy(base::Milliseconds(1600));
  EXPECT_TRUE(HasSwitchedToMainFrame(shell));
  EXPECT_EQ(shell->web_contents()->GetVisibility(), Visibility::HIDDEN);

  EXPECT_CALL(*platform_, DestroyShell(shell));
  EXPECT_CALL(*platform_, CleanUp(shell));
  shell->Close();
}

// User journey: A user launches Cobalt with video splash and
// kHideMainPageDuringVideoSplashScreen enabled, and the main page finishes
// loading before the 1500ms minimum splash duration elapses (remaining_delay >
// 0). The main WebContents must transition to HIDDEN while waiting for the
// timer (with is_hiding_main_page_for_splash() set) and return to VISIBLE when
// the splash screen dismisses.
TEST_F(SplashScreenTest, VideoSplashHidesMainWhileWaitingWhenFeatureEnabled) {
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitWithFeatures(
      {cobalt::features::kForceVideoSplashScreen,
       cobalt::features::kHideMainPageDuringVideoSplashScreen},
      {});

  Shell* shell = CreateShellWithSplashScreen();
  VisibilityChangeRecorder recorder(shell->web_contents());

  CallLoadSplashScreenWebContents(shell);
  CallOnSplashScreenLoadComplete(shell);
  CallOnSplashScreenVideoStarted(shell);
  task_environment()->FastForwardBy(base::Milliseconds(500));
  CallLoadProgressChanged(shell, 1.0);

  EXPECT_FALSE(HasSwitchedToMainFrame(shell));
  EXPECT_TRUE(shell->is_hiding_main_page_for_splash());
  EXPECT_EQ(shell->web_contents()->GetVisibility(), Visibility::HIDDEN);

  EXPECT_CALL(*platform_, UpdateContents(shell)).Times(1);
  task_environment()->FastForwardBy(base::Milliseconds(1100));
  EXPECT_TRUE(HasSwitchedToMainFrame(shell));
  EXPECT_FALSE(shell->is_hiding_main_page_for_splash());
  EXPECT_EQ(shell->web_contents()->GetVisibility(), Visibility::VISIBLE);
  EXPECT_THAT(recorder.visibilities(),
              testing::ElementsAre(Visibility::HIDDEN, Visibility::VISIBLE));

  EXPECT_CALL(*platform_, DestroyShell(shell));
  EXPECT_CALL(*platform_, CleanUp(shell));
  shell->Close();
}

// User journey: The OS starts concealing Cobalt while a splash screen is still
// active, leaving IsVisible() true until the renderer's conceal ACK arrives. If
// the splash timer expires during that pending-conceal window, switching to the
// main WebContents must not call WasShown() or mark the main page VISIBLE.
TEST_F(SplashScreenTest, SwitchDuringPendingConcealDoesNotShowMain) {
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitWithFeatures(
      {cobalt::features::kForceVideoSplashScreen,
       cobalt::features::kHideMainPageDuringVideoSplashScreen},
      {});

  Shell* shell = CreateShellWithSplashScreen();
  CallLoadSplashScreenWebContents(shell);
  CallOnSplashScreenLoadComplete(shell);
  CallOnSplashScreenVideoStarted(shell);

  // Simulate an in-flight conceal: IsVisible() is still true while waiting for
  // the renderer's conceal ACK, and WasHidden() has already been dispatched.
  platform_->SetIsVisible(true);
  platform_->SetWaitingForConcealAckForTesting(shell->web_contents(), true);
  shell->web_contents()->WasHidden();
  ASSERT_TRUE(platform_->IsWaitingForConcealAck());
  ASSERT_EQ(shell->web_contents()->GetVisibility(), Visibility::HIDDEN);

  CallLoadProgressChanged(shell, 1.0);
  EXPECT_CALL(*platform_, UpdateContents(shell)).Times(1);
  task_environment()->FastForwardBy(base::Milliseconds(1600));
  EXPECT_TRUE(HasSwitchedToMainFrame(shell));
  EXPECT_FALSE(shell->is_hiding_main_page_for_splash());
  EXPECT_EQ(shell->web_contents()->GetVisibility(), Visibility::HIDDEN);

  platform_->SetWaitingForConcealAckForTesting(shell->web_contents(), false);
  EXPECT_CALL(*platform_, DestroyShell(shell));
  EXPECT_CALL(*platform_, CleanUp(shell));
  shell->Close();
}

// User journey: An OS focus event arrives while the splash screen overlays the
// main page. Shell::Focus() must direct focus to the splash WebContents rather
// than falling through to web_contents_ (which would record pending_focus_ when
// web_contents_ is hidden), whereas after dismissal Shell::Focus() falls
// through normally to web_contents_.
TEST_F(SplashScreenTest, FocusRedirectsToSplashWithoutSettingPendingFocus) {
  Shell* shell = CreateShellWithSplashScreen();
  CallLoadSplashScreenWebContents(shell);
  CallOnSplashScreenLoadComplete(shell);

  // Hide web_contents_ so falling through to the main-page branch in
  // Shell::Focus() would observably set pending_focus_ to true.
  shell->web_contents()->WasHidden();
  ASSERT_EQ(shell->web_contents()->GetVisibility(), Visibility::HIDDEN);

  shell->Focus();
  EXPECT_FALSE(shell->pending_focus());

  // Dismiss the splash screen while concealed so web_contents_ stays hidden,
  // then confirm Shell::Focus() now takes the main-page path.
  platform_->SetIsVisible(false);
  CallLoadProgressChanged(shell, 1.0);
  EXPECT_CALL(*platform_, UpdateContents(shell)).Times(1);
  task_environment()->FastForwardBy(base::Milliseconds(1600));
  ASSERT_TRUE(HasSwitchedToMainFrame(shell));
  ASSERT_EQ(shell->splash_screen_web_contents(), nullptr);
  ASSERT_EQ(shell->web_contents()->GetVisibility(), Visibility::HIDDEN);

  shell->Focus();
  EXPECT_TRUE(shell->pending_focus());

  EXPECT_CALL(*platform_, DestroyShell(shell));
  EXPECT_CALL(*platform_, CleanUp(shell));
  shell->Close();
}

}  // namespace content
