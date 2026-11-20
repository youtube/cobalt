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
#include <vector>

#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/run_loop.h"
#include "base/test/scoped_feature_list.h"
#include "base/test/test_simple_task_runner.h"
#include "base/threading/hang_watcher.h"
#include "base/threading/threading_features.h"
#include "base/time/time.h"
#include "base/unguessable_token.h"
#include "cobalt/browser/lifecycle/cobalt_lifecycle_manager.h"
#include "cobalt/shell/browser/shell.h"
#include "cobalt/shell/browser/shell_test_support.h"
#include "content/browser/media/media_web_contents_observer.h"
#include "content/test/test_web_contents.h"
#include "media/base/media_util.h"
#include "media/base/mock_filters.h"
#include "media/base/test_helpers.h"
#include "media/mojo/mojom/media_player.mojom.h"
#include "media/starboard/starboard_renderer.h"
#include "mojo/public/cpp/bindings/associated_receiver.h"
#include "mojo/public/cpp/bindings/associated_remote.h"
#include "testing/gmock/include/gmock/gmock.h"
#include "testing/gtest/include/gtest/gtest.h"

using testing::_;

namespace content {

namespace {

// Scoped test helper that registers a real media::StarboardRenderer on a
// manual base::TestSimpleTaskRunner so unit tests can deterministically step
// the media conceal barrier and verify conceal/reveal state without test hooks
// in StarboardRenderer.
class FakeStarboardRendererBarrier {
 public:
  FakeStarboardRendererBarrier() : renderer_(CreateRenderer()) {}

  ~FakeStarboardRendererBarrier() {
    renderer_.reset();
    media_task_runner_->ClearPendingTasks();
    media::StarboardRenderer::ResumeActiveRenderers();
  }

  bool HasPendingMediaTask() const {
    return media_task_runner_->HasPendingTask();
  }

  bool suspend_called() const { return HasPendingMediaTask(); }

  bool IsConcealed() const {
    std::unique_ptr<media::StarboardRenderer> probe = CreateRenderer();
    bool window_requested = false;
    probe->SetStarboardRendererCallbacks(
        /*paint_video_hole_frame_cb=*/base::DoNothing(),
        /*update_starboard_rendering_mode_cb=*/base::DoNothing(),
        /*get_sb_window_handle_cb=*/
        base::BindRepeating([](bool* requested) { *requested = true; },
                            &window_requested)
#if BUILDFLAG(IS_ANDROID)
            ,
        /*request_overlay_info_cb=*/base::DoNothing()
#endif  // BUILDFLAG(IS_ANDROID)
    );
    auto audio_stream = media::CreateMockDemuxerStream(
        media::DemuxerStream::AUDIO, /*encrypted=*/false);
    std::vector<media::DemuxerStream*> streams = {audio_stream.get()};
    testing::NiceMock<media::MockMediaResource> media_resource;
    ON_CALL(media_resource, GetAllStreams())
        .WillByDefault(testing::Return(streams));
    testing::NiceMock<media::MockRendererClient> renderer_client;
    probe->Initialize(&media_resource, &renderer_client, base::DoNothing());
    return !window_requested;
  }

  void CompleteSuspend() { media_task_runner_->RunPendingTasks(); }

  base::OnceClosure TakePendingCallback() {
    auto tasks = media_task_runner_->TakePendingTasks();
    if (tasks.empty()) {
      return {};
    }
    return std::move(tasks.back().task);
  }

 private:
  std::unique_ptr<media::StarboardRenderer> CreateRenderer() const {
    return std::make_unique<media::StarboardRenderer>(
        media_task_runner_, std::make_unique<media::NullMediaLog>(),
        /*overlay_plane_id=*/base::UnguessableToken::Create(),
        /*audio_write_duration_local=*/base::Seconds(1),
        /*audio_write_duration_remote=*/base::Seconds(1),
        /*max_video_capabilities=*/"",
        /*max_video_resolution=*/"",
        media::StarboardRendererConfig::ExperimentalFeatures{},
        /*viewport_size=*/gfx::Size()
#if BUILDFLAG(IS_ANDROID)
            ,
        media::AndroidOverlayMojoFactoryCB()
#endif  // BUILDFLAG(IS_ANDROID)
    );
  }

