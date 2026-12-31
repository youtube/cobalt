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

#include "media/mojo/clients/starboard/starboard_renderer_client.h"

#include <optional>

#include "base/functional/callback_helpers.h"
#include "base/task/sequenced_task_runner.h"
#include "base/test/gmock_callback_support.h"
#include "base/test/mock_callback.h"
#include "base/test/scoped_command_line.h"
#include "base/test/task_environment.h"
#include "base/time/time.h"
#include "build/build_config.h"
#include "media/base/fake_demuxer_stream.h"
#include "media/base/media_switches.h"
#include "media/base/mock_media_log.h"
#include "media/base/test_helpers.h"
#include "media/base/video_renderer_sink.h"
#include "media/mojo/common/starboard/mojo_renderer_bypass_bridge.h"
#include "media/mojo/mojom/renderer.mojom.h"
#include "media/mojo/mojom/renderer_extensions.mojom.h"
#include "media/renderers/video_overlay_factory.h"
#include "media/video/mock_gpu_video_accelerator_factories.h"
#include "mojo/public/cpp/bindings/pending_remote.h"
#include "mojo/public/cpp/bindings/remote.h"
#include "mojo/public/cpp/bindings/self_owned_receiver.h"
#include "testing/gmock/include/gmock/gmock.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "ui/gfx/geometry/rect_conversions.h"
#include "ui/gfx/geometry/size.h"

#if BUILDFLAG(IS_IOS_TVOS)
#include "media/starboard/url_player_demuxer.h"
#include "url/gurl.h"
#endif  // BUILDFLAG(IS_IOS_TVOS)

namespace media {

using ::testing::_;
using ::testing::Invoke;
using ::testing::NiceMock;
using ::testing::StrictMock;

namespace {

struct FakeMojomRendererCallRecord {
  bool initialize_with_bypass_bridge_called = false;
  uint32_t last_bypass_bridge_id = 0;
  std::optional<size_t> last_stream_count;
#if BUILDFLAG(IS_IOS_TVOS)
  bool initialize_with_url_result = true;
#endif  // BUILDFLAG(IS_IOS_TVOS)
  std::optional<uint64_t> last_sb_window_handle;
  std::vector<uint64_t> sb_window_handles;
};

class FakeMojomRenderer : public mojom::Renderer {
 public:
  explicit FakeMojomRenderer(FakeMojomRendererCallRecord* record = nullptr,
                             bool initialize_result = true)
      : record_(record), initialize_result_(initialize_result) {}
  ~FakeMojomRenderer() override = default;

  void Initialize(
      mojo::PendingAssociatedRemote<mojom::RendererClient>,
      std::optional<std::vector<mojo::PendingRemote<mojom::DemuxerStream>>>
          streams,
      InitializeCallback cb) override {
    if (record_) {
      record_->last_stream_count =
          streams ? std::make_optional(streams->size()) : std::nullopt;
    }
    std::move(cb).Run(initialize_result_);
  }
  MOCK_METHOD1(Flush, void(FlushCallback));
  void StartPlayingFrom(base::TimeDelta time) override {}
  MOCK_METHOD1(SetPlaybackRate, void(double));
  void SetVolume(float volume) override {}
  MOCK_METHOD2(SetCdm,
               void(const std::optional<base::UnguessableToken>&,
                    SetCdmCallback));
  void SetLatencyHint(std::optional<::base::TimeDelta> latency_hint) override {}

