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

#include "content/renderer/media/cobalt/video_hole_web_media_player.h"

#include <cmath>
#include <limits>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "base/dcheck_is_on.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/scoped_refptr.h"
#include "base/test/bind.h"
#include "base/test/task_environment.h"
#include "base/test/test_simple_task_runner.h"
#include "cc/layers/layer.h"
#include "cc/layers/layer_impl.h"
#include "cc/test/layer_tree_impl_test_base.h"
#include "cc/test/property_tree_test_utils.h"
#include "components/viz/common/quads/draw_quad.h"
#include "components/viz/common/quads/video_hole_draw_quad.h"
#include "media/base/audio_codecs.h"
#include "media/base/media_content_type.h"
#include "media/base/video_codecs.h"
#include "testing/gmock/include/gmock/gmock.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "third_party/blink/public/platform/web_media_player.h"
#include "third_party/blink/public/platform/web_media_player_source.h"
#include "third_party/blink/public/platform/web_media_source.h"
#include "third_party/blink/public/platform/web_string.h"
#include "third_party/blink/renderer/platform/media/media_player_client.h"  // nogncheck
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/geometry/size.h"
#include "url/gurl.h"

namespace content {
namespace {

using ::testing::_;
using ::testing::ElementsAre;
using ::testing::InSequence;
using ::testing::NiceMock;

constexpr char kSplashDocumentUrl[] = "h5vcc-embedded://splash.html";
constexpr char kValidVideoHoleUrl[] =
    "blob:h5vcc-embedded://splash.html/1234#cobalt-video-hole";

// Mock blink::MediaPlayerClient standing in for HTMLMediaElement, which is the
// concrete WebMediaPlayerClient passed to VideoHoleWebMediaPlayer::MaybeCreate.
// Lives on the main test thread and must outlive the VideoHoleWebMediaPlayer.
class MockMediaPlayerClient : public blink::MediaPlayerClient {
 public:
  MockMediaPlayerClient() = default;
  MockMediaPlayerClient(const MockMediaPlayerClient&) = delete;
  MockMediaPlayerClient& operator=(const MockMediaPlayerClient&) = delete;
  ~MockMediaPlayerClient() = default;

  MOCK_METHOD(void, NetworkStateChanged, (), (override));
  MOCK_METHOD(void, ReadyStateChanged, (), (override));
  MOCK_METHOD(void, TimeChanged, (), (override));
  MOCK_METHOD(void, Repaint, (), (override));
  MOCK_METHOD(void, DurationChanged, (), (override));
  MOCK_METHOD(void, SizeChanged, (), (override));
  MOCK_METHOD(void, SetCcLayer, (cc::Layer*), (override));
  MOCK_METHOD(void, AddMediaTrack, (const media::MediaTrack&), (override));
  MOCK_METHOD(void, RemoveMediaTrack, (const media::MediaTrack&), (override));
  MOCK_METHOD(void,
              MediaSourceOpened,
              (std::unique_ptr<blink::WebMediaSource>),
              (override));
  MOCK_METHOD(void,
              RemotePlaybackCompatibilityChanged,
              (const blink::KURL&, bool),
              (override));
  MOCK_METHOD(bool, WasAlwaysMuted, (), (override));
  MOCK_METHOD(bool, HasSelectedVideoTrack, (), (override));
  MOCK_METHOD(blink::WebMediaPlayer::TrackId,
              GetSelectedVideoTrackId,
              (),
              (override));
  MOCK_METHOD(void,
              MediaRemotingStarted,
              (const blink::WebString&),
              (override));
  MOCK_METHOD(void, MediaRemotingStopped, (int), (override));
  MOCK_METHOD(bool, HasNativeControls, (), (override));
  MOCK_METHOD(bool, IsAudioElement, (), (override));
  MOCK_METHOD(blink::WebMediaPlayer::DisplayType,
              GetDisplayType,
              (),
              (const, override));
  MOCK_METHOD(bool, CouldPlayIfEnoughData, (), (const, override));
  MOCK_METHOD(bool, IsInAutoPIP, (), (const, override));
  MOCK_METHOD(void, ResumePlayback, (), (override));
  MOCK_METHOD(void,
              PausePlayback,
              (blink::WebMediaPlayer::PauseReason),
              (override));
  MOCK_METHOD(void, DidPlayerStartPlaying, (), (override));
  MOCK_METHOD(void, DidPlayerPaused, (bool), (override));
  MOCK_METHOD(void, DidPlayerMutedStatusChange, (bool), (override));
  MOCK_METHOD(void,
              DidMediaMetadataChange,
              (bool,
               bool,
               media::AudioCodec,
               media::VideoCodec,
               media::MediaContentType,
               bool),
              (override));
  MOCK_METHOD(void,
              DidPlayerMediaPositionStateChange,
              (double, base::TimeDelta, base::TimeDelta, bool),
              (override));
  MOCK_METHOD(void, DidDisableAudioOutputSinkChanges, (), (override));
  MOCK_METHOD(void, DidUseAudioServiceChange, (bool), (override));
  MOCK_METHOD(void, DidPlayerSizeChange, (const gfx::Size&), (override));
  MOCK_METHOD(void, OnFirstFrame, (base::TimeTicks, size_t), (override));
  MOCK_METHOD(void, OnPictureInPictureStateChange, (), (override));
  MOCK_METHOD(void, OnRemotePlaybackDisabled, (bool), (override));
  MOCK_METHOD(int, GetElementId, (), (override));
};

class VideoHoleWebMediaPlayerTest : public testing::Test {
 protected:
  VideoHoleWebMediaPlayerTest()
      : compositor_task_runner_(
            base::MakeRefCounted<base::TestSimpleTaskRunner>()) {}