  scoped_refptr<base::TestSimpleTaskRunner> media_task_runner_ =
      base::MakeRefCounted<base::TestSimpleTaskRunner>();
  std::unique_ptr<media::StarboardRenderer> renderer_;
};

}  // namespace

class LifecycleTest : public ShellTestBase {
 public:
  LifecycleTest() = default;

  void SetUp() override {
    ShellTestBase::SetUp();
    // Mirror CobaltMainDelegate + ContentMainRunnerImpl startup: initialize and
    // start HangWatcher in the enabled state before Shell::Initialize() runs.
    // Disable ThreadPool registration (matching CobaltHangWatcherDelegate) so
    // ShellTestBase's longer-lived ThreadPool workers do not outlive
    // hang_watcher_ and UAF in UnregisterThread() during ~ShellTestBase().
    hang_watcher_feature_list_.InitAndEnableFeatureWithParameters(
        base::kEnableHangWatcher, {{"threadpool_log_level", "0"}});
    base::HangWatcher::InitializeOnMainThread(
        base::HangWatcher::ProcessType::kBrowserProcess,
        /*emit_crashes=*/false);
    hang_watcher_ = std::make_unique<base::HangWatcher>();
    hang_watcher_->SetMonitoringPeriodForTesting(base::Hours(10));
    hang_watcher_->Start();
  }

  void CreateTestShell(bool is_visible) {
    InitializeShell(is_visible);
    WebContents::CreateParams create_params(browser_context());
    create_params.desired_renderer_state =
        WebContents::CreateParams::kNoRendererProcess;
    create_params.initially_hidden = !is_visible;
    std::unique_ptr<WebContents> web_contents(
        TestWebContents::Create(create_params));

    if (is_visible) {
      EXPECT_CALL(*platform_, CreatePlatformWindow(_, _));
    }
    EXPECT_CALL(*platform_, SetContents(_));

    shell_ = new Shell(std::move(web_contents), nullptr /* splash_contents */,
                       /*should_set_delegate=*/true, /*topic=*/"",
                       /*skip_for_testing=*/true);

    if (is_visible) {
      platform_->CreatePlatformWindow(shell_, gfx::Size(1920, 1080));
    }

    Shell::FinishShellInitialization(shell_);
  }

  void TearDown() override {
    media::StarboardRenderer::ResumeActiveRenderers();
    if (platform_) {
      cobalt::CobaltLifecycleManager::GetInstance()->RemoveObserver(platform_);
    }
    if (shell_) {
      EXPECT_CALL(*platform_, DestroyShell(shell_));
      EXPECT_CALL(*platform_, CleanUp(shell_));
      shell_->Close();
      task_environment()->RunUntilIdle();
      shell_ = nullptr;
    }
    hang_watcher_.reset();
    base::HangWatcher::UninitializeOnMainThreadForTesting();
    ShellTestBase::TearDown();
  }