 private:
  FakeMojomRendererCallRecord* record_ = nullptr;
  const bool initialize_result_ = true;
};

class FakeStarboardRendererExtension
    : public mojom::StarboardRendererExtension {
 public:
  explicit FakeStarboardRendererExtension(
      FakeMojomRendererCallRecord* record = nullptr)
      : record_(record) {}
  ~FakeStarboardRendererExtension() override = default;

  MOCK_METHOD1(GetCurrentVideoFrame, void(GetCurrentVideoFrameCallback cb));
  void OnSbWindowHandleReady(uint64_t sb_window_handle) override {
    if (record_) {
      record_->last_sb_window_handle = sb_window_handle;
      record_->sb_window_handles.push_back(sb_window_handle);
    }
  }
  void InitializeWithBypassBridge(
      uint32_t bypass_bridge_id,
      InitializeWithBypassBridgeCallback cb) override {
    if (record_) {
      record_->initialize_with_bypass_bridge_called = true;
      record_->last_bypass_bridge_id = bypass_bridge_id;
    }
    std::move(cb).Run(true);
  }
#if BUILDFLAG(IS_ANDROID)
  MOCK_METHOD1(OnOverlayInfoChanged, void(const OverlayInfo& overlay_info));
#endif  // BUILDFLAG(IS_ANDROID)
  void OnGpuChannelTokenReady(
      mojom::CommandBufferIdPtr command_buffer_id) override {}
#if BUILDFLAG(IS_IOS_TVOS)
  void InitializeWithUrl(const std::string& url,
                         InitializeWithUrlCallback cb) override {
    std::move(cb).Run(record_ ? record_->initialize_with_url_result : true);
  }
#endif  // BUILDFLAG(IS_IOS_TVOS)
 private:
  FakeMojomRendererCallRecord* record_ = nullptr;
};

class MockVideoRendererSink : public VideoRendererSink {
 public:
  MockVideoRendererSink() = default;
  ~MockVideoRendererSink() override = default;

  MOCK_METHOD1(Start, void(RenderCallback*));
  MOCK_METHOD0(Stop, void());
  MOCK_METHOD2(PaintSingleFrame, void(scoped_refptr<VideoFrame>, bool));
};

class MockRendererClientStarboard : public RendererClient {
 public:
  MockRendererClientStarboard() = default;
  ~MockRendererClientStarboard() = default;

  MOCK_METHOD1(OnError, void(PipelineStatus));
  MOCK_METHOD1(OnFallback, void(PipelineStatus));
  void OnEnded() override {}
  MOCK_METHOD1(OnStatisticsUpdate, void(const PipelineStatistics&));
  MOCK_METHOD2(OnBufferingStateChange,
               void(BufferingState, BufferingStateChangeReason));
  MOCK_METHOD1(OnWaiting, void(WaitingReason));
  MOCK_METHOD1(OnAudioConfigChange, void(const AudioDecoderConfig&));
  MOCK_METHOD1(OnVideoConfigChange, void(const VideoDecoderConfig&));
  MOCK_METHOD1(OnVideoNaturalSizeChange, void(const gfx::Size&));
  MOCK_METHOD1(OnVideoOpacityChange, void(bool));
  MOCK_METHOD1(OnVideoFrameRateChange, void(std::optional<int>));
  MOCK_METHOD0(IsVideoStreamAvailable, bool());
};

class StarboardRendererClientTest : public ::testing::Test {
 protected:
  StarboardRendererClientTest() = default;
  ~StarboardRendererClientTest() override = default;

  void SetUp() override {
    mock_gpu_factories_ =
        std::make_unique<NiceMock<MockGpuVideoAcceleratorFactories>>(nullptr);
    ON_CALL(*mock_gpu_factories_, GetChannelToken(_))
        .WillByDefault(
            Invoke([](base::OnceCallback<void(const base::UnguessableToken&)>
                          callback) {
              std::move(callback).Run(base::UnguessableToken());
            }));

    media_resource_ = std::make_unique<FakeMediaResource>(3, 9, false);
  }

