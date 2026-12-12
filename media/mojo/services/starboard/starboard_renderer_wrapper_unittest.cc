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

#include "media/mojo/services/starboard/starboard_renderer_wrapper.h"

#include <memory>
#include <optional>
#include <vector>

#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/scoped_refptr.h"
#include "base/task/single_thread_task_runner.h"
#include "base/task/thread_pool.h"
#include "base/test/gmock_callback_support.h"
#include "base/test/mock_callback.h"
#include "base/test/task_environment.h"
#include "cobalt/media/service/video_geometry_setter_service.h"
#include "gpu/command_buffer/client/client_shared_image.h"
#include "media/base/media_util.h"
#include "media/base/mock_filters.h"
#include "media/base/starboard/experimental_features.h"
#include "media/base/test_helpers.h"
#include "media/base/video_frame.h"
#include "media/gpu/starboard/starboard_gpu_factory_impl.h"
#include "media/mojo/common/starboard/mojo_renderer_bypass_bridge.h"
#include "media/mojo/mojom/renderer.mojom.h"
#include "media/mojo/mojom/renderer_extensions.mojom.h"
#include "media/mojo/services/mojo_renderer_service.h"
#include "mojo/public/cpp/bindings/associated_receiver.h"
#include "starboard/decode_target.h"
#include "testing/gmock/include/gmock/gmock.h"
#include "testing/gtest/include/gtest/gtest.h"

using ::base::test::RunOnceCallback;
using ::testing::_;
using ::testing::InSequence;
using ::testing::Invoke;
using ::testing::NiceMock;
using ::testing::Return;
using ::testing::StrictMock;

namespace media {

namespace {

class MockStarboardRenderer : public StarboardRenderer {
 public:
  MockStarboardRenderer(
      const scoped_refptr<base::SequencedTaskRunner>& task_runner,
      std::unique_ptr<MediaLog> media_log,
      const base::UnguessableToken& overlay_plane_id,
      TimeDelta audio_write_duration_local,
      TimeDelta audio_write_duration_remote,
      const std::string& max_video_capabilities,
      const std::string& max_video_resolution,
      const StarboardRendererConfig::ExperimentalFeatures&
          experimental_features,
      const gfx::Size& viewport_size
#if BUILDFLAG(IS_ANDROID)
      ,
      const AndroidOverlayMojoFactoryCB android_overlay_factory_cb
#endif  // BUILDFLAG(IS_ANDROID)
      )
      : StarboardRenderer(task_runner,
                          std::move(media_log),
                          overlay_plane_id,
                          audio_write_duration_local,
                          audio_write_duration_remote,
                          max_video_capabilities,
                          max_video_resolution,
                          experimental_features,
                          viewport_size
#if BUILDFLAG(IS_ANDROID)
                          ,
                          android_overlay_factory_cb
#endif  // BUILDFLAG(IS_ANDROID)
        ) {
  }

  MockStarboardRenderer(const MockStarboardRenderer&) = delete;
  MockStarboardRenderer& operator=(const MockStarboardRenderer&) = delete;

  ~MockStarboardRenderer() = default;

  // Renderer implementation.
  void Initialize(MediaResource* media_resource,
                  RendererClient* client,
                  PipelineStatusCallback init_cb) override {
    OnInitialize(media_resource, client, init_cb);
  }
  MOCK_METHOD3(OnInitialize,
               void(MediaResource* media_resource,
                    RendererClient* client,
                    PipelineStatusCallback& init_cb));
  MOCK_METHOD1(SetLatencyHint, void(std::optional<TimeDelta>));
  MOCK_METHOD1(SetPreservesPitch, void(bool));
  MOCK_METHOD1(SetWasPlayedWithUserActivation, void(bool));
  void Flush(base::OnceClosure flush_cb) override { OnFlush(flush_cb); }
  MOCK_METHOD1(OnFlush, void(base::OnceClosure& flush_cb));
  MOCK_METHOD1(StartPlayingFrom, void(base::TimeDelta timestamp));
  MOCK_METHOD1(SetPlaybackRate, void(double playback_rate));
  MOCK_METHOD1(SetVolume, void(float volume));
  MOCK_METHOD0(GetMediaTime, base::TimeDelta());
  MOCK_METHOD0(HasAudio, bool());
  MOCK_METHOD0(HasVideo, bool());
  void SetCdm(CdmContext* cdm_context, CdmAttachedCB cdm_attached_cb) override {
    OnSetCdm(cdm_context, cdm_attached_cb);
  }
  MOCK_METHOD2(OnSetCdm,
               void(CdmContext* cdm_context, CdmAttachedCB& cdm_attached_cb));
  MOCK_METHOD2(OnSelectedVideoTrackChanged,
               void(std::vector<DemuxerStream*>, base::OnceClosure));
  MOCK_METHOD2(OnSelectedAudioTracksChanged,
               void(std::vector<DemuxerStream*>, base::OnceClosure));
  RendererType GetRendererType() override { return RendererType::kTest; }

  base::WeakPtr<MockStarboardRenderer> AsWeakPtr() {
    return weak_ptr_factory_.GetWeakPtr();
  }

 private:
  base::WeakPtrFactory<MockStarboardRenderer> weak_ptr_factory_{this};
};

class MockStarboardGpuFactory : public StarboardGpuFactory {
 public:
  MockStarboardGpuFactory() = default;

  MockStarboardGpuFactory(const MockStarboardGpuFactory&) = delete;
  MockStarboardGpuFactory& operator=(const MockStarboardGpuFactory&) = delete;

  ~MockStarboardGpuFactory() = default;

  void Initialize(base::UnguessableToken channel_token,
                  int32_t route_id,
                  base::OnceClosure callback) override {
    std::move(callback).Run();
  }

  void RunSbDecodeTargetFunctionOnGpu(
      SbDecodeTargetGlesContextRunnerTarget target_function,
      void* target_function_context,
      scoped_refptr<GlesClosureRun> run) override {
    run->outcome = GlesClosureRun::Outcome::kRan;
    run->done.Signal();
  }

  void RunCallbackOnGpu(base::OnceCallback<void()> callback,
                        base::WaitableEvent* done_event) override {
    done_event->Signal();
  }

  void PostCallbackToGpu(base::OnceCallback<void()> callback) override {}

  void CreateImageOnGpu(const gfx::Size& coded_size,
                        const gfx::ColorSpace& color_space,
                        viz::SharedImageFormat format,
                        scoped_refptr<gpu::ClientSharedImage>& shared_image,
                        const std::vector<uint32_t>& texture_service_ids,
                        const std::vector<uint32_t>& texture_targets,
                        uint64_t decode_target,
#if BUILDFLAG(IS_ANDROID)
                        scoped_refptr<gpu::RefCountedLock> drdc_lock,
#endif  // BUILDFLAG(IS_ANDROID)
                        base::WaitableEvent* done_event) override {
    done_event->Signal();
  }

 private:
  void OnWillDestroyStub(bool have_context) override {}
};

class StarboardRendererWrapperTest : public testing::Test {
 protected:
  using RendererExtension = mojom::StarboardRendererExtension;
  using ClientExtension = mojom::StarboardRendererClientExtension;

  explicit StarboardRendererWrapperTest(
      base::test::TaskEnvironment::TimeSource time_source =
          base::test::TaskEnvironment::TimeSource::SYSTEM_TIME)
      : task_environment_(time_source),
        mock_renderer_(std::make_unique<StrictMock<MockStarboardRenderer>>(
            task_environment_.GetMainThreadTaskRunner(),
            std::make_unique<NullMediaLog>(),
            base::UnguessableToken::Create(),
            base::Seconds(1),
            base::Seconds(1),
            std::string(),
            std::string(),
            StarboardRendererConfig::ExperimentalFeatures{},
            gfx::Size()
#if BUILDFLAG(IS_ANDROID)
                ,
            AndroidOverlayMojoFactoryCB()
#endif  // BUILDFLAG(IS_ANDROID)
                )),
        mock_gpu_factory_(dedicated_task_runner) {
    // Setup MockStarboardGpuFactory as StarboardGpuFactory so
    // it can overwrite |gpu_factory_| in StarboardRendererWrapper
    // via SetGpuFactoryForTesting().
    gpu_factory_ = std::move(mock_gpu_factory_);
    CreateWrapper(StarboardRendererConfig::ExperimentalFeatures{});

    EXPECT_CALL(media_resource_, GetAllStreams())
        .WillRepeatedly(
            Invoke(this, &StarboardRendererWrapperTest::GetAllStreams));
  }