  base::test::ScopedFeatureList hang_watcher_feature_list_;
  std::unique_ptr<base::HangWatcher> hang_watcher_;
  Shell* shell_ = nullptr;
};

TEST_F(LifecycleTest, StartupVisible) {
  ASSERT_TRUE(base::HangWatcher::IsEnabled());
  CreateTestShell(true /* is_visible */);
  EXPECT_TRUE(platform_->IsVisible());
  EXPECT_EQ(shell_->web_contents()->GetVisibility(), Visibility::VISIBLE);
  EXPECT_TRUE(base::HangWatcher::IsEnabled());
}

// When Cobalt starts hidden (preload), hang watching must start suspended until
// the shell is revealed.
TEST_F(LifecycleTest, StartupHidden) {
  ASSERT_TRUE(base::HangWatcher::IsEnabled());
  CreateTestShell(false /* is_visible */);
  EXPECT_FALSE(platform_->IsVisible());
  EXPECT_EQ(shell_->web_contents()->GetVisibility(), Visibility::HIDDEN);
  EXPECT_FALSE(base::HangWatcher::IsEnabled());
}

#if BUILDFLAG(IS_ANDROID) && !BUILDFLAG(IS_STARBOARD)
TEST_F(LifecycleTest, ClosingActivityWindowPreservesPlatformForRecreation) {
  CreateTestShell(true);
  ShellPlatformDelegate* platform = Shell::GetPlatform();
  EXPECT_CALL(*platform_, DestroyShell(shell_));
  EXPECT_CALL(*platform_, CleanUp(shell_));
  EXPECT_CALL(*platform_, DidCloseLastWindow()).WillOnce([this]() {
    platform_->ShellPlatformDelegate::DidCloseLastWindow();
  });

  shell_->Close();
  shell_ = nullptr;

  EXPECT_TRUE(Shell::windows().empty());
  EXPECT_EQ(platform, Shell::GetPlatform());
}
#endif

TEST_F(LifecycleTest, Reveal) {
  CreateTestShell(false /* is_visible */);
  EXPECT_FALSE(platform_->IsVisible());
  EXPECT_EQ(shell_->web_contents()->GetVisibility(), Visibility::HIDDEN);
  EXPECT_FALSE(base::HangWatcher::IsEnabled());

  // Simulate that the frame was visible before conceal, so OnReveal will
  // trigger WasShown().
  platform_->AddWebContentsToRevealForTesting(shell_->web_contents());

  // Trigger reveal.
  EXPECT_CALL(*platform_, OnReveal()).WillOnce([this]() {
    platform_->ShellPlatformDelegate::OnReveal();
  });
  EXPECT_CALL(*platform_, RevealShell(shell_))
      .WillOnce(
          [](content::Shell* shell) { shell->web_contents()->WasShown(); });
  Shell::OnReveal();

  EXPECT_TRUE(platform_->IsVisible());
  // Visibility should now be VISIBLE because we called WasShown() in OnReveal
  // to unblock the renderer.
  EXPECT_EQ(shell_->web_contents()->GetVisibility(), Visibility::VISIBLE);
  // HangWatcher must be resumed when revealed.
  EXPECT_TRUE(base::HangWatcher::IsEnabled());

  // Simulate Reveal ACK.
  platform_->OnPageVisibilityVisible(shell_);

  // Now visibility should be VISIBLE.
  EXPECT_EQ(shell_->web_contents()->GetVisibility(), Visibility::VISIBLE);
}

TEST_F(LifecycleTest, RedundantReveal) {
  CreateTestShell(false /* is_visible */);

  // First reveal.
  EXPECT_CALL(*platform_, OnReveal()).Times(1).WillOnce([this]() {
    platform_->ShellPlatformDelegate::OnReveal();
  });
  EXPECT_CALL(*platform_, RevealShell(shell_));
  Shell::OnReveal();

  // Second reveal (should be ignored by idempotent Shell logic).
  EXPECT_CALL(*platform_, OnReveal()).Times(0);
  Shell::OnReveal();
}

TEST_F(LifecycleTest, Conceal) {
  CreateTestShell(true /* is_visible */);
  EXPECT_TRUE(platform_->IsVisible());
  EXPECT_EQ(shell_->web_contents()->GetVisibility(), Visibility::VISIBLE);
  EXPECT_TRUE(base::HangWatcher::IsEnabled());

  // Trigger conceal.
  EXPECT_CALL(*platform_, OnConceal()).WillOnce([this]() {
    platform_->ShellPlatformDelegate::OnConceal();
  });
  EXPECT_CALL(*platform_, ConcealShell(shell_));
  Shell::OnConceal();

  // Symmetrical unit-test trigger: since there are no active Blink frames to
  // dispatch Mojo visibility ACKs, we manually invoke the observer callback
  // on the platform manager base class.
  static_cast<cobalt::CobaltLifecycleManagerObserver*>(platform_)
      ->OnAllFramesConcealed(shell_->web_contents());
  base::RunLoop().RunUntilIdle();

  EXPECT_FALSE(platform_->IsVisible());
  EXPECT_EQ(shell_->web_contents()->GetVisibility(), Visibility::HIDDEN);
  // HangWatcher must be suspended when concealed.
  EXPECT_FALSE(base::HangWatcher::IsEnabled());
}

TEST_F(LifecycleTest, FreezeUnfreeze) {
  CreateTestShell(false /* is_visible */);
  TestWebContents* test_web_contents =
      static_cast<TestWebContents*>(shell_->web_contents());
  EXPECT_FALSE(base::HangWatcher::IsEnabled());

  // Trigger freeze.
  EXPECT_CALL(*platform_, OnFreeze()).WillOnce([this]() {
    platform_->ShellPlatformDelegate::OnFreeze();
  });
  Shell::OnFreeze();
  EXPECT_TRUE(test_web_contents->IsPageFrozen());
  EXPECT_FALSE(base::HangWatcher::IsEnabled());

  // Trigger unfreeze.
  EXPECT_CALL(*platform_, OnUnfreeze()).WillOnce([this]() {
    platform_->ShellPlatformDelegate::OnUnfreeze();
  });
  Shell::OnUnfreeze();
  EXPECT_FALSE(test_web_contents->IsPageFrozen());
  // HangWatcher must NOT be prematurely resumed while still concealed.
  EXPECT_FALSE(base::HangWatcher::IsEnabled());
}

// Verifies HangWatcher suspends on conceal, stays suspended across background
// freeze/unfreeze, and resumes once revealed.
TEST_F(LifecycleTest, HangWatcherLifecycleSymmetry) {
  CreateTestShell(true /* is_visible */);
  EXPECT_TRUE(platform_->IsVisible());

  // 1. Initial foreground state: HangWatcher starts active.
  EXPECT_TRUE(base::HangWatcher::IsEnabled());

  // 2. Conceal (Home button pressed): HangWatcher suspends.
  EXPECT_CALL(*platform_, OnConceal()).WillOnce([this]() {
    platform_->ShellPlatformDelegate::OnConceal();
  });
  EXPECT_CALL(*platform_, ConcealShell(shell_));
  Shell::OnConceal();
  static_cast<cobalt::CobaltLifecycleManagerObserver*>(platform_)
      ->OnAllFramesConcealed(shell_->web_contents());
  base::RunLoop().RunUntilIdle();

  EXPECT_FALSE(platform_->IsVisible());
  EXPECT_FALSE(base::HangWatcher::IsEnabled());

  // 3. Freeze: HangWatcher remains suspended.
  EXPECT_CALL(*platform_, OnFreeze()).WillOnce([this]() {
    platform_->ShellPlatformDelegate::OnFreeze();
  });
  Shell::OnFreeze();
  EXPECT_FALSE(base::HangWatcher::IsEnabled());

  // 4. Unfreeze: HangWatcher remains suspended (no premature resume while
  // concealed).
  EXPECT_CALL(*platform_, OnUnfreeze()).WillOnce([this]() {
    platform_->ShellPlatformDelegate::OnUnfreeze();
  });
  Shell::OnUnfreeze();
  EXPECT_FALSE(base::HangWatcher::IsEnabled());

  // 5. Reveal (App foregrounded): HangWatcher resumes.
  platform_->AddWebContentsToRevealForTesting(shell_->web_contents());
  EXPECT_CALL(*platform_, OnReveal()).WillOnce([this]() {
    platform_->ShellPlatformDelegate::OnReveal();
  });
  EXPECT_CALL(*platform_, RevealShell(shell_))
      .WillOnce(
          [](content::Shell* shell) { shell->web_contents()->WasShown(); });
  Shell::OnReveal();
  static_cast<cobalt::CobaltLifecycleManagerObserver*>(platform_)
      ->OnAllFramesVisible(shell_->web_contents());

  EXPECT_TRUE(platform_->IsVisible());
  EXPECT_TRUE(base::HangWatcher::IsEnabled());
}

// When a preloaded hidden shell goes through freeze/unfreeze cycles in the
// background, HangWatcher must stay suspended until the first reveal.
TEST_F(LifecycleTest, PreloadFreezeUnfreezeCyclesStaySuspendedUntilReveal) {
  ASSERT_TRUE(base::HangWatcher::IsEnabled());
  CreateTestShell(false /* is_visible */);
  EXPECT_FALSE(platform_->IsVisible());
  EXPECT_FALSE(base::HangWatcher::IsEnabled());

  for (int i = 0; i < 2; ++i) {
    Shell::OnFreeze();
    EXPECT_FALSE(base::HangWatcher::IsEnabled());
    Shell::OnUnfreeze();
    EXPECT_FALSE(base::HangWatcher::IsEnabled());
  }

  platform_->AddWebContentsToRevealForTesting(shell_->web_contents());
  EXPECT_CALL(*platform_, RevealShell(shell_))
      .WillOnce(
          [](content::Shell* shell) { shell->web_contents()->WasShown(); });
  Shell::OnReveal();
  platform_->OnPageVisibilityVisible(shell_);
  static_cast<cobalt::CobaltLifecycleManagerObserver*>(platform_)
      ->OnAllFramesVisible(shell_->web_contents());
  EXPECT_TRUE(platform_->IsVisible());
  EXPECT_TRUE(base::HangWatcher::IsEnabled());
}

// When the user backgrounds the app and immediately returns to the foreground
// before the renderer's conceal ACK arrives, hang watching must resume even
// though ShellPlatformDelegate still reports visible.
TEST_F(LifecycleTest, RevealBeforeConcealAckResumesHangWatcher) {
  CreateTestShell(/*is_visible=*/true);
  ASSERT_TRUE(base::HangWatcher::IsEnabled());

  Shell::OnConceal();
  // Conceal ACK has not arrived yet, so platform_->IsVisible() is still true,
  // while HangWatcher is already suspended.
  ASSERT_TRUE(platform_->IsVisible());
  EXPECT_FALSE(base::HangWatcher::IsEnabled());

  Shell::OnReveal();
  EXPECT_TRUE(base::HangWatcher::IsEnabled());
}

TEST_F(LifecycleTest, BlurFocus) {
  CreateTestShell(true /* is_visible */);
  EXPECT_TRUE(base::HangWatcher::IsEnabled());

  // Trigger blur.
  EXPECT_CALL(*platform_, OnBlur());
  Shell::OnBlur();
  EXPECT_TRUE(base::HangWatcher::IsEnabled());

  // Trigger focus.
  EXPECT_CALL(*platform_, OnFocus());
  Shell::OnFocus();
  EXPECT_TRUE(base::HangWatcher::IsEnabled());
}

// When the user presses HOME or switches apps, the platform window must not be
// destroyed via ConcealShell() until all renderer frames have acknowledged
// conceal and OnConcealCompleted is ready to fire.
TEST_F(LifecycleTest, ConcealSequencesConcealShellBeforeOnConcealCompleted) {
  CreateTestShell(true /* is_visible */);

  class MockLifecycleObserver : public cobalt::CobaltLifecycleManagerObserver {
   public:
    MockLifecycleObserver() {
      cobalt::CobaltLifecycleManager::GetInstance()->AddObserver(this);
    }
    ~MockLifecycleObserver() override {
      cobalt::CobaltLifecycleManager::GetInstance()->RemoveObserver(this);
    }
    MOCK_METHOD(void,
                OnAllFramesVisible,
                (content::WebContents * web_contents),
                (override));
    MOCK_METHOD(void,
                OnConcealCompleted,
                (content::WebContents * web_contents),
                (override));
  };

  testing::StrictMock<MockLifecycleObserver> observer;

  EXPECT_CALL(*platform_, OnConceal()).WillOnce([this]() {
    platform_->ShellPlatformDelegate::OnConceal();
  });
  EXPECT_CALL(*platform_, ConcealShell(shell_)).Times(0);
  Shell::OnConceal();
  testing::Mock::VerifyAndClearExpectations(platform_);

  testing::InSequence seq;
  EXPECT_CALL(*platform_, ConcealShell(shell_));
  EXPECT_CALL(observer, OnConcealCompleted(shell_->web_contents()));

  static_cast<cobalt::CobaltLifecycleManagerObserver*>(platform_)
      ->OnAllFramesConcealed(shell_->web_contents());
  base::RunLoop().RunUntilIdle();
}

// When the user backgrounds the app while video is playing, ConcealShell()
// must wait for the StarboardRenderer media barrier to finish destroying
// active SbPlayer instances before destroying the native SbWindow.
TEST_F(LifecycleTest, ConcealWaitsForMediaServiceBarrierBeforeConcealShell) {
  CreateTestShell(true /* is_visible */);

  FakeStarboardRendererBarrier fake_barrier;

  EXPECT_CALL(*platform_, OnConceal()).WillOnce([this]() {
    platform_->ShellPlatformDelegate::OnConceal();
  });
  Shell::OnConceal();

  // Before the StarboardRenderer barrier replies, ConcealShell must not be
  // called.
  EXPECT_CALL(*platform_, ConcealShell(shell_)).Times(0);
  static_cast<cobalt::CobaltLifecycleManagerObserver*>(platform_)
      ->OnAllFramesConcealed(shell_->web_contents());
  task_environment()->RunUntilIdle();
  EXPECT_TRUE(fake_barrier.suspend_called());
  EXPECT_TRUE(fake_barrier.IsConcealed());
  testing::Mock::VerifyAndClearExpectations(platform_);

  // Once the StarboardRenderer barrier replies, ConcealShell runs.
  EXPECT_CALL(*platform_, ConcealShell(shell_)).Times(1);
  fake_barrier.CompleteSuspend();
  task_environment()->RunUntilIdle();
  EXPECT_FALSE(platform_->IsVisible());

  // OnReveal clears the StarboardRenderer concealed state.
  EXPECT_CALL(*platform_, OnReveal()).WillOnce([this]() {
    platform_->ShellPlatformDelegate::OnReveal();
  });
  EXPECT_CALL(*platform_, RevealShell(shell_));
  Shell::OnReveal();
  task_environment()->RunUntilIdle();
  EXPECT_FALSE(fake_barrier.IsConcealed());
}

// When the user rapidly backgrounds, foregrounds, and backgrounds the app
// again, a late media barrier callback from the first conceal must not tear
// down the shell window early while the second conceal is still tearing down
// media.
TEST_F(LifecycleTest, RapidRevealAndConcealIgnoresStaleMediaBarrierCallback) {
  CreateTestShell(true /* is_visible */);

  FakeStarboardRendererBarrier fake_barrier;

  // First Conceal: enter media barrier and capture its pending callback.
  EXPECT_CALL(*platform_, OnConceal()).WillOnce([this]() {
    platform_->ShellPlatformDelegate::OnConceal();
  });
  Shell::OnConceal();
  static_cast<cobalt::CobaltLifecycleManagerObserver*>(platform_)
      ->OnAllFramesConcealed(shell_->web_contents());
  task_environment()->RunUntilIdle();
  base::OnceClosure stale_barrier_cb = fake_barrier.TakePendingCallback();
  ASSERT_FALSE(stale_barrier_cb.is_null());

  // Rapid Reveal before the first media barrier finishes.
  EXPECT_CALL(*platform_, OnReveal()).WillOnce([this]() {
    platform_->ShellPlatformDelegate::OnReveal();
  });
  EXPECT_CALL(*platform_, RevealShell(shell_));
  Shell::OnReveal();
  task_environment()->RunUntilIdle();
  EXPECT_TRUE(platform_->IsVisible());

  // Second Conceal: enter media barrier again and capture the new callback.
  EXPECT_CALL(*platform_, OnConceal()).WillOnce([this]() {
    platform_->ShellPlatformDelegate::OnConceal();
  });
  Shell::OnConceal();
  static_cast<cobalt::CobaltLifecycleManagerObserver*>(platform_)
      ->OnAllFramesConcealed(shell_->web_contents());
  task_environment()->RunUntilIdle();
  base::OnceClosure active_barrier_cb = fake_barrier.TakePendingCallback();
  ASSERT_FALSE(active_barrier_cb.is_null());
  testing::Mock::VerifyAndClearExpectations(platform_);

  // Running the stale callback from the first conceal must be ignored and must
  // not trigger ConcealShell prematurely while the second barrier is pending.
  EXPECT_CALL(*platform_, ConcealShell(shell_)).Times(0);
  std::move(stale_barrier_cb).Run();
  task_environment()->RunUntilIdle();
  testing::Mock::VerifyAndClearExpectations(platform_);

  // Running the active callback from the second conceal completes ConcealShell.
  EXPECT_CALL(*platform_, ConcealShell(shell_)).Times(1);
  std::move(active_barrier_cb).Run();
  task_environment()->RunUntilIdle();
}

// Verifies the user journey where the app attempts to return to the foreground
// but native SbWindowCreate() fails because the OS surface disappeared
// mid-reveal: OnReveal() must not resume deferred StarboardRenderers while
// HasPlatformWindow() is false, keeping them concealed until a later reveal
// creates a valid platform window.
TEST_F(LifecycleTest, RevealWithoutPlatformWindowKeepsRenderersConcealed) {
  CreateTestShell(true /* is_visible */);

  FakeStarboardRendererBarrier fake_barrier;

  EXPECT_CALL(*platform_, OnConceal()).WillOnce([this]() {
    platform_->ShellPlatformDelegate::OnConceal();
  });
  Shell::OnConceal();
  static_cast<cobalt::CobaltLifecycleManagerObserver*>(platform_)
      ->OnAllFramesConcealed(shell_->web_contents());
  EXPECT_CALL(*platform_, ConcealShell(shell_)).Times(1);
  fake_barrier.CompleteSuspend();
  task_environment()->RunUntilIdle();
  EXPECT_TRUE(fake_barrier.IsConcealed());
  testing::Mock::VerifyAndClearExpectations(platform_);

  // Failed reveal where SbWindowCreate() failed (HasPlatformWindow() == false).
  EXPECT_CALL(*platform_, OnReveal()).WillOnce([this]() {
    platform_->ShellPlatformDelegate::OnReveal();
  });
  EXPECT_CALL(*platform_, RevealShell(shell_));
  EXPECT_CALL(*platform_, HasPlatformWindow()).WillOnce(testing::Return(false));
  Shell::OnReveal();
  task_environment()->RunUntilIdle();

  EXPECT_TRUE(fake_barrier.IsConcealed());
  EXPECT_FALSE(fake_barrier.HasPendingMediaTask());
  testing::Mock::VerifyAndClearExpectations(platform_);

  // Subsequent re-conceal followed by a successful reveal
  // (HasPlatformWindow() == true) resumes active renderers after RevealShell().
  EXPECT_CALL(*platform_, OnConceal()).WillOnce([this]() {
    platform_->ShellPlatformDelegate::OnConceal();
  });
  Shell::OnConceal();
  static_cast<cobalt::CobaltLifecycleManagerObserver*>(platform_)
      ->OnAllFramesConcealed(shell_->web_contents());
  EXPECT_CALL(*platform_, ConcealShell(shell_)).Times(1);
  fake_barrier.CompleteSuspend();
  task_environment()->RunUntilIdle();
  testing::Mock::VerifyAndClearExpectations(platform_);

  EXPECT_CALL(*platform_, OnReveal()).WillOnce([this]() {
    platform_->ShellPlatformDelegate::OnReveal();
  });
  EXPECT_CALL(*platform_, RevealShell(shell_)).WillOnce([&](Shell*) {
    EXPECT_TRUE(fake_barrier.IsConcealed());
  });
  EXPECT_CALL(*platform_, HasPlatformWindow()).WillOnce(testing::Return(true));
  Shell::OnReveal();
  task_environment()->RunUntilIdle();

  EXPECT_FALSE(fake_barrier.IsConcealed());
  EXPECT_TRUE(fake_barrier.HasPendingMediaTask());
}

// Minimal MediaPlayer Mojo receiver used to verify that players registering
// after conceal has already hidden the WebContents receive
// SuspendForFrameClosed().
class TestMediaPlayer final : public media::mojom::MediaPlayer {
 public:
  mojo::AssociatedReceiver<media::mojom::MediaPlayer>& receiver() {
    return receiver_;
  }
  int suspend_count() const { return suspend_count_; }