  void InitializeStarboardRendererClient(bool with_gpu_factories = true,
                                         bool bypass_mojo_for_media = false,
                                         bool mojo_initialize_result = true) {
    mojo::PendingRemote<mojom::Renderer> renderer_remote;
    mojo::MakeSelfOwnedReceiver(
        std::make_unique<FakeMojomRenderer>(&fake_mojom_renderer_record_,
                                            mojo_initialize_result),
        renderer_remote.InitWithNewPipeAndPassReceiver());

    mojo::PendingRemote<mojom::StarboardRendererExtension>
        starboard_renderer_extensions_remote;
    mojo::MakeSelfOwnedReceiver(
        std::make_unique<FakeStarboardRendererExtension>(
            &fake_mojom_renderer_record_),
        starboard_renderer_extensions_remote.InitWithNewPipeAndPassReceiver());

    mojo::PendingRemote<media::mojom::StarboardRendererClientExtension>
        client_extension_remote;
    auto client_extension_receiver =
        client_extension_remote.InitWithNewPipeAndPassReceiver();
    auto mojo_renderer = std::make_unique<MojoRenderer>(
        task_environment_.GetMainThreadTaskRunner(),
        /*video_overlay_factory=*/nullptr,
        /*video_renderer_sink=*/nullptr, std::move(renderer_remote));
    auto overlay_factory = std::make_unique<VideoOverlayFactory>();
    starboard_renderer_client_ = std::make_unique<StarboardRendererClient>(
        task_environment_.GetMainThreadTaskRunner(), media_log_.Clone(),
        std::move(mojo_renderer), std::move(overlay_factory),
        &mock_video_renderer_sink_,
        std::move(starboard_renderer_extensions_remote),
        std::move(client_extension_receiver),
        /*get_sb_window_handle_callback=*/
        base::BindRepeating(
            [](SbWindowHandleReadyCallback cb) { std::move(cb).Run(0); }),
        with_gpu_factories ? mock_gpu_factories_.get() : nullptr
#if BUILDFLAG(IS_ANDROID)
        ,
        /*request_overlay_info_cb=*/base::DoNothing()
#endif  // BUILDFLAG(IS_ANDROID)
            ,
        bypass_mojo_for_media);
  }