  ~StarboardRendererWrapperTest() override {
    renderer_wrapper_.reset();
    mock_renderer_.reset();
  }

  void CreateWrapper(
      const StarboardRendererConfig::ExperimentalFeatures& features) {
    renderer_wrapper_.reset();
    media_log_.reset();
    renderer_extension_.reset();
    client_extension_.reset();
    auto media_log_remote = media_log_.InitWithNewPipeAndPassRemote();
    auto renderer_extension_receiver =
        renderer_extension_.BindNewPipeAndPassReceiver();
    auto client_extension_remote =
        client_extension_.InitWithNewPipeAndPassRemote();
    const base::UnguessableToken overlay_plane_id =
        base::UnguessableToken::Create();
    const std::string max_video_capabilities;
    const std::string max_video_resolution;
    const gfx::Size viewport_size;
    StarboardRendererTraits traits(
        task_environment_.GetMainThreadTaskRunner(),
        task_environment_.GetMainThreadTaskRunner(),
        std::move(media_log_remote), &video_geometry_setter_service_,
        overlay_plane_id, base::Seconds(1), base::Seconds(1),
        max_video_capabilities, max_video_resolution, features, viewport_size,
        std::move(renderer_extension_receiver),
        std::move(client_extension_remote), base::NullCallback());
    renderer_wrapper_ =
        std::make_unique<StarboardRendererWrapper>(std::move(traits)
#if BUILDFLAG(IS_ANDROID)
                                                       ,
                                                   /*ref_counted_lock=*/nullptr
#endif  // BUILDFLAG(IS_ANDROID)
        );
    renderer_wrapper_->SetRendererForTesting(mock_renderer_.get());
    renderer_wrapper_->SetGpuFactoryForTesting(&gpu_factory_);
  }

  void AddStream(DemuxerStream::Type type, bool encrypted) {
    streams_.push_back(CreateMockDemuxerStream(type, encrypted));
  }

  std::vector<raw_ptr<DemuxerStream>> GetAllStreams() {
    std::vector<raw_ptr<DemuxerStream>> streams;
    for (auto& stream : streams_) {
      streams.push_back(stream.get());
    }
    return streams;
  }

  base::test::TaskEnvironment task_environment_;
  scoped_refptr<base::SequencedTaskRunner> dedicated_task_runner =
      base::ThreadPool::CreateSingleThreadTaskRunner(
          /*traits=*/{},
          base::SingleThreadTaskRunnerThreadMode::DEDICATED);
  cobalt::media::VideoGeometrySetterService video_geometry_setter_service_;
  std::unique_ptr<StrictMock<MockStarboardRenderer>> mock_renderer_;
  base::SequenceBound<StrictMock<MockStarboardGpuFactory>> mock_gpu_factory_;
  base::SequenceBound<StarboardGpuFactory> gpu_factory_;
  std::unique_ptr<StarboardRendererWrapper> renderer_wrapper_;
  NiceMock<MockMediaResource> media_resource_;
  NiceMock<MockRendererClient> renderer_client_;
  base::MockOnceCallback<void(PipelineStatus)> renderer_init_cb_;
  std::vector<std::unique_ptr<StrictMock<MockDemuxerStream>>> streams_;