  void RequestPlay() override {}
  void RequestPause(bool triggered_by_user) override {}
  void RequestSeekForward(base::TimeDelta seek_time) override {}
  void RequestSeekBackward(base::TimeDelta seek_time) override {}
  void RequestSeekTo(base::TimeDelta seek_time) override {}
  void RequestEnterPictureInPicture() override {}
  void RequestMute(bool mute) override {}
  void SetVolumeMultiplier(double multiplier) override {}
  void SetPersistentState(bool persistent) override {}
  void SetPowerExperimentState(bool enabled) override {}
  void SetAudioSinkId(const std::string& sink_id) override {}
  void SuspendForFrameClosed() override { ++suspend_count_; }
  void RequestMediaRemoting() override {}
  void RequestVisibility(
      RequestVisibilityCallback request_visibility_callback) override {}
  void RecordAutoPictureInPictureInfo(
      const media::PictureInPictureEventsInfo::AutoPipInfo&
          auto_picture_in_picture_info) override {}

 private:
  mojo::AssociatedReceiver<media::mojom::MediaPlayer> receiver_{this};
  int suspend_count_ = 0;
};

// Verifies the user journey where a media player's OnMediaPlayerAdded()
// registration reaches the browser after conceal has already hidden the
// WebContents and suspended existing players: the late-registering player
// must immediately receive SuspendForFrameClosed().
TEST_F(LifecycleTest, OnMediaPlayerAddedWhileHiddenSuspendsPlayer) {
  CreateTestShell(true /* is_visible */);

  EXPECT_CALL(*platform_, OnConceal()).WillOnce([this]() {
    platform_->ShellPlatformDelegate::OnConceal();
  });
  Shell::OnConceal();
  ASSERT_EQ(shell_->web_contents()->GetVisibility(), Visibility::HIDDEN);

  auto* web_contents = static_cast<TestWebContents*>(shell_->web_contents());
  MediaWebContentsObserver* media_observer =
      web_contents->media_web_contents_observer();
  ASSERT_NE(media_observer, nullptr);

  mojo::AssociatedRemote<media::mojom::MediaPlayerHost> player_host;
  media_observer->BindMediaPlayerHost(
      web_contents->GetPrimaryMainFrame()->GetGlobalId(),
      player_host.BindNewEndpointAndPassDedicatedReceiver());

  TestMediaPlayer player;
  mojo::AssociatedRemote<media::mojom::MediaPlayerObserver> player_observer;
  player_host->OnMediaPlayerAdded(
      player.receiver().BindNewEndpointAndPassRemote(),
      player_observer.BindNewEndpointAndPassReceiver(), /*player_id=*/0);

  player_host.FlushForTesting();
  player.receiver().FlushForTesting();
  EXPECT_EQ(player.suspend_count(), 1);
}

}  // namespace content