  ~VideoHoleWebMediaPlayerTest() override {
    compositor_task_runner_->RunPendingTasks();
    task_environment_.RunUntilIdle();
  }

  std::unique_ptr<blink::WebMediaPlayer> CreateValidPlayer(
      scoped_refptr<base::SingleThreadTaskRunner> compositor_task_runner =
          nullptr) {
    return VideoHoleWebMediaPlayer::MaybeCreate(
        GURL(kValidVideoHoleUrl), GURL(kSplashDocumentUrl), &client_,
        task_environment_.GetMainThreadTaskRunner(),
        compositor_task_runner ? std::move(compositor_task_runner)
                               : compositor_task_runner_);
  }

  base::test::TaskEnvironment task_environment_;
  scoped_refptr<base::TestSimpleTaskRunner> compositor_task_runner_;
  NiceMock<MockMediaPlayerClient> client_;
};

TEST_F(VideoHoleWebMediaPlayerTest,
       MaybeCreateSucceedsForH5vccEmbeddedBlobWithFragment) {
  std::unique_ptr<blink::WebMediaPlayer> player = CreateValidPlayer();
  ASSERT_NE(player, nullptr);

  EXPECT_EQ(player->GetSrcAfterRedirects(), GURL(kValidVideoHoleUrl));
  EXPECT_EQ(player->GetNetworkState(),
            blink::WebMediaPlayer::kNetworkStateEmpty);
  EXPECT_EQ(player->GetReadyState(),
            blink::WebMediaPlayer::kReadyStateHaveNothing);
  EXPECT_TRUE(std::isnan(player->Duration()));
  EXPECT_FALSE(player->HasAvailableVideoFrame());
  EXPECT_FALSE(player->HasReadableVideoFrame());
  EXPECT_TRUE(player->HasVideo());
  EXPECT_FALSE(player->HasAudio());
  EXPECT_TRUE(player->Paused());
  EXPECT_FALSE(player->Seeking());
  EXPECT_FALSE(player->IsEnded());
  EXPECT_EQ(player->CurrentTime(), 0.0);
  EXPECT_EQ(player->NaturalSize(), gfx::Size(1920, 1080));
  EXPECT_EQ(player->VisibleSize(), gfx::Size(1920, 1080));
  EXPECT_TRUE(player->PassedTimingAllowOriginCheck());
  EXPECT_FALSE(player->WouldTaintOrigin());
}

TEST_F(VideoHoleWebMediaPlayerTest,
       MaybeCreateRejectsNonEmbeddedDocumentOrigin) {
  auto main_runner = task_environment_.GetMainThreadTaskRunner();
  const GURL video_hole_url(kValidVideoHoleUrl);

  EXPECT_EQ(VideoHoleWebMediaPlayer::MaybeCreate(
                video_hole_url, GURL("https://www.youtube.com/tv"), &client_,
                main_runner, compositor_task_runner_),
            nullptr);
  EXPECT_EQ(VideoHoleWebMediaPlayer::MaybeCreate(
                video_hole_url, GURL("http://localhost/splash.html"), &client_,
                main_runner, compositor_task_runner_),
            nullptr);
  EXPECT_EQ(VideoHoleWebMediaPlayer::MaybeCreate(
                video_hole_url, GURL("about:blank"), &client_, main_runner,
                compositor_task_runner_),
            nullptr);
  EXPECT_EQ(VideoHoleWebMediaPlayer::MaybeCreate(video_hole_url, GURL(),
                                                 &client_, main_runner,
                                                 compositor_task_runner_),
            nullptr);
}

TEST_F(VideoHoleWebMediaPlayerTest,
       MaybeCreateRejectsNonBlobOrWrongFragmentUrl) {
  auto main_runner = task_environment_.GetMainThreadTaskRunner();
  const GURL doc_url(kSplashDocumentUrl);

  // Blob URL without fragment.
  EXPECT_EQ(VideoHoleWebMediaPlayer::MaybeCreate(
                GURL("blob:h5vcc-embedded://splash.html/1234"), doc_url,
                &client_, main_runner, compositor_task_runner_),
            nullptr);
  // Blob URL with a different fragment.
  EXPECT_EQ(VideoHoleWebMediaPlayer::MaybeCreate(
                GURL("blob:h5vcc-embedded://splash.html/1234#other"), doc_url,
                &client_, main_runner, compositor_task_runner_),
            nullptr);
  // Non-blob URL with the video hole fragment.
  EXPECT_EQ(VideoHoleWebMediaPlayer::MaybeCreate(
                GURL("h5vcc-embedded://splash.webm#cobalt-video-hole"), doc_url,
                &client_, main_runner, compositor_task_runner_),
            nullptr);
  EXPECT_EQ(VideoHoleWebMediaPlayer::MaybeCreate(
                GURL("https://example.com/splash.webm#cobalt-video-hole"),
                doc_url, &client_, main_runner, compositor_task_runner_),
            nullptr);
}

TEST_F(VideoHoleWebMediaPlayerTest, MaybeCreateRejectsNullArguments) {
  auto main_runner = task_environment_.GetMainThreadTaskRunner();
  const GURL video_hole_url(kValidVideoHoleUrl);
  const GURL doc_url(kSplashDocumentUrl);

  EXPECT_EQ(VideoHoleWebMediaPlayer::MaybeCreate(
                video_hole_url, doc_url, /*client=*/nullptr, main_runner,
                compositor_task_runner_),
            nullptr);
  EXPECT_EQ(VideoHoleWebMediaPlayer::MaybeCreate(
                video_hole_url, doc_url, &client_,
                /*main_task_runner=*/nullptr, compositor_task_runner_),
            nullptr);
}

TEST_F(VideoHoleWebMediaPlayerTest,
       LoadAttachesOpaqueVideoLayerAndReachesHaveEnoughData) {
  std::unique_ptr<blink::WebMediaPlayer> player = CreateValidPlayer();
  ASSERT_NE(player, nullptr);

  cc::Layer* attached_layer = nullptr;
  std::vector<blink::WebMediaPlayer::ReadyState> observed_ready_states;
  {
    InSequence seq;
    EXPECT_CALL(client_, SetCcLayer(_)).WillOnce([&](cc::Layer* layer) {
      attached_layer = layer;
    });
    EXPECT_CALL(client_, ReadyStateChanged()).WillOnce([&] {
      observed_ready_states.push_back(player->GetReadyState());
      EXPECT_EQ(player->Duration(), std::numeric_limits<double>::infinity());
      EXPECT_FALSE(player->HasAvailableVideoFrame());
    });
    EXPECT_CALL(client_, DurationChanged());
    EXPECT_CALL(client_, SizeChanged());
    EXPECT_CALL(client_, ReadyStateChanged()).WillOnce([&] {
      observed_ready_states.push_back(player->GetReadyState());
      EXPECT_TRUE(player->HasAvailableVideoFrame());
    });
    EXPECT_CALL(client_, NetworkStateChanged()).WillOnce([&] {
      EXPECT_EQ(player->GetNetworkState(),
                blink::WebMediaPlayer::kNetworkStateIdle);
    });
  }

  blink::WebMediaPlayerSource source;
  EXPECT_EQ(player->Load(blink::WebMediaPlayer::kLoadTypeURL, source,
                         blink::WebMediaPlayer::kCorsModeUnspecified,
                         /*is_cache_disabled=*/false),
            blink::WebMediaPlayer::LoadTiming::kImmediate);
  EXPECT_EQ(player->GetNetworkState(),
            blink::WebMediaPlayer::kNetworkStateLoading);

  // Calling Load() a second time is a no-op and does not double-notify.
  EXPECT_EQ(player->Load(blink::WebMediaPlayer::kLoadTypeURL, source,
                         blink::WebMediaPlayer::kCorsModeUnspecified,
                         /*is_cache_disabled=*/false),
            blink::WebMediaPlayer::LoadTiming::kImmediate);

  task_environment_.RunUntilIdle();

  ASSERT_NE(attached_layer, nullptr);
  EXPECT_TRUE(attached_layer->contents_opaque());
  EXPECT_THAT(observed_ready_states,
              ElementsAre(blink::WebMediaPlayer::kReadyStateHaveMetadata,
                          blink::WebMediaPlayer::kReadyStateHaveEnoughData));
  EXPECT_EQ(player->GetReadyState(),
            blink::WebMediaPlayer::kReadyStateHaveEnoughData);
  EXPECT_EQ(player->GetNetworkState(),
            blink::WebMediaPlayer::kNetworkStateIdle);
  EXPECT_EQ(player->Duration(), std::numeric_limits<double>::infinity());
  EXPECT_TRUE(player->HasAvailableVideoFrame());

  // Destruction detaches the layer.
  EXPECT_CALL(client_, SetCcLayer(nullptr)).Times(1);
  player.reset();
}

TEST_F(VideoHoleWebMediaPlayerTest, VideoLayerProducesVideoHoleDrawQuad) {
  // LayerTreeImplTestBase hardcodes id=1 for its root LayerImpl; advance the
  // cc::Layer id counter past 1 so CreateLayerImpl() never collides with it
  // when this test runs first.
  auto unused_layer = cc::Layer::Create();

  std::unique_ptr<blink::WebMediaPlayer> player = CreateValidPlayer();
  ASSERT_NE(player, nullptr);

  cc::Layer* attached_layer = nullptr;
  EXPECT_CALL(client_, SetCcLayer(_)).WillRepeatedly([&](cc::Layer* layer) {
    attached_layer = layer;
  });

  player->Load(blink::WebMediaPlayer::kLoadTypeURL,
               blink::WebMediaPlayerSource(),
               blink::WebMediaPlayer::kCorsModeUnspecified,
               /*is_cache_disabled=*/false);
  task_environment_.RunUntilIdle();
  ASSERT_NE(attached_layer, nullptr);

  cc::LayerTreeImplTestBase impl;
#if DCHECK_IS_ON()
  impl.task_runner_provider()->SetCurrentThreadIsImplThread(true);
  impl.task_runner_provider()->SetMainThreadBlocked(true);
#endif

  std::unique_ptr<cc::LayerImpl> layer_impl =
      attached_layer->CreateLayerImpl(impl.host_impl()->active_tree());
  ASSERT_NE(layer_impl, nullptr);
  EXPECT_EQ(layer_impl->GetLayerType(), cc::mojom::LayerType::kVideo);
  cc::LayerImpl* video_layer_impl = layer_impl.get();
  impl.host_impl()->active_tree()->AddLayer(std::move(layer_impl));

  constexpr gfx::Size kLayerSize(1920, 1080);
  video_layer_impl->SetBounds(kLayerSize);
  video_layer_impl->SetDrawsContent(true);
  video_layer_impl->SetVisibleLayerRectForTesting(gfx::Rect(kLayerSize));
  cc::CopyProperties(impl.root_layer(), video_layer_impl);
  impl.CalcDrawProps(kLayerSize);
  impl.AppendQuadsWithOcclusion(video_layer_impl, gfx::Rect());

  ASSERT_EQ(impl.quad_list().size(), 1u);
  const viz::DrawQuad* quad = impl.quad_list().front();
  ASSERT_EQ(quad->material, viz::DrawQuad::Material::kVideoHole);
  const auto* hole_quad = viz::VideoHoleDrawQuad::MaterialCast(quad);
  EXPECT_FALSE(hole_quad->overlay_plane_id.is_empty());
  EXPECT_EQ(hole_quad->rect, gfx::Rect(kLayerSize));

  // Destroying the player and running the compositor deletion task detaches
  // the provider cleanly from the active VideoLayerImpl.
  player.reset();
  compositor_task_runner_->RunPendingTasks();
}

TEST_F(VideoHoleWebMediaPlayerTest,
       DestructionDeletesProviderOnCompositorTaskRunner) {
  std::unique_ptr<blink::WebMediaPlayer> player = CreateValidPlayer();
  ASSERT_NE(player, nullptr);
  EXPECT_EQ(compositor_task_runner_->NumPendingTasks(), 0u);

  EXPECT_CALL(client_, SetCcLayer(nullptr)).Times(1);
  player.reset();

  // The frame provider is queued for deletion on the compositor task runner.
  EXPECT_EQ(compositor_task_runner_->NumPendingTasks(), 1u);
  compositor_task_runner_->RunPendingTasks();
  EXPECT_EQ(compositor_task_runner_->NumPendingTasks(), 0u);
}

TEST_F(VideoHoleWebMediaPlayerTest,
       DestructionFallsBackToMainTaskRunnerWhenCompositorRunnerIsNull) {
  auto main_runner = base::MakeRefCounted<base::TestSimpleTaskRunner>();
  std::unique_ptr<blink::WebMediaPlayer> player =
      VideoHoleWebMediaPlayer::MaybeCreate(
          GURL(kValidVideoHoleUrl), GURL(kSplashDocumentUrl), &client_,
          main_runner, /*compositor_task_runner=*/nullptr);
  ASSERT_NE(player, nullptr);
  EXPECT_EQ(main_runner->NumPendingTasks(), 0u);

  EXPECT_CALL(client_, SetCcLayer(nullptr)).Times(1);
  player.reset();

  EXPECT_EQ(main_runner->NumPendingTasks(), 1u);
  main_runner->RunPendingTasks();
  EXPECT_EQ(main_runner->NumPendingTasks(), 0u);
}

TEST_F(VideoHoleWebMediaPlayerTest, HandlesReentrantDestructionDuringLoad) {
  std::unique_ptr<blink::WebMediaPlayer> player = CreateValidPlayer();
  ASSERT_NE(player, nullptr);

  EXPECT_CALL(client_, ReadyStateChanged()).WillOnce([&] { player.reset(); });
  EXPECT_CALL(client_, DurationChanged()).Times(0);
  EXPECT_CALL(client_, SizeChanged()).Times(0);
  EXPECT_CALL(client_, NetworkStateChanged()).Times(0);

  player->Load(blink::WebMediaPlayer::kLoadTypeURL,
               blink::WebMediaPlayerSource(),
               blink::WebMediaPlayer::kCorsModeUnspecified,
               /*is_cache_disabled=*/false);
  task_environment_.RunUntilIdle();

  EXPECT_EQ(player, nullptr);
}

TEST_F(VideoHoleWebMediaPlayerTest, PlaybackControlsAndSetSinkId) {
  std::unique_ptr<blink::WebMediaPlayer> player = CreateValidPlayer();
  ASSERT_NE(player, nullptr);

  EXPECT_TRUE(player->Paused());
  player->Play();
  EXPECT_FALSE(player->Paused());
  player->Pause(blink::WebMediaPlayer::PauseReason::kPauseCalled);
  EXPECT_TRUE(player->Paused());

  EXPECT_CALL(client_, TimeChanged()).Times(1);
  player->Seek(1.5);
  task_environment_.RunUntilIdle();

  bool sink_callback_ran = false;
  std::optional<blink::WebSetSinkIdError> sink_error =
      blink::WebSetSinkIdError::kNotFound;
  EXPECT_TRUE(
      player->SetSinkId(blink::WebString(),
                        base::BindLambdaForTesting(
                            [&](std::optional<blink::WebSetSinkIdError> error) {
                              sink_callback_ran = true;
                              sink_error = error;
                            })));
  EXPECT_TRUE(sink_callback_ran);
  EXPECT_EQ(sink_error, std::nullopt);
}

}  // namespace
}  // namespace content