  mojo::PendingReceiver<mojom::MediaLog> media_log_;
  mojo::Remote<mojom::StarboardRendererExtension> renderer_extension_;
  mojo::PendingReceiver<mojom::StarboardRendererClientExtension>
      client_extension_;
};

TEST_F(StarboardRendererWrapperTest, InitializeWithoutGpuChannelToken) {
  AddStream(DemuxerStream::AUDIO, false);
  AddStream(DemuxerStream::VIDEO, false);

  EXPECT_CALL(*mock_renderer_, OnInitialize(_, _, _))
      .WillOnce(RunOnceCallback<2>(PIPELINE_OK));
  EXPECT_CALL(renderer_init_cb_, Run(HasStatusCode(PIPELINE_OK)));
  renderer_wrapper_->Initialize(&media_resource_, &renderer_client_,
                                renderer_init_cb_.Get());

  task_environment_.RunUntilIdle();
}

TEST_F(StarboardRendererWrapperTest, InitializeWithGpuChannelToken) {
  AddStream(DemuxerStream::AUDIO, false);
  AddStream(DemuxerStream::VIDEO, false);

  auto command_buffer_id = mojom::CommandBufferId::New();
  command_buffer_id->channel_token = base::UnguessableToken::Create();
  command_buffer_id->route_id = 0;
  renderer_wrapper_->OnGpuChannelTokenReady(std::move(command_buffer_id));

  EXPECT_CALL(*mock_renderer_, OnInitialize(_, _, _))
      .WillOnce(RunOnceCallback<2>(PIPELINE_OK));
  EXPECT_CALL(renderer_init_cb_, Run(HasStatusCode(PIPELINE_OK)));
  renderer_wrapper_->Initialize(&media_resource_, &renderer_client_,
                                renderer_init_cb_.Get());

  task_environment_.RunUntilIdle();
}

TEST_F(StarboardRendererWrapperTest, InitializeWithBypassBridge) {
  auto bypass_bridge = base::MakeRefCounted<MojoRendererBypassBridge>(
      task_environment_.GetMainThreadTaskRunner(), base::DoNothing(),
      base::DoNothing());
  AddStream(DemuxerStream::AUDIO, false);
  AddStream(DemuxerStream::VIDEO, false);
  AudioDecoderConfig audio_config = streams_[0]->audio_decoder_config();
  audio_config.set_mime_type("audio/mp4");
  streams_[0]->set_audio_decoder_config(audio_config);

  VideoDecoderConfig video_config = streams_[1]->video_decoder_config();
  video_config.set_mime_type("video/mp4");
  streams_[1]->set_video_decoder_config(video_config);
  bypass_bridge->SetStreams(streams_[0].get(), streams_[1].get());
  uint32_t bridge_id = 12345;
  BypassBridgeRegistry::Register(bridge_id, bypass_bridge);
  base::ScopedClosureRunner unregister_runner(
      base::BindOnce(&BypassBridgeRegistry::Unregister, bridge_id));

  base::MockOnceCallback<void(bool)> bypass_init_cb;
  EXPECT_CALL(bypass_init_cb, Run(true));
  renderer_wrapper_->InitializeWithBypassBridge(bridge_id,
                                                bypass_init_cb.Get());

  EXPECT_CALL(*mock_renderer_, OnInitialize(_, _, _))
      .WillOnce(RunOnceCallback<2>(PIPELINE_OK));
  EXPECT_CALL(renderer_init_cb_, Run(HasStatusCode(PIPELINE_OK)));
  renderer_wrapper_->Initialize(&media_resource_, &renderer_client_,
                                renderer_init_cb_.Get());

  task_environment_.RunUntilIdle();
}

TEST_F(StarboardRendererWrapperTest,
       InitializeWithBypassBridge_NoValidStreams) {
  auto bypass_bridge = base::MakeRefCounted<MojoRendererBypassBridge>(
      task_environment_.GetMainThreadTaskRunner(), base::DoNothing(),
      base::DoNothing());
  uint32_t bridge_id = 12345;
  BypassBridgeRegistry::Register(bridge_id, bypass_bridge);
  base::ScopedClosureRunner unregister_runner(
      base::BindOnce(&BypassBridgeRegistry::Unregister, bridge_id));

  base::MockOnceCallback<void(bool)> bypass_init_cb;
  EXPECT_CALL(bypass_init_cb, Run(false));
  renderer_wrapper_->InitializeWithBypassBridge(bridge_id,
                                                bypass_init_cb.Get());
}

TEST_F(StarboardRendererWrapperTest, Flush) {
  base::MockOnceClosure closure;
  EXPECT_CALL(*mock_renderer_, OnFlush(_)).WillOnce(RunOnceCallback<0>());
  EXPECT_CALL(closure, Run());
  renderer_wrapper_->Flush(closure.Get());
  task_environment_.RunUntilIdle();
}

TEST_F(StarboardRendererWrapperTest, StartPlayingFrom) {
  const base::TimeDelta kStartTime = base::Seconds(5);
  EXPECT_CALL(*mock_renderer_, StartPlayingFrom(kStartTime));
  renderer_wrapper_->StartPlayingFrom(kStartTime);
  task_environment_.RunUntilIdle();
}

TEST_F(StarboardRendererWrapperTest, SetPlaybackRate) {
  const double kPlaybackRate = 2.5;
  EXPECT_CALL(*mock_renderer_, SetPlaybackRate(kPlaybackRate));
  renderer_wrapper_->SetPlaybackRate(kPlaybackRate);
  task_environment_.RunUntilIdle();
}

TEST_F(StarboardRendererWrapperTest, SetVolume) {
  const float kVolume = 0.75f;
  EXPECT_CALL(*mock_renderer_, SetVolume(kVolume));
  renderer_wrapper_->SetVolume(kVolume);
  task_environment_.RunUntilIdle();
}

TEST_F(StarboardRendererWrapperTest, GetMediaTime) {
  const base::TimeDelta kExpectedTime = base::Seconds(42);
  EXPECT_CALL(*mock_renderer_, GetMediaTime()).WillOnce(Return(kExpectedTime));
  EXPECT_EQ(renderer_wrapper_->GetMediaTime(), kExpectedTime);
  task_environment_.RunUntilIdle();
}

TEST_F(StarboardRendererWrapperTest, SetCdm) {
  base::MockCallback<Renderer::CdmAttachedCB> cdm_attached_cb;
  EXPECT_CALL(*mock_renderer_, OnSetCdm(/*cdm_context=*/nullptr, _))
      .WillOnce(RunOnceCallback<1>(true));
  EXPECT_CALL(cdm_attached_cb, Run(true));
  renderer_wrapper_->SetCdm(/*cdm_context=*/nullptr, cdm_attached_cb.Get());
  task_environment_.RunUntilIdle();
}

TEST_F(StarboardRendererWrapperTest, GetCurrentVideoFrame) {
  base::MockCallback<StarboardRendererWrapper::GetCurrentVideoFrameCallback>
      callback;
  EXPECT_CALL(callback, Run(testing::IsNull()));
  renderer_wrapper_->GetCurrentVideoFrame(callback.Get());
  task_environment_.RunUntilIdle();
}

TEST_F(StarboardRendererWrapperTest, DecodeToTextureFrameIsClearWithoutCdm) {
  const gfx::Size kSize(320, 240);
  gpu::SharedImageMetadata metadata;
  metadata.format = viz::SinglePlaneFormat::kRGBA_8888;
  metadata.size = kSize;
  metadata.color_space = gfx::ColorSpace::CreateSRGB();
  metadata.surface_origin = kTopLeft_GrSurfaceOrigin;
  metadata.alpha_type = kOpaque_SkAlphaType;
  metadata.usage = gpu::SharedImageUsageSet();
  scoped_refptr<VideoFrame> frame =
      renderer_wrapper_->CreateVideoFrameForTesting(
          PIXEL_FORMAT_ABGR, kSize, gfx::Rect(kSize), kSize,
          gpu::ClientSharedImage::CreateForTesting(metadata));
  ASSERT_TRUE(frame);
  EXPECT_FALSE(frame->metadata().protected_video);
  EXPECT_FALSE(frame->metadata().hw_protected);
}

TEST_F(StarboardRendererWrapperTest, DecodeToTextureFrameIsProtectedWithCdm) {
  MockCdmContext cdm_context;
  base::MockCallback<Renderer::CdmAttachedCB> cdm_attached_cb;
  EXPECT_CALL(*mock_renderer_, OnSetCdm(&cdm_context, _))
      .WillOnce(RunOnceCallback<1>(true));
  EXPECT_CALL(cdm_attached_cb, Run(true));
  renderer_wrapper_->SetCdm(&cdm_context, cdm_attached_cb.Get());

  const gfx::Size kSize(320, 240);
  gpu::SharedImageMetadata metadata;
  metadata.format = viz::SinglePlaneFormat::kRGBA_8888;
  metadata.size = kSize;
  metadata.color_space = gfx::ColorSpace::CreateSRGB();
  metadata.surface_origin = kTopLeft_GrSurfaceOrigin;
  metadata.alpha_type = kOpaque_SkAlphaType;
  metadata.usage = gpu::SharedImageUsageSet();
  scoped_refptr<VideoFrame> frame =
      renderer_wrapper_->CreateVideoFrameForTesting(
          PIXEL_FORMAT_ABGR, kSize, gfx::Rect(kSize), kSize,
          gpu::ClientSharedImage::CreateForTesting(metadata));
  ASSERT_TRUE(frame);
  // Decode-to-texture frames are GPU-readable, so they are software protected
  // only.
  EXPECT_TRUE(frame->metadata().protected_video);
  EXPECT_FALSE(frame->metadata().hw_protected);
}

TEST_F(StarboardRendererWrapperTest, ProxyDemuxerStreamDelegation) {
  auto bypass_bridge = base::MakeRefCounted<MojoRendererBypassBridge>(
      task_environment_.GetMainThreadTaskRunner(), base::DoNothing(),
      base::DoNothing());
  AddStream(DemuxerStream::AUDIO, false);
  AddStream(DemuxerStream::VIDEO, false);
  AudioDecoderConfig audio_config = streams_[0]->audio_decoder_config();
  audio_config.set_mime_type("audio/mp4");
  streams_[0]->set_audio_decoder_config(audio_config);

  VideoDecoderConfig video_config = streams_[1]->video_decoder_config();
  video_config.set_mime_type("video/mp4");
  streams_[1]->set_video_decoder_config(video_config);
  bypass_bridge->SetStreams(streams_[0].get(), streams_[1].get());

  uint32_t bridge_id = 12345;
  BypassBridgeRegistry::Register(bridge_id, bypass_bridge);
  base::ScopedClosureRunner unregister_runner(
      base::BindOnce(&BypassBridgeRegistry::Unregister, bridge_id));

  base::MockOnceCallback<void(bool)> bypass_init_cb;
  EXPECT_CALL(bypass_init_cb, Run(true));
  renderer_wrapper_->InitializeWithBypassBridge(bridge_id,
                                                bypass_init_cb.Get());

  MediaResource* captured_media_resource = nullptr;
  EXPECT_CALL(*mock_renderer_, OnInitialize(_, _, _))
      .WillOnce([&captured_media_resource](MediaResource* media_resource,
                                           RendererClient* client,
                                           PipelineStatusCallback& init_cb) {
        captured_media_resource = media_resource;
        std::move(init_cb).Run(PIPELINE_OK);
      });
  EXPECT_CALL(renderer_init_cb_, Run(HasStatusCode(PIPELINE_OK)));
  renderer_wrapper_->Initialize(&media_resource_, &renderer_client_,
                                renderer_init_cb_.Get());
  task_environment_.RunUntilIdle();

  ASSERT_NE(captured_media_resource, nullptr);

  // Verify delegation of EnableBitstreamConverter() through proxy streams.
  EXPECT_CALL(*streams_[0], EnableBitstreamConverter());
  EXPECT_CALL(*streams_[1], EnableBitstreamConverter());

  auto proxy_streams = captured_media_resource->GetAllStreams();
  ASSERT_EQ(proxy_streams.size(), 2u);
  EXPECT_EQ(proxy_streams[0]->audio_decoder_config().mime_type(), "audio/mp4");
  EXPECT_EQ(proxy_streams[1]->video_decoder_config().mime_type(), "video/mp4");
  proxy_streams[0]->EnableBitstreamConverter();
  proxy_streams[1]->EnableBitstreamConverter();
}

TEST_F(StarboardRendererWrapperTest, TimerLifecycle) {
  auto bypass_bridge = base::MakeRefCounted<MojoRendererBypassBridge>(
      task_environment_.GetMainThreadTaskRunner(), base::DoNothing(),
      base::DoNothing());
  AddStream(DemuxerStream::AUDIO, false);
  AddStream(DemuxerStream::VIDEO, false);
  AudioDecoderConfig audio_config = streams_[0]->audio_decoder_config();
  audio_config.set_mime_type("audio/mp4");
  streams_[0]->set_audio_decoder_config(audio_config);

  VideoDecoderConfig video_config = streams_[1]->video_decoder_config();
  video_config.set_mime_type("video/mp4");
  streams_[1]->set_video_decoder_config(video_config);
  bypass_bridge->SetStreams(streams_[0].get(), streams_[1].get());

  uint32_t bridge_id = 12345;
  BypassBridgeRegistry::Register(bridge_id, bypass_bridge);
  base::ScopedClosureRunner unregister_runner(
      base::BindOnce(&BypassBridgeRegistry::Unregister, bridge_id));

  base::MockOnceCallback<void(bool)> bypass_init_cb;
  EXPECT_CALL(bypass_init_cb, Run(true));
  renderer_wrapper_->InitializeWithBypassBridge(bridge_id,
                                                bypass_init_cb.Get());

  EXPECT_CALL(*mock_renderer_, OnInitialize(_, _, _))
      .WillOnce(RunOnceCallback<2>(PIPELINE_OK));
  EXPECT_CALL(renderer_init_cb_, Run(HasStatusCode(PIPELINE_OK)));
  renderer_wrapper_->Initialize(&media_resource_, &renderer_client_,
                                renderer_init_cb_.Get());
  task_environment_.RunUntilIdle();

  // Start playing (sets playback_rate > 0 when SetPlaybackRate(1.0) is called).
  EXPECT_CALL(*mock_renderer_, GetMediaTime())
      .WillRepeatedly(Return(base::Seconds(0)));
  EXPECT_CALL(*mock_renderer_, SetPlaybackRate(1.0));
  renderer_wrapper_->SetPlaybackRate(1.0);
  EXPECT_CALL(*mock_renderer_, StartPlayingFrom(base::Seconds(0)));
  renderer_wrapper_->StartPlayingFrom(base::Seconds(0));

  // Pause playback (playback_rate == 0).
  EXPECT_CALL(*mock_renderer_, SetPlaybackRate(0.0));
  renderer_wrapper_->SetPlaybackRate(0.0);

  // Resume and Flush.
  EXPECT_CALL(*mock_renderer_, SetPlaybackRate(1.0));
  renderer_wrapper_->SetPlaybackRate(1.0);
  base::MockOnceClosure flush_cb;
  EXPECT_CALL(*mock_renderer_, OnFlush(_)).WillOnce(RunOnceCallback<0>());
  EXPECT_CALL(flush_cb, Run());
  renderer_wrapper_->Flush(flush_cb.Get());
  task_environment_.RunUntilIdle();
}

#if BUILDFLAG(IS_IOS_TVOS)
// InitializeWithUrl() replies false for an empty URL, so the client fails init
// instead of starting the URL player without a URL.
TEST_F(StarboardRendererWrapperTest, InitializeWithEmptyUrlRepliesFalse) {
  base::MockOnceCallback<void(bool)> url_init_cb;
  EXPECT_CALL(url_init_cb, Run(false));
  renderer_wrapper_->InitializeWithUrl(std::string(), url_init_cb.Get());
}
#endif  // BUILDFLAG(IS_IOS_TVOS)

class StarboardRendererWrapperMockTimeTest
    : public StarboardRendererWrapperTest {
 protected:
  StarboardRendererWrapperMockTimeTest()
      : StarboardRendererWrapperTest(
            base::test::TaskEnvironment::TimeSource::MOCK_TIME) {}

  void TearDown() override {
    renderer_wrapper_.reset();
    task_environment_.RunUntilIdle();
  }

  RendererClient* InitializeWithBypassAndTimeCallback(
      MojoRendererBypassBridge::TimeUpdateCB time_update_cb,
      uint32_t bridge_id = 12345) {
    auto bypass_bridge = base::MakeRefCounted<MojoRendererBypassBridge>(
        task_environment_.GetMainThreadTaskRunner(), std::move(time_update_cb),
        base::DoNothing());
    AddStream(DemuxerStream::AUDIO, false);
    AddStream(DemuxerStream::VIDEO, false);
    AudioDecoderConfig audio_config = streams_[0]->audio_decoder_config();
    audio_config.set_mime_type("audio/mp4");
    streams_[0]->set_audio_decoder_config(audio_config);

    VideoDecoderConfig video_config = streams_[1]->video_decoder_config();
    video_config.set_mime_type("video/mp4");
    streams_[1]->set_video_decoder_config(video_config);
    bypass_bridge->SetStreams(streams_[0].get(), streams_[1].get());

    BypassBridgeRegistry::Register(bridge_id, bypass_bridge);
    base::ScopedClosureRunner unregister_runner(
        base::BindOnce(&BypassBridgeRegistry::Unregister, bridge_id));

    base::MockOnceCallback<void(bool)> bypass_init_cb;
    EXPECT_CALL(bypass_init_cb, Run(true));
    renderer_wrapper_->InitializeWithBypassBridge(bridge_id,
                                                  bypass_init_cb.Get());

    RendererClient* captured_client = nullptr;
    EXPECT_CALL(*mock_renderer_, OnInitialize(_, _, _))
        .WillOnce([&captured_client](MediaResource* media_resource,
                                     RendererClient* client,
                                     PipelineStatusCallback& init_cb) {
          captured_client = client;
          std::move(init_cb).Run(PIPELINE_OK);
        });
    EXPECT_CALL(renderer_init_cb_, Run(HasStatusCode(PIPELINE_OK)));
    renderer_wrapper_->Initialize(&media_resource_, &renderer_client_,
                                  renderer_init_cb_.Get());
    task_environment_.RunUntilIdle();
    return captured_client;
  }
};

TEST_F(StarboardRendererWrapperMockTimeTest,
       BypassTimeUpdate_SkipsUnchangedMediaTimeDuringPrerollAndStall) {
  StrictMock<base::MockCallback<MojoRendererBypassBridge::TimeUpdateCB>>
      time_update_cb;
  InitializeWithBypassAndTimeCallback(time_update_cb.Get());

  base::TimeDelta current_media_time = base::Seconds(0);
  EXPECT_CALL(*mock_renderer_, GetMediaTime())
      .WillRepeatedly([&current_media_time]() { return current_media_time; });

  // SetPlaybackRate() before StartPlayingFrom() must not start polling.
  EXPECT_CALL(*mock_renderer_, SetPlaybackRate(1.0));
  renderer_wrapper_->SetPlaybackRate(1.0);
  task_environment_.FastForwardBy(base::Milliseconds(500));

  // StartPlayingFrom() forces one update with no 250 ms allowance.
  EXPECT_CALL(*mock_renderer_, StartPlayingFrom(base::Seconds(0)));
  EXPECT_CALL(time_update_cb, Run(base::Seconds(0), base::Seconds(0), _));
  renderer_wrapper_->StartPlayingFrom(base::Seconds(0));
  task_environment_.RunUntilIdle();
  testing::Mock::VerifyAndClearExpectations(&time_update_cb);

  // While prerolling (media_time stays at 0), periodic ticks must not post.
  task_environment_.FastForwardBy(base::Milliseconds(500));
  testing::Mock::VerifyAndClearExpectations(&time_update_cb);

  // Once media_time advances, the next tick posts with 2 * 125 ms allowance.
  current_media_time = base::Milliseconds(100);
  EXPECT_CALL(time_update_cb,
              Run(base::Milliseconds(100), base::Milliseconds(350), _));
  task_environment_.FastForwardBy(base::Milliseconds(125));
  testing::Mock::VerifyAndClearExpectations(&time_update_cb);

  // During a mid-playback stall (media_time unchanged), ticks must not post.
  task_environment_.FastForwardBy(base::Milliseconds(500));
  testing::Mock::VerifyAndClearExpectations(&time_update_cb);

  renderer_wrapper_.reset();
  task_environment_.RunUntilIdle();
}

TEST_F(StarboardRendererWrapperMockTimeTest,
       BypassTimeUpdate_PausedOmitsAllowanceAndResumeRestoresIt) {
  StrictMock<base::MockCallback<MojoRendererBypassBridge::TimeUpdateCB>>
      time_update_cb;
  InitializeWithBypassAndTimeCallback(time_update_cb.Get());

  base::TimeDelta current_media_time = base::Seconds(0);
  EXPECT_CALL(*mock_renderer_, GetMediaTime())
      .WillRepeatedly([&current_media_time]() { return current_media_time; });

  EXPECT_CALL(*mock_renderer_, StartPlayingFrom(base::Seconds(0)));
  EXPECT_CALL(time_update_cb, Run(base::Seconds(0), base::Seconds(0), _));
  renderer_wrapper_->StartPlayingFrom(base::Seconds(0));
  EXPECT_CALL(*mock_renderer_, SetPlaybackRate(1.0));
  renderer_wrapper_->SetPlaybackRate(1.0);
  task_environment_.RunUntilIdle();
  testing::Mock::VerifyAndClearExpectations(&time_update_cb);

  current_media_time = base::Seconds(1);
  EXPECT_CALL(time_update_cb,
              Run(base::Seconds(1), base::Milliseconds(1250), _));
  task_environment_.FastForwardBy(base::Milliseconds(125));
  testing::Mock::VerifyAndClearExpectations(&time_update_cb);

  // Pause: if media_time advances slightly while draining, update has no slop.
  EXPECT_CALL(*mock_renderer_, SetPlaybackRate(0.0));
  renderer_wrapper_->SetPlaybackRate(0.0);
  current_media_time = base::Milliseconds(1050);
  EXPECT_CALL(time_update_cb,
              Run(base::Milliseconds(1050), base::Milliseconds(1050), _));
  task_environment_.FastForwardBy(base::Milliseconds(125));
  testing::Mock::VerifyAndClearExpectations(&time_update_cb);

  // No further updates while paused and stationary.
  task_environment_.FastForwardBy(base::Milliseconds(375));
  testing::Mock::VerifyAndClearExpectations(&time_update_cb);

  // Resume: no update until media_time actually advances again.
  EXPECT_CALL(*mock_renderer_, SetPlaybackRate(1.0));
  renderer_wrapper_->SetPlaybackRate(1.0);
  task_environment_.FastForwardBy(base::Milliseconds(250));
  testing::Mock::VerifyAndClearExpectations(&time_update_cb);

  current_media_time = base::Milliseconds(1100);
  EXPECT_CALL(time_update_cb,
              Run(base::Milliseconds(1100), base::Milliseconds(1350), _));
  task_environment_.FastForwardBy(base::Milliseconds(125));
  testing::Mock::VerifyAndClearExpectations(&time_update_cb);

  renderer_wrapper_.reset();
  task_environment_.RunUntilIdle();
}

TEST_F(StarboardRendererWrapperMockTimeTest,
       BypassTimeUpdate_FlushAndSeekResetPollingAndOmitAllowance) {
  StrictMock<base::MockCallback<MojoRendererBypassBridge::TimeUpdateCB>>
      time_update_cb;
  InitializeWithBypassAndTimeCallback(time_update_cb.Get());

  base::TimeDelta current_media_time = base::Seconds(0);
  EXPECT_CALL(*mock_renderer_, GetMediaTime())
      .WillRepeatedly([&current_media_time]() { return current_media_time; });

  EXPECT_CALL(*mock_renderer_, StartPlayingFrom(base::Seconds(0)));
  EXPECT_CALL(time_update_cb, Run(base::Seconds(0), base::Seconds(0), _));
  renderer_wrapper_->StartPlayingFrom(base::Seconds(0));
  EXPECT_CALL(*mock_renderer_, SetPlaybackRate(1.0));
  renderer_wrapper_->SetPlaybackRate(1.0);
  task_environment_.RunUntilIdle();
  testing::Mock::VerifyAndClearExpectations(&time_update_cb);

  current_media_time = base::Seconds(2);
  EXPECT_CALL(time_update_cb,
              Run(base::Seconds(2), base::Milliseconds(2250), _));
  task_environment_.FastForwardBy(base::Milliseconds(125));
  testing::Mock::VerifyAndClearExpectations(&time_update_cb);

  // Flush stops the timer and posts one final no-slop update if time moved.
  current_media_time = base::Milliseconds(2050);
  base::MockOnceClosure flush_cb;
  EXPECT_CALL(*mock_renderer_, OnFlush(_)).WillOnce(RunOnceCallback<0>());
  EXPECT_CALL(flush_cb, Run());
  EXPECT_CALL(time_update_cb,
              Run(base::Milliseconds(2050), base::Milliseconds(2050), _));
  renderer_wrapper_->Flush(flush_cb.Get());
  task_environment_.RunUntilIdle();
  testing::Mock::VerifyAndClearExpectations(&time_update_cb);

  // Timer remains stopped after Flush even if GetMediaTime() changes.
  current_media_time = base::Seconds(3);
  task_environment_.FastForwardBy(base::Milliseconds(500));
  testing::Mock::VerifyAndClearExpectations(&time_update_cb);

  // Post-seek StartPlayingFrom posts (seek_time, seek_time) and skips ticks
  // until the renderer advances past seek_time.
  current_media_time = base::Seconds(10);
  EXPECT_CALL(*mock_renderer_, StartPlayingFrom(base::Seconds(10)));
  EXPECT_CALL(time_update_cb, Run(base::Seconds(10), base::Seconds(10), _));
  renderer_wrapper_->StartPlayingFrom(base::Seconds(10));
  task_environment_.RunUntilIdle();
  testing::Mock::VerifyAndClearExpectations(&time_update_cb);

  task_environment_.FastForwardBy(base::Milliseconds(500));
  testing::Mock::VerifyAndClearExpectations(&time_update_cb);

  renderer_wrapper_.reset();
  task_environment_.RunUntilIdle();
}

TEST_F(StarboardRendererWrapperMockTimeTest,
       BypassTimeUpdate_StopsOnEndedAndOnError) {
  StrictMock<base::MockCallback<MojoRendererBypassBridge::TimeUpdateCB>>
      time_update_cb;
  RendererClient* captured_client =
      InitializeWithBypassAndTimeCallback(time_update_cb.Get());
  ASSERT_NE(captured_client, nullptr);

  base::TimeDelta current_media_time = base::Seconds(0);
  EXPECT_CALL(*mock_renderer_, GetMediaTime())
      .WillRepeatedly([&current_media_time]() { return current_media_time; });

  EXPECT_CALL(*mock_renderer_, StartPlayingFrom(base::Seconds(0)));
  EXPECT_CALL(time_update_cb, Run(base::Seconds(0), base::Seconds(0), _));
  renderer_wrapper_->StartPlayingFrom(base::Seconds(0));
  EXPECT_CALL(*mock_renderer_, SetPlaybackRate(1.0));
  renderer_wrapper_->SetPlaybackRate(1.0);
  task_environment_.RunUntilIdle();
  testing::Mock::VerifyAndClearExpectations(&time_update_cb);

  current_media_time = base::Seconds(5);
  EXPECT_CALL(time_update_cb,
              Run(base::Seconds(5), base::Milliseconds(5250), _));
  task_environment_.FastForwardBy(base::Milliseconds(125));
  testing::Mock::VerifyAndClearExpectations(&time_update_cb);

  // OnEnded stops periodic polling and posts one final no-slop update.
  current_media_time = base::Milliseconds(5100);
  EXPECT_CALL(renderer_client_, OnEnded());
  EXPECT_CALL(time_update_cb,
              Run(base::Milliseconds(5100), base::Milliseconds(5100), _));
  captured_client->OnEnded();
  task_environment_.RunUntilIdle();
  testing::Mock::VerifyAndClearExpectations(&time_update_cb);

  current_media_time = base::Seconds(6);
  task_environment_.FastForwardBy(base::Milliseconds(500));
  testing::Mock::VerifyAndClearExpectations(&time_update_cb);

  // Restart and verify OnError stops periodic polling as well.
  current_media_time = base::Seconds(0);
  EXPECT_CALL(*mock_renderer_, StartPlayingFrom(base::Seconds(0)));
  EXPECT_CALL(time_update_cb, Run(base::Seconds(0), base::Seconds(0), _));
  renderer_wrapper_->StartPlayingFrom(base::Seconds(0));
  task_environment_.RunUntilIdle();
  testing::Mock::VerifyAndClearExpectations(&time_update_cb);

  current_media_time = base::Seconds(1);
  EXPECT_CALL(time_update_cb,
              Run(base::Seconds(1), base::Milliseconds(1250), _));
  task_environment_.FastForwardBy(base::Milliseconds(125));
  testing::Mock::VerifyAndClearExpectations(&time_update_cb);

  current_media_time = base::Milliseconds(1050);
  EXPECT_CALL(renderer_client_, OnError(HasStatusCode(PIPELINE_ERROR_DECODE)));
  EXPECT_CALL(time_update_cb,
              Run(base::Milliseconds(1050), base::Milliseconds(1050), _));
  captured_client->OnError(PIPELINE_ERROR_DECODE);
  task_environment_.RunUntilIdle();
  testing::Mock::VerifyAndClearExpectations(&time_update_cb);

  current_media_time = base::Seconds(2);
  task_environment_.FastForwardBy(base::Milliseconds(500));
  testing::Mock::VerifyAndClearExpectations(&time_update_cb);

  renderer_wrapper_.reset();
  task_environment_.RunUntilIdle();
}

ExperimentalFeatures UpdateMediaTimeOnBufferingHaveEnoughFeatures() {
  ExperimentalFeatures::Map settings;
  settings.emplace(
      std::string(kMediaUpdateMediaTimeOnBufferingHaveEnough.key()),
      int64_t{1});
  return ExperimentalFeatures(std::move(settings));
}

class MockMojomRendererClient : public mojom::RendererClient {
 public:
  MOCK_METHOD3(OnTimeUpdate,
               void(base::TimeDelta time,
                    base::TimeDelta max_time,
                    base::TimeTicks capture_time));
  MOCK_METHOD2(OnBufferingStateChange,
               void(BufferingState state, BufferingStateChangeReason reason));
  MOCK_METHOD0(OnEnded, void());
  MOCK_METHOD1(OnError, void(const PipelineStatus& status));
  MOCK_METHOD1(OnAudioConfigChange, void(const AudioDecoderConfig& config));
  MOCK_METHOD1(OnVideoConfigChange, void(const VideoDecoderConfig& config));
  MOCK_METHOD1(OnVideoNaturalSizeChange, void(const gfx::Size& size));
  MOCK_METHOD1(OnVideoOpacityChange, void(bool opaque));
  MOCK_METHOD1(OnStatisticsUpdate, void(const PipelineStatistics& stats));
  MOCK_METHOD1(OnWaiting, void(WaitingReason reason));
};

TEST_F(StarboardRendererWrapperMockTimeTest,
       BypassTimeUpdate_BufferingHaveEnough_DisabledByDefault) {
  StrictMock<base::MockCallback<MojoRendererBypassBridge::TimeUpdateCB>>
      time_update_cb;
  RendererClient* captured_client =
      InitializeWithBypassAndTimeCallback(time_update_cb.Get());
  ASSERT_NE(captured_client, nullptr);

  base::TimeDelta current_media_time = base::Seconds(0);
  EXPECT_CALL(*mock_renderer_, GetMediaTime())
      .WillRepeatedly(
          Invoke([&current_media_time]() { return current_media_time; }));

  EXPECT_CALL(*mock_renderer_, StartPlayingFrom(base::Seconds(0)));
  EXPECT_CALL(time_update_cb, Run(base::Seconds(0), base::Seconds(0), _));
  renderer_wrapper_->StartPlayingFrom(base::Seconds(0));
  EXPECT_CALL(*mock_renderer_, SetPlaybackRate(1.0));
  renderer_wrapper_->SetPlaybackRate(1.0);
  task_environment_.RunUntilIdle();
  testing::Mock::VerifyAndClearExpectations(&time_update_cb);

  // With the flag off, BUFFERING_HAVE_ENOUGH must not force a time update.
  EXPECT_CALL(renderer_client_,
              OnBufferingStateChange(BUFFERING_HAVE_ENOUGH,
                                     BUFFERING_CHANGE_REASON_UNKNOWN));
  captured_client->OnBufferingStateChange(BUFFERING_HAVE_ENOUGH,
                                          BUFFERING_CHANGE_REASON_UNKNOWN);
  task_environment_.RunUntilIdle();
  testing::Mock::VerifyAndClearExpectations(&time_update_cb);

  renderer_wrapper_.reset();
  task_environment_.RunUntilIdle();
}

TEST_F(StarboardRendererWrapperMockTimeTest,
       BypassTimeUpdate_BufferingHaveEnough_EnabledForcesImmediateUpdate) {
  CreateWrapper(UpdateMediaTimeOnBufferingHaveEnoughFeatures());
  StrictMock<base::MockCallback<MojoRendererBypassBridge::TimeUpdateCB>>
      time_update_cb;
  RendererClient* captured_client =
      InitializeWithBypassAndTimeCallback(time_update_cb.Get());
  ASSERT_NE(captured_client, nullptr);

  base::TimeDelta current_media_time = base::Seconds(0);
  EXPECT_CALL(*mock_renderer_, GetMediaTime())
      .WillRepeatedly(
          Invoke([&current_media_time]() { return current_media_time; }));

  EXPECT_CALL(*mock_renderer_, StartPlayingFrom(base::Seconds(0)));
  EXPECT_CALL(time_update_cb, Run(base::Seconds(0), base::Seconds(0), _));
  renderer_wrapper_->StartPlayingFrom(base::Seconds(0));
  EXPECT_CALL(*mock_renderer_, SetPlaybackRate(1.0));
  renderer_wrapper_->SetPlaybackRate(1.0);
  task_environment_.RunUntilIdle();
  testing::Mock::VerifyAndClearExpectations(&time_update_cb);

  // BUFFERING_HAVE_NOTHING must not trigger a forced update.
  EXPECT_CALL(renderer_client_,
              OnBufferingStateChange(BUFFERING_HAVE_NOTHING,
                                     BUFFERING_CHANGE_REASON_UNKNOWN));
  captured_client->OnBufferingStateChange(BUFFERING_HAVE_NOTHING,
                                          BUFFERING_CHANGE_REASON_UNKNOWN);
  task_environment_.RunUntilIdle();
  testing::Mock::VerifyAndClearExpectations(&time_update_cb);

  // BUFFERING_HAVE_ENOUGH forces an immediate update with 2 * 125 ms slop even
  // though media_time is still 0.
  EXPECT_CALL(renderer_client_,
              OnBufferingStateChange(BUFFERING_HAVE_ENOUGH,
                                     BUFFERING_CHANGE_REASON_UNKNOWN));
  EXPECT_CALL(time_update_cb,
              Run(base::Seconds(0), base::Milliseconds(250), _));
  captured_client->OnBufferingStateChange(BUFFERING_HAVE_ENOUGH,
                                          BUFFERING_CHANGE_REASON_UNKNOWN);
  task_environment_.RunUntilIdle();
  testing::Mock::VerifyAndClearExpectations(&time_update_cb);

  // If media_time has advanced to a non-zero value by BUFFERING_HAVE_ENOUGH,
  // it reports that timestamp with slop and updates last_media_time_ so the
  // next stationary 125 ms tick does not emit a duplicate update.
  current_media_time = base::Milliseconds(50);
  EXPECT_CALL(renderer_client_,
              OnBufferingStateChange(BUFFERING_HAVE_ENOUGH,
                                     BUFFERING_CHANGE_REASON_UNKNOWN));
  EXPECT_CALL(time_update_cb,
              Run(base::Milliseconds(50), base::Milliseconds(300), _));
  captured_client->OnBufferingStateChange(BUFFERING_HAVE_ENOUGH,
                                          BUFFERING_CHANGE_REASON_UNKNOWN);
  task_environment_.RunUntilIdle();
  testing::Mock::VerifyAndClearExpectations(&time_update_cb);

  task_environment_.FastForwardBy(base::Milliseconds(125));
  testing::Mock::VerifyAndClearExpectations(&time_update_cb);

  renderer_wrapper_.reset();
  task_environment_.RunUntilIdle();
}

TEST_F(
    StarboardRendererWrapperMockTimeTest,
    BypassTimeUpdate_BufferingHaveEnough_PausedOmitsAllowanceAndStoppedSkips) {
  CreateWrapper(UpdateMediaTimeOnBufferingHaveEnoughFeatures());
  StrictMock<base::MockCallback<MojoRendererBypassBridge::TimeUpdateCB>>
      time_update_cb;
  RendererClient* captured_client =
      InitializeWithBypassAndTimeCallback(time_update_cb.Get());
  ASSERT_NE(captured_client, nullptr);

  base::TimeDelta current_media_time = base::Seconds(0);
  EXPECT_CALL(*mock_renderer_, GetMediaTime())
      .WillRepeatedly(
          Invoke([&current_media_time]() { return current_media_time; }));

  // Before StartPlayingFrom(), the timer is stopped so BUFFERING_HAVE_ENOUGH
  // must not post a time update.
  EXPECT_CALL(renderer_client_,
              OnBufferingStateChange(BUFFERING_HAVE_ENOUGH,
                                     BUFFERING_CHANGE_REASON_UNKNOWN));
  captured_client->OnBufferingStateChange(BUFFERING_HAVE_ENOUGH,
                                          BUFFERING_CHANGE_REASON_UNKNOWN);
  task_environment_.RunUntilIdle();
  testing::Mock::VerifyAndClearExpectations(&time_update_cb);

  // While paused (playback_rate == 0), BUFFERING_HAVE_ENOUGH omits the 250 ms
  // interpolation allowance.
  EXPECT_CALL(*mock_renderer_, StartPlayingFrom(base::Seconds(0)));
  EXPECT_CALL(time_update_cb, Run(base::Seconds(0), base::Seconds(0), _));
  renderer_wrapper_->StartPlayingFrom(base::Seconds(0));
  task_environment_.RunUntilIdle();
  testing::Mock::VerifyAndClearExpectations(&time_update_cb);

  EXPECT_CALL(renderer_client_,
              OnBufferingStateChange(BUFFERING_HAVE_ENOUGH,
                                     BUFFERING_CHANGE_REASON_UNKNOWN));
  EXPECT_CALL(time_update_cb, Run(base::Seconds(0), base::Seconds(0), _));
  captured_client->OnBufferingStateChange(BUFFERING_HAVE_ENOUGH,
                                          BUFFERING_CHANGE_REASON_UNKNOWN);
  task_environment_.RunUntilIdle();
  testing::Mock::VerifyAndClearExpectations(&time_update_cb);

  // After Flush(), the timer is stopped so BUFFERING_HAVE_ENOUGH must not post.
  base::MockOnceClosure flush_cb;
  EXPECT_CALL(*mock_renderer_, OnFlush(_)).WillOnce(RunOnceCallback<0>());
  EXPECT_CALL(flush_cb, Run());
  renderer_wrapper_->Flush(flush_cb.Get());
  task_environment_.RunUntilIdle();

  EXPECT_CALL(renderer_client_,
              OnBufferingStateChange(BUFFERING_HAVE_ENOUGH,
                                     BUFFERING_CHANGE_REASON_UNKNOWN));
  captured_client->OnBufferingStateChange(BUFFERING_HAVE_ENOUGH,
                                          BUFFERING_CHANGE_REASON_UNKNOWN);
  task_environment_.RunUntilIdle();
  testing::Mock::VerifyAndClearExpectations(&time_update_cb);

  // Restart and verify OnEnded() also stops the timer so BUFFERING_HAVE_ENOUGH
  // does not post afterward.
  EXPECT_CALL(*mock_renderer_, StartPlayingFrom(base::Seconds(0)));
  EXPECT_CALL(time_update_cb, Run(base::Seconds(0), base::Seconds(0), _));
  renderer_wrapper_->StartPlayingFrom(base::Seconds(0));
  task_environment_.RunUntilIdle();
  testing::Mock::VerifyAndClearExpectations(&time_update_cb);

  EXPECT_CALL(renderer_client_, OnEnded());
  captured_client->OnEnded();
  EXPECT_CALL(renderer_client_,
              OnBufferingStateChange(BUFFERING_HAVE_ENOUGH,
                                     BUFFERING_CHANGE_REASON_UNKNOWN));
  captured_client->OnBufferingStateChange(BUFFERING_HAVE_ENOUGH,
                                          BUFFERING_CHANGE_REASON_UNKNOWN);
  task_environment_.RunUntilIdle();
  testing::Mock::VerifyAndClearExpectations(&time_update_cb);

  renderer_wrapper_.reset();
  task_environment_.RunUntilIdle();
}

TEST_F(StarboardRendererWrapperMockTimeTest,
       MojoRendererService_BufferingHaveEnough_DisabledByDefault) {
  mojo::Remote<mojom::Renderer> remote_renderer;
  StrictMock<MockMojomRendererClient> mojom_client;
  mojo::AssociatedReceiver<mojom::RendererClient> client_receiver(
      &mojom_client);

  MojoRendererService::Create(
      /*mojo_cdm_service_context=*/nullptr, std::move(renderer_wrapper_),
      remote_renderer.BindNewPipeAndPassReceiver());

  RendererClient* captured_client = nullptr;
  EXPECT_CALL(*mock_renderer_, OnInitialize(_, _, _))
      .WillOnce(Invoke([&captured_client](MediaResource* media_resource,
                                          RendererClient* client,
                                          PipelineStatusCallback& init_cb) {
        captured_client = client;
        std::move(init_cb).Run(PIPELINE_OK);
      }));
  base::MockOnceCallback<void(bool)> init_cb;
  EXPECT_CALL(init_cb, Run(true));
  remote_renderer->Initialize(
      client_receiver.BindNewEndpointAndPassRemote(),
      std::vector<mojo::PendingRemote<mojom::DemuxerStream>>{}, init_cb.Get());
  task_environment_.RunUntilIdle();
  ASSERT_NE(captured_client, nullptr);

  EXPECT_CALL(*mock_renderer_, GetMediaTime())
      .WillRepeatedly(Return(base::Seconds(0)));
  EXPECT_CALL(*mock_renderer_, StartPlayingFrom(base::Seconds(0)));
  EXPECT_CALL(*mock_renderer_, SetPlaybackRate(1.0));
  EXPECT_CALL(mojom_client,
              OnTimeUpdate(base::Seconds(0), base::Seconds(0), _));
  remote_renderer->StartPlayingFrom(base::Seconds(0));
  remote_renderer->SetPlaybackRate(1.0);
  task_environment_.RunUntilIdle();
  testing::Mock::VerifyAndClearExpectations(&mojom_client);

  // With the flag off, BUFFERING_HAVE_ENOUGH forwards the buffering event only.
  EXPECT_CALL(mojom_client,
              OnBufferingStateChange(BUFFERING_HAVE_ENOUGH,
                                     BUFFERING_CHANGE_REASON_UNKNOWN));
  captured_client->OnBufferingStateChange(BUFFERING_HAVE_ENOUGH,
                                          BUFFERING_CHANGE_REASON_UNKNOWN);
  task_environment_.RunUntilIdle();
  testing::Mock::VerifyAndClearExpectations(&mojom_client);

  remote_renderer.reset();
  task_environment_.RunUntilIdle();
}

TEST_F(StarboardRendererWrapperMockTimeTest,
       MojoRendererService_BufferingHaveEnough_EnabledForcesUpdateBeforeEvent) {
  CreateWrapper(UpdateMediaTimeOnBufferingHaveEnoughFeatures());

  mojo::Remote<mojom::Renderer> remote_renderer;
  StrictMock<MockMojomRendererClient> mojom_client;
  mojo::AssociatedReceiver<mojom::RendererClient> client_receiver(
      &mojom_client);

  MojoRendererService::Create(
      /*mojo_cdm_service_context=*/nullptr, std::move(renderer_wrapper_),
      remote_renderer.BindNewPipeAndPassReceiver());

  RendererClient* captured_client = nullptr;
  EXPECT_CALL(*mock_renderer_, OnInitialize(_, _, _))
      .WillOnce(Invoke([&captured_client](MediaResource* media_resource,
                                          RendererClient* client,
                                          PipelineStatusCallback& init_cb) {
        captured_client = client;
        std::move(init_cb).Run(PIPELINE_OK);
      }));
  base::MockOnceCallback<void(bool)> init_cb;
  EXPECT_CALL(init_cb, Run(true));
  remote_renderer->Initialize(
      client_receiver.BindNewEndpointAndPassRemote(),
      std::vector<mojo::PendingRemote<mojom::DemuxerStream>>{}, init_cb.Get());
  task_environment_.RunUntilIdle();
  ASSERT_NE(captured_client, nullptr);

  EXPECT_CALL(*mock_renderer_, GetMediaTime())
      .WillRepeatedly(Return(base::Seconds(0)));
  EXPECT_CALL(*mock_renderer_, StartPlayingFrom(base::Seconds(0)));
  EXPECT_CALL(*mock_renderer_, SetPlaybackRate(1.0));
  EXPECT_CALL(mojom_client,
              OnTimeUpdate(base::Seconds(0), base::Seconds(0), _));
  remote_renderer->StartPlayingFrom(base::Seconds(0));
  remote_renderer->SetPlaybackRate(1.0);
  task_environment_.RunUntilIdle();
  testing::Mock::VerifyAndClearExpectations(&mojom_client);

  // BUFFERING_HAVE_NOTHING does not force a time update.
  EXPECT_CALL(mojom_client,
              OnBufferingStateChange(BUFFERING_HAVE_NOTHING,
                                     BUFFERING_CHANGE_REASON_UNKNOWN));
  captured_client->OnBufferingStateChange(BUFFERING_HAVE_NOTHING,
                                          BUFFERING_CHANGE_REASON_UNKNOWN);
  task_environment_.RunUntilIdle();
  testing::Mock::VerifyAndClearExpectations(&mojom_client);

  // BUFFERING_HAVE_ENOUGH sends OnTimeUpdate (with 250 ms allowance) BEFORE
  // OnBufferingStateChange on the associated Mojo pipe.
  {
    InSequence seq;
    EXPECT_CALL(mojom_client,
                OnTimeUpdate(base::Seconds(0), base::Milliseconds(250), _));
    EXPECT_CALL(mojom_client,
                OnBufferingStateChange(BUFFERING_HAVE_ENOUGH,
                                       BUFFERING_CHANGE_REASON_UNKNOWN));
  }
  captured_client->OnBufferingStateChange(BUFFERING_HAVE_ENOUGH,
                                          BUFFERING_CHANGE_REASON_UNKNOWN);
  task_environment_.RunUntilIdle();
  testing::Mock::VerifyAndClearExpectations(&mojom_client);

  // While paused (playback_rate == 0), BUFFERING_HAVE_ENOUGH omits the 250 ms
  // allowance.
  EXPECT_CALL(*mock_renderer_, SetPlaybackRate(0.0));
  remote_renderer->SetPlaybackRate(0.0);
  task_environment_.RunUntilIdle();
  {
    InSequence seq;
    EXPECT_CALL(mojom_client,
                OnTimeUpdate(base::Seconds(0), base::Seconds(0), _));
    EXPECT_CALL(mojom_client,
                OnBufferingStateChange(BUFFERING_HAVE_ENOUGH,
                                       BUFFERING_CHANGE_REASON_UNKNOWN));
  }
  captured_client->OnBufferingStateChange(BUFFERING_HAVE_ENOUGH,
                                          BUFFERING_CHANGE_REASON_UNKNOWN);
  task_environment_.RunUntilIdle();
  testing::Mock::VerifyAndClearExpectations(&mojom_client);

  // After Flush(), the timer is stopped so BUFFERING_HAVE_ENOUGH does not send
  // OnTimeUpdate.
  base::MockOnceClosure flush_cb;
  EXPECT_CALL(*mock_renderer_, OnFlush(_)).WillOnce(RunOnceCallback<0>());
  EXPECT_CALL(flush_cb, Run());
  remote_renderer->Flush(flush_cb.Get());
  task_environment_.RunUntilIdle();

  EXPECT_CALL(mojom_client,
              OnBufferingStateChange(BUFFERING_HAVE_ENOUGH,
                                     BUFFERING_CHANGE_REASON_UNKNOWN));
  captured_client->OnBufferingStateChange(BUFFERING_HAVE_ENOUGH,
                                          BUFFERING_CHANGE_REASON_UNKNOWN);
  task_environment_.RunUntilIdle();
  testing::Mock::VerifyAndClearExpectations(&mojom_client);

  remote_renderer.reset();
  task_environment_.RunUntilIdle();
}

TEST_F(
    StarboardRendererWrapperMockTimeTest,
    MojoRendererService_BufferingHaveEnough_BypassDoesNotDuplicateMojoUpdate) {
  CreateWrapper(UpdateMediaTimeOnBufferingHaveEnoughFeatures());

  StrictMock<base::MockCallback<MojoRendererBypassBridge::TimeUpdateCB>>
      time_update_cb;
  auto bypass_bridge = base::MakeRefCounted<MojoRendererBypassBridge>(
      task_environment_.GetMainThreadTaskRunner(), time_update_cb.Get(),
      base::DoNothing());
  AddStream(DemuxerStream::AUDIO, false);
  AddStream(DemuxerStream::VIDEO, false);
  AudioDecoderConfig audio_config = streams_[0]->audio_decoder_config();
  audio_config.set_mime_type("audio/mp4");
  streams_[0]->set_audio_decoder_config(audio_config);
  VideoDecoderConfig video_config = streams_[1]->video_decoder_config();
  video_config.set_mime_type("video/mp4");
  streams_[1]->set_video_decoder_config(video_config);
  bypass_bridge->SetStreams(streams_[0].get(), streams_[1].get());

  constexpr uint32_t kBridgeId = 54321;
  BypassBridgeRegistry::Register(kBridgeId, bypass_bridge);
  base::ScopedClosureRunner unregister_runner(
      base::BindOnce(&BypassBridgeRegistry::Unregister, kBridgeId));

  base::MockOnceCallback<void(bool)> bypass_init_cb;
  EXPECT_CALL(bypass_init_cb, Run(true));
  renderer_wrapper_->InitializeWithBypassBridge(kBridgeId,
                                                bypass_init_cb.Get());

  mojo::Remote<mojom::Renderer> remote_renderer;
  StrictMock<MockMojomRendererClient> mojom_client;
  mojo::AssociatedReceiver<mojom::RendererClient> client_receiver(
      &mojom_client);
  MojoRendererService::Create(
      /*mojo_cdm_service_context=*/nullptr, std::move(renderer_wrapper_),
      remote_renderer.BindNewPipeAndPassReceiver());

  RendererClient* captured_client = nullptr;
  EXPECT_CALL(*mock_renderer_, OnInitialize(_, _, _))
      .WillOnce(Invoke([&captured_client](MediaResource* media_resource,
                                          RendererClient* client,
                                          PipelineStatusCallback& init_cb) {
        captured_client = client;
        std::move(init_cb).Run(PIPELINE_OK);
      }));
  base::MockOnceCallback<void(bool)> init_cb;
  EXPECT_CALL(init_cb, Run(true));
  remote_renderer->Initialize(
      client_receiver.BindNewEndpointAndPassRemote(),
      std::vector<mojo::PendingRemote<mojom::DemuxerStream>>{}, init_cb.Get());
  task_environment_.RunUntilIdle();
  ASSERT_NE(captured_client, nullptr);

  EXPECT_CALL(*mock_renderer_, GetMediaTime())
      .WillRepeatedly(Return(base::Seconds(0)));
  EXPECT_CALL(*mock_renderer_, StartPlayingFrom(base::Seconds(0)));
  EXPECT_CALL(*mock_renderer_, SetPlaybackRate(1.0));
  EXPECT_CALL(time_update_cb, Run(base::Seconds(0), base::Seconds(0), _));
  remote_renderer->StartPlayingFrom(base::Seconds(0));
  remote_renderer->SetPlaybackRate(1.0);
  task_environment_.RunUntilIdle();
  testing::Mock::VerifyAndClearExpectations(&time_update_cb);
  testing::Mock::VerifyAndClearExpectations(&mojom_client);

  // Only the bypass bridge receives OnTimeUpdate; MojoRendererClient receives
  // OnBufferingStateChange only (no duplicate Mojo OnTimeUpdate).
  EXPECT_CALL(time_update_cb,
              Run(base::Seconds(0), base::Milliseconds(250), _));
  EXPECT_CALL(mojom_client,
              OnBufferingStateChange(BUFFERING_HAVE_ENOUGH,
                                     BUFFERING_CHANGE_REASON_UNKNOWN));
  captured_client->OnBufferingStateChange(BUFFERING_HAVE_ENOUGH,
                                          BUFFERING_CHANGE_REASON_UNKNOWN);
  task_environment_.RunUntilIdle();
  testing::Mock::VerifyAndClearExpectations(&time_update_cb);
  testing::Mock::VerifyAndClearExpectations(&mojom_client);

  remote_renderer.reset();
  task_environment_.RunUntilIdle();
}

}  // namespace

}  // namespace media