  base::test::SingleThreadTaskEnvironment task_environment_;
  MockMediaLog media_log_;
  MockVideoRendererSink mock_video_renderer_sink_;
  std::unique_ptr<NiceMock<MockGpuVideoAcceleratorFactories>>
      mock_gpu_factories_;
  NiceMock<MockRendererClientStarboard> renderer_client_;
  base::MockOnceCallback<void(PipelineStatus)> renderer_init_cb_;
  std::unique_ptr<FakeMediaResource> media_resource_;
#if BUILDFLAG(IS_IOS_TVOS)
  UrlPlayerDemuxer url_player_demuxer_{
      task_environment_.GetMainThreadTaskRunner(),
      GURL("https://example.com/master.m3u8")};
#endif  // BUILDFLAG(IS_IOS_TVOS)
  std::unique_ptr<StarboardRendererClient> starboard_renderer_client_;
  FakeMojomRendererCallRecord fake_mojom_renderer_record_;
};

TEST_F(StarboardRendererClientTest, CreateAndDestroy) {
  // This is expected to not crash.
}

TEST_F(StarboardRendererClientTest, InitializeWithGpuFactories) {
  EXPECT_CALL(renderer_init_cb_, Run(HasStatusCode(PIPELINE_OK)));
  InitializeStarboardRendererClient();
  starboard_renderer_client_->Initialize(
      media_resource_.get(), &renderer_client_, renderer_init_cb_.Get());
  starboard_renderer_client_->UpdateStarboardRenderingMode(
      StarboardRenderingMode::kPunchOut);
  task_environment_.RunUntilIdle();
  EXPECT_GT(fake_mojom_renderer_record_.last_stream_count.value_or(0), 0u);
}

TEST_F(StarboardRendererClientTest, InitializeWithoutGpuFactories) {
  EXPECT_CALL(renderer_init_cb_, Run(HasStatusCode(PIPELINE_OK)));
  InitializeStarboardRendererClient(false);
  starboard_renderer_client_->Initialize(
      media_resource_.get(), &renderer_client_, renderer_init_cb_.Get());
  starboard_renderer_client_->UpdateStarboardRenderingMode(
      StarboardRenderingMode::kPunchOut);
  task_environment_.RunUntilIdle();
}

TEST_F(StarboardRendererClientTest, PunchOutModeDoesNotStartSink) {
  InitializeStarboardRendererClient();
  starboard_renderer_client_->Initialize(media_resource_.get(),
                                         &renderer_client_, base::DoNothing());
  EXPECT_CALL(mock_video_renderer_sink_, Start(_)).Times(0);
  EXPECT_CALL(mock_video_renderer_sink_, Stop()).Times(0);
  starboard_renderer_client_->UpdateStarboardRenderingMode(
      StarboardRenderingMode::kPunchOut);
  task_environment_.RunUntilIdle();

  starboard_renderer_client_->StartPlayingFrom(base::Seconds(0));
  task_environment_.RunUntilIdle();
}

TEST_F(StarboardRendererClientTest, PunchOutModePaintsVideoHole) {
  InitializeStarboardRendererClient();
  starboard_renderer_client_->Initialize(media_resource_.get(),
                                         &renderer_client_, base::DoNothing());
  starboard_renderer_client_->UpdateStarboardRenderingMode(
      StarboardRenderingMode::kPunchOut);
  task_environment_.RunUntilIdle();

  const gfx::Size kVideoSize(640, 360);
  EXPECT_CALL(mock_video_renderer_sink_, PaintSingleFrame(_, false));
  starboard_renderer_client_->PaintVideoHoleFrame(kVideoSize);
  task_environment_.RunUntilIdle();
}

TEST_F(StarboardRendererClientTest, DecodeToTextureModeStartsAndStopsSink) {
  InitializeStarboardRendererClient();
  starboard_renderer_client_->Initialize(media_resource_.get(),
                                         &renderer_client_, base::DoNothing());
  EXPECT_CALL(mock_video_renderer_sink_,
              Start(starboard_renderer_client_.get()));
  starboard_renderer_client_->UpdateStarboardRenderingMode(
      StarboardRenderingMode::kDecodeToTexture);
  starboard_renderer_client_->StartPlayingFrom(base::Seconds(0));
  task_environment_.RunUntilIdle();

  EXPECT_CALL(mock_video_renderer_sink_, Stop());
  starboard_renderer_client_->OnEnded();
  task_environment_.RunUntilIdle();
}

TEST_F(StarboardRendererClientTest,
       DecodeToTextureModeWithoutStartingPlayback) {
  InitializeStarboardRendererClient();
  starboard_renderer_client_->Initialize(media_resource_.get(),
                                         &renderer_client_, base::DoNothing());
  EXPECT_CALL(mock_video_renderer_sink_, Start(_)).Times(0);
  starboard_renderer_client_->UpdateStarboardRenderingMode(
      StarboardRenderingMode::kDecodeToTexture);
  task_environment_.RunUntilIdle();

  EXPECT_CALL(mock_video_renderer_sink_, Stop()).Times(0);
  starboard_renderer_client_->OnEnded();
  task_environment_.RunUntilIdle();
}

TEST_F(StarboardRendererClientTest, InitializeWithBypassBridge) {
  base::test::ScopedCommandLine scoped_command_line;
  scoped_command_line.GetProcessCommandLine()->AppendSwitch("single-process");

  InitializeStarboardRendererClient(/*with_gpu_factories=*/true,
                                    /*bypass_mojo_for_media=*/true);

  EXPECT_CALL(renderer_init_cb_, Run(HasStatusCode(PIPELINE_OK)));
  starboard_renderer_client_->Initialize(
      media_resource_.get(), &renderer_client_, renderer_init_cb_.Get());
  starboard_renderer_client_->UpdateStarboardRenderingMode(
      StarboardRenderingMode::kPunchOut);

  task_environment_.RunUntilIdle();

  EXPECT_TRUE(fake_mojom_renderer_record_.initialize_with_bypass_bridge_called);
  EXPECT_EQ(fake_mojom_renderer_record_.last_stream_count,
            std::optional<size_t>(0));
  uint32_t bridge_id = fake_mojom_renderer_record_.last_bypass_bridge_id;
  EXPECT_NE(bridge_id, 0u);

  auto bridge = BypassBridgeRegistry::Get(bridge_id);
  ASSERT_TRUE(bridge);
  EXPECT_TRUE(bridge->IsActive());

  starboard_renderer_client_.reset();
  EXPECT_EQ(BypassBridgeRegistry::Get(bridge_id), nullptr);
}

TEST_F(StarboardRendererClientTest, InitializeWithBypassBridge_Failure) {
  base::test::ScopedCommandLine scoped_command_line;
  scoped_command_line.GetProcessCommandLine()->AppendSwitch("single-process");

  // Create a fake extension that calls cb(false) when
  // InitializeWithBypassBridge is invoked.
  class FailingStarboardRendererExtension
      : public FakeStarboardRendererExtension {
   public:
    void InitializeWithBypassBridge(
        uint32_t bypass_bridge_id,
        InitializeWithBypassBridgeCallback cb) override {
      std::move(cb).Run(false);
    }
  };

  mojo::PendingRemote<mojom::Renderer> renderer_remote;
  mojo::MakeSelfOwnedReceiver(std::make_unique<FakeMojomRenderer>(),
                              renderer_remote.InitWithNewPipeAndPassReceiver());

  mojo::PendingRemote<mojom::StarboardRendererExtension>
      starboard_renderer_extensions_remote;
  mojo::MakeSelfOwnedReceiver(
      std::make_unique<FailingStarboardRendererExtension>(),
      starboard_renderer_extensions_remote.InitWithNewPipeAndPassReceiver());

  mojo::PendingRemote<media::mojom::StarboardRendererClientExtension>
      client_extension_remote;
  auto client_extension_receiver =
      client_extension_remote.InitWithNewPipeAndPassReceiver();
  auto mojo_renderer = std::make_unique<MojoRenderer>(
      task_environment_.GetMainThreadTaskRunner(),
      /*video_overlay_factory=*/nullptr,
      /*video_renderer_sink=*/nullptr, std::move(renderer_remote));
  auto overlay_factory = std::make_unique<VideoOverlayFactory>();
  auto client = std::make_unique<StarboardRendererClient>(
      task_environment_.GetMainThreadTaskRunner(), media_log_.Clone(),
      std::move(mojo_renderer), std::move(overlay_factory),
      &mock_video_renderer_sink_,
      std::move(starboard_renderer_extensions_remote),
      std::move(client_extension_receiver),
      base::BindRepeating(
          [](SbWindowHandleReadyCallback cb) { std::move(cb).Run(0); }),
      mock_gpu_factories_.get(),
#if BUILDFLAG(IS_ANDROID)
      /*request_overlay_info_cb=*/base::DoNothing(),
#endif  // BUILDFLAG(IS_ANDROID)
      /*bypass_mojo_for_media=*/true);

  EXPECT_CALL(renderer_init_cb_,
              Run(HasStatusCode(PIPELINE_ERROR_INITIALIZATION_FAILED)));
  client->Initialize(media_resource_.get(), &renderer_client_,
                     renderer_init_cb_.Get());
  task_environment_.RunUntilIdle();
}

TEST_F(StarboardRendererClientTest,
       InitializeErrorWithoutRenderingModeRunsInitCb) {
  InitializeStarboardRendererClient(/*with_gpu_factories=*/true,
                                    /*bypass_mojo_for_media=*/false,
                                    /*mojo_initialize_result=*/false);

  EXPECT_CALL(renderer_init_cb_,
              Run(HasStatusCode(PIPELINE_ERROR_INITIALIZATION_FAILED)));
  starboard_renderer_client_->Initialize(
      media_resource_.get(), &renderer_client_, renderer_init_cb_.Get());
  task_environment_.RunUntilIdle();
}

TEST_F(StarboardRendererClientTest,
       InitializeSuccessWaitsForRenderingModeBeforeInitCb) {
  InitializeStarboardRendererClient();

  EXPECT_CALL(renderer_init_cb_, Run(_)).Times(0);
  starboard_renderer_client_->Initialize(
      media_resource_.get(), &renderer_client_, renderer_init_cb_.Get());
  task_environment_.RunUntilIdle();
  // The Initialize() reply has arrived, but the rendering mode hasn't.
  EXPECT_TRUE(::testing::Mock::VerifyAndClearExpectations(&renderer_init_cb_));

  EXPECT_CALL(renderer_init_cb_, Run(HasStatusCode(PIPELINE_OK)));
  starboard_renderer_client_->UpdateStarboardRenderingMode(
      StarboardRenderingMode::kPunchOut);
  task_environment_.RunUntilIdle();
  EXPECT_TRUE(::testing::Mock::VerifyAndClearExpectations(&renderer_init_cb_));
}

TEST_F(StarboardRendererClientTest,
       LateRenderingModeAfterInitializeErrorIsNoOp) {
  InitializeStarboardRendererClient(/*with_gpu_factories=*/true,
                                    /*bypass_mojo_for_media=*/false,
                                    /*mojo_initialize_result=*/false);

  EXPECT_CALL(renderer_init_cb_,
              Run(HasStatusCode(PIPELINE_ERROR_INITIALIZATION_FAILED)));
  starboard_renderer_client_->Initialize(
      media_resource_.get(), &renderer_client_, renderer_init_cb_.Get());
  task_environment_.RunUntilIdle();
  EXPECT_TRUE(::testing::Mock::VerifyAndClearExpectations(&renderer_init_cb_));

  EXPECT_CALL(renderer_init_cb_, Run(_)).Times(0);
  starboard_renderer_client_->UpdateStarboardRenderingMode(
      StarboardRenderingMode::kDecodeToTexture);
  task_environment_.RunUntilIdle();
}

#if BUILDFLAG(IS_IOS_TVOS)
TEST_F(StarboardRendererClientTest, UrlPlayerInitCbWaitsForMetadata) {
  InitializeStarboardRendererClient();

  EXPECT_CALL(renderer_init_cb_, Run(_)).Times(0);
  starboard_renderer_client_->Initialize(
      &url_player_demuxer_, &renderer_client_, renderer_init_cb_.Get());
  starboard_renderer_client_->UpdateStarboardRenderingMode(
      StarboardRenderingMode::kPunchOut);
  task_environment_.RunUntilIdle();
  // The Initialize() reply and the rendering mode have arrived, but the
  // metadata hasn't.
  EXPECT_TRUE(::testing::Mock::VerifyAndClearExpectations(&renderer_init_cb_));

  EXPECT_CALL(renderer_init_cb_, Run(HasStatusCode(PIPELINE_OK)));
  starboard_renderer_client_->OnUrlPlayerMetadata(base::Seconds(10),
                                                  gfx::Size(1920, 1080));
  task_environment_.RunUntilIdle();
  EXPECT_TRUE(::testing::Mock::VerifyAndClearExpectations(&renderer_init_cb_));
}

// The client sends Renderer Initialize() only after the InitializeWithUrl()
// reply, so the GPU side has the URL first. It sends no streams.
TEST_F(StarboardRendererClientTest, UrlPlayerWaitsForInitializeWithUrlReply) {
  mojo::PendingRemote<mojom::Renderer> renderer_remote;
  mojo::MakeSelfOwnedReceiver(
      std::make_unique<FakeMojomRenderer>(&fake_mojom_renderer_record_),
      renderer_remote.InitWithNewPipeAndPassReceiver());

  // Bound later, so the InitializeWithUrl() reply cannot arrive yet.
  mojo::PendingRemote<mojom::StarboardRendererExtension> extension_remote;
  auto extension_receiver = extension_remote.InitWithNewPipeAndPassReceiver();

  mojo::PendingRemote<media::mojom::StarboardRendererClientExtension>
      client_extension_remote;
  auto client_extension_receiver =
      client_extension_remote.InitWithNewPipeAndPassReceiver();
  auto mojo_renderer = std::make_unique<MojoRenderer>(
      task_environment_.GetMainThreadTaskRunner(),
      /*video_overlay_factory=*/nullptr,
      /*video_renderer_sink=*/nullptr, std::move(renderer_remote));
  auto client = std::make_unique<StarboardRendererClient>(
      task_environment_.GetMainThreadTaskRunner(), media_log_.Clone(),
      std::move(mojo_renderer), std::make_unique<VideoOverlayFactory>(),
      &mock_video_renderer_sink_, std::move(extension_remote),
      std::move(client_extension_receiver),
      base::BindRepeating([]() -> uint64_t { return 0; }),
      mock_gpu_factories_.get());

  EXPECT_CALL(renderer_init_cb_, Run(_)).Times(0);
  client->Initialize(&url_player_demuxer_, &renderer_client_,
                     renderer_init_cb_.Get());
  // Now only the InitializeWithUrl() reply is missing.
  client->UpdateStarboardRenderingMode(StarboardRenderingMode::kPunchOut);
  client->OnUrlPlayerMetadata(base::Seconds(10), gfx::Size(1920, 1080));
  task_environment_.RunUntilIdle();

  EXPECT_FALSE(fake_mojom_renderer_record_.last_stream_count.has_value())
      << "Renderer Initialize() was sent before the InitializeWithUrl() reply";
  EXPECT_TRUE(::testing::Mock::VerifyAndClearExpectations(&renderer_init_cb_));

  EXPECT_CALL(renderer_init_cb_, Run(HasStatusCode(PIPELINE_OK)));
  mojo::MakeSelfOwnedReceiver(std::make_unique<FakeStarboardRendererExtension>(
                                  &fake_mojom_renderer_record_),
                              std::move(extension_receiver));
  task_environment_.RunUntilIdle();
  EXPECT_EQ(fake_mojom_renderer_record_.last_stream_count,
            std::optional<size_t>(0));
}

// When InitializeWithUrl() replies false, init fails with an error and
// Renderer Initialize() is not sent.
TEST_F(StarboardRendererClientTest,
       UrlPlayerInitializeWithUrlFailureRunsInitCb) {
  fake_mojom_renderer_record_.initialize_with_url_result = false;
  InitializeStarboardRendererClient();

  EXPECT_CALL(renderer_init_cb_,
              Run(HasStatusCode(PIPELINE_ERROR_INITIALIZATION_FAILED)));
  starboard_renderer_client_->Initialize(
      &url_player_demuxer_, &renderer_client_, renderer_init_cb_.Get());
  task_environment_.RunUntilIdle();
  EXPECT_FALSE(fake_mojom_renderer_record_.last_stream_count.has_value());
}
#endif  // BUILDFLAG(IS_IOS_TVOS)

// When the app resumes from background conceal and a new native SbWindow is
// still being created asynchronously, StarboardRendererClient waits for the
// new window handle callback before forwarding it to StarboardRenderer.
TEST_F(StarboardRendererClientTest, GetSbWindowHandleWaitsForAsyncCallback) {
  mojo::PendingRemote<mojom::Renderer> renderer_remote;
  mojo::MakeSelfOwnedReceiver(
      std::make_unique<FakeMojomRenderer>(&fake_mojom_renderer_record_),
      renderer_remote.InitWithNewPipeAndPassReceiver());

  mojo::PendingRemote<mojom::StarboardRendererExtension>
      starboard_renderer_extensions_remote;
  mojo::MakeSelfOwnedReceiver(
      std::make_unique<FakeStarboardRendererExtension>(
          &fake_mojom_renderer_record_),
      starboard_renderer_extensions_remote.InitWithNewPipeAndPassReceiver());

  mojo::PendingRemote<media::mojom::StarboardRendererClientExtension>
      client_extension_remote;
  auto client_extension_receiver =
      client_extension_remote.InitWithNewPipeAndPassReceiver();
  auto mojo_renderer = std::make_unique<MojoRenderer>(
      task_environment_.GetMainThreadTaskRunner(),
      /*video_overlay_factory=*/nullptr,
      /*video_renderer_sink=*/nullptr, std::move(renderer_remote));
  auto overlay_factory = std::make_unique<VideoOverlayFactory>();

  SbWindowHandleReadyCallback pending_window_cb;
  auto client = std::make_unique<StarboardRendererClient>(
      task_environment_.GetMainThreadTaskRunner(), media_log_.Clone(),
      std::move(mojo_renderer), std::move(overlay_factory),
      &mock_video_renderer_sink_,
      std::move(starboard_renderer_extensions_remote),
      std::move(client_extension_receiver),
      base::BindRepeating(
          [](SbWindowHandleReadyCallback* out_cb,
             SbWindowHandleReadyCallback cb) { *out_cb = std::move(cb); },
          base::Unretained(&pending_window_cb)),
      /*gpu_factories=*/nullptr,
#if BUILDFLAG(IS_ANDROID)
      /*request_overlay_info_cb=*/base::DoNothing(),
#endif  // BUILDFLAG(IS_ANDROID)
      /*bypass_mojo_for_media=*/false);

  client->Initialize(media_resource_.get(), &renderer_client_,
                     base::DoNothing());
  task_environment_.RunUntilIdle();

  client->GetSbWindowHandle();
  task_environment_.RunUntilIdle();
  ASSERT_FALSE(pending_window_cb.is_null());
  EXPECT_FALSE(fake_mojom_renderer_record_.last_sb_window_handle.has_value());

  constexpr uint64_t kNewWindowHandle = 0x2222;
  std::move(pending_window_cb).Run(kNewWindowHandle);
  task_environment_.RunUntilIdle();
  EXPECT_EQ(fake_mojom_renderer_record_.last_sb_window_handle,
            std::make_optional(kNewWindowHandle));
}

// When rapid conceal/reveal transitions issue two overlapping GetSbWindowHandle
// requests over separate Mojo pipes and the newer reply arrives before the
// stale reply, StarboardRendererClient closes the superseded request with 0,
// forwards the newer handle, and drops the late stale reply so
// StarboardRenderer never receives a destroyed window handle last.
TEST_F(StarboardRendererClientTest,
       GetSbWindowHandleDiscardsOutOfOrderStaleReply) {
  mojo::PendingRemote<mojom::Renderer> renderer_remote;
  mojo::MakeSelfOwnedReceiver(
      std::make_unique<FakeMojomRenderer>(&fake_mojom_renderer_record_),
      renderer_remote.InitWithNewPipeAndPassReceiver());

  mojo::PendingRemote<mojom::StarboardRendererExtension>
      starboard_renderer_extensions_remote;
  mojo::MakeSelfOwnedReceiver(
      std::make_unique<FakeStarboardRendererExtension>(
          &fake_mojom_renderer_record_),
      starboard_renderer_extensions_remote.InitWithNewPipeAndPassReceiver());

  mojo::PendingRemote<media::mojom::StarboardRendererClientExtension>
      client_extension_remote;
  auto client_extension_receiver =
      client_extension_remote.InitWithNewPipeAndPassReceiver();
  auto mojo_renderer = std::make_unique<MojoRenderer>(
      task_environment_.GetMainThreadTaskRunner(),
      /*video_overlay_factory=*/nullptr,
      /*video_renderer_sink=*/nullptr, std::move(renderer_remote));
  auto overlay_factory = std::make_unique<VideoOverlayFactory>();

  std::vector<SbWindowHandleReadyCallback> pending_cbs;
  auto client = std::make_unique<StarboardRendererClient>(
      task_environment_.GetMainThreadTaskRunner(), media_log_.Clone(),
      std::move(mojo_renderer), std::move(overlay_factory),
      &mock_video_renderer_sink_,
      std::move(starboard_renderer_extensions_remote),
      std::move(client_extension_receiver),
      base::BindRepeating(
          [](std::vector<SbWindowHandleReadyCallback>* out_cbs,
             SbWindowHandleReadyCallback cb) {
            out_cbs->push_back(std::move(cb));
          },
          base::Unretained(&pending_cbs)),
      /*gpu_factories=*/nullptr,
#if BUILDFLAG(IS_ANDROID)
      /*request_overlay_info_cb=*/base::DoNothing(),
#endif  // BUILDFLAG(IS_ANDROID)
      /*bypass_mojo_for_media=*/false);

  client->Initialize(media_resource_.get(), &renderer_client_,
                     base::DoNothing());
  task_environment_.RunUntilIdle();

  // Issue two overlapping window-handle requests.
  client->GetSbWindowHandle();
  client->GetSbWindowHandle();
  task_environment_.RunUntilIdle();
  ASSERT_EQ(pending_cbs.size(), 2u);
  EXPECT_EQ(fake_mojom_renderer_record_.sb_window_handles,
            std::vector<uint64_t>({0u}));

  // Resolve the newer request first, then deliver the stale earlier reply.
  constexpr uint64_t kStaleWindowHandle = 0x1111;
  constexpr uint64_t kNewWindowHandle = 0x2222;
  std::move(pending_cbs[1]).Run(kNewWindowHandle);
  std::move(pending_cbs[0]).Run(kStaleWindowHandle);
  task_environment_.RunUntilIdle();

  EXPECT_EQ(fake_mojom_renderer_record_.sb_window_handles,
            std::vector<uint64_t>({0u, kNewWindowHandle}));
  EXPECT_EQ(fake_mojom_renderer_record_.last_sb_window_handle,
            std::make_optional(kNewWindowHandle));
}

}  // namespace

}  // namespace media
