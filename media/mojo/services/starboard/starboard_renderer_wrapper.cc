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

#include <utility>

#include "base/compiler_specific.h"
#include "base/functional/bind.h"
#include "base/functional/callback.h"
#include "base/functional/callback_helpers.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/scoped_refptr.h"
#include "base/notreached.h"
#include "base/synchronization/lock.h"
#include "base/task/bind_post_task.h"
#include "base/threading/platform_thread.h"
#include "base/threading/thread_restrictions.h"
#include "base/time/time.h"
#include "build/build_config.h"
#include "media/base/demuxer_stream.h"
#include "media/base/media_resource.h"
#include "media/base/starboard/experimental_features.h"
#include "media/base/starboard/starboard_rendering_mode.h"
#include "media/mojo/common/starboard/mojo_renderer_bypass_bridge.h"
#include "media/mojo/services/mojo_media_log.h"
#include "ui/gfx/geometry/rect_conversions.h"
#include "ui/gl/gl_bindings.h"

namespace media {

namespace {
// Time interval to update media time when bypass is active. This matches
// `kTimeUpdateInterval` in media/mojo/services/mojo_renderer_service.cc.
constexpr auto kTimeUpdateInterval = base::Milliseconds(125);
}  // namespace

// A proxy DemuxerStream that forwards Read calls to the
// MojoRendererBypassBridge.
//
// Lifetime and Ownership: Owned by ProxyMediaResource and exists for the
// duration of the active media bypass session.
//
// Threading Model: This class is thread-affine and must be used on the Mojo
// service thread where StarboardRenderer and StarboardRendererWrapper run.
class ProxyDemuxerStream : public DemuxerStream {
 public:
  ProxyDemuxerStream(scoped_refptr<MojoRendererBypassBridge> bridge,
                     DemuxerStream::Type type)
      : bridge_(bridge), type_(type) {}

  void Read(uint32_t count, ReadCB read_cb) override {
    bridge_->Read(type_, count, std::move(read_cb));
  }

  AudioDecoderConfig audio_decoder_config() override {
    return bridge_->GetAudioConfig();
  }

  VideoDecoderConfig video_decoder_config() override {
    return bridge_->GetVideoConfig();
  }

  Type type() const override { return type_; }

  StreamLiveness liveness() const override {
    return bridge_->GetLiveness(type_);
  }

  bool SupportsConfigChanges() override {
    return bridge_->SupportsConfigChanges(type_);
  }

  void EnableBitstreamConverter() override {
    bridge_->EnableBitstreamConverter(type_);
  }

 private:
  scoped_refptr<MojoRendererBypassBridge> bridge_;
  Type type_;
};

// A MediaResource implementation that holds ProxyDemuxerStreams.
//
// Lifetime and Ownership: Owned by StarboardRendererWrapper and exists for the
// duration of the active media bypass session.
//
// Threading Model: This class is thread-affine and must be used on the Mojo
// service thread where StarboardRenderer and StarboardRendererWrapper run.
class ProxyMediaResource : public MediaResource {
 public:
  ProxyMediaResource(std::unique_ptr<ProxyDemuxerStream> audio,
                     std::unique_ptr<ProxyDemuxerStream> video)
      : audio_(std::move(audio)), video_(std::move(video)) {}

  std::vector<raw_ptr<DemuxerStream>> GetAllStreams() override {
    std::vector<raw_ptr<DemuxerStream>> streams;
    if (audio_) {
      streams.push_back(audio_.get());
    }
    if (video_) {
      streams.push_back(video_.get());
    }
    return streams;
  }

 private:
  std::unique_ptr<ProxyDemuxerStream> audio_;
  std::unique_ptr<ProxyDemuxerStream> video_;
};

// A RendererClient implementation that intercepts statistics updates to post
// them directly to the bypass bridge, notifies the wrapper on
// BUFFERING_HAVE_ENOUGH, and cancels bypass media time updates on terminal
// renderer events (OnError / OnEnded), matching MojoRendererService.
//
// Lifetime and Ownership: Owned by StarboardRendererWrapper and exists for the
// duration of the active media bypass session.
//
// Threading Model: This class is thread-affine and must be used on the Mojo
// service thread (the same thread where StarboardRendererWrapper is created and
// used).
class ProxyRendererClient final : public RendererClient {
 public:
  ProxyRendererClient(RendererClient* client,
                      scoped_refptr<MojoRendererBypassBridge> bridge,
                      base::RepeatingClosure stop_time_updates_cb,
                      base::RepeatingClosure buffering_have_enough_cb)
      : client_(client),
        bridge_(std::move(bridge)),
        stop_time_updates_cb_(std::move(stop_time_updates_cb)),
        buffering_have_enough_cb_(std::move(buffering_have_enough_cb)) {
    DCHECK(client);
  }
  ~ProxyRendererClient() = default;

  void OnError(PipelineStatus status) override {
    if (stop_time_updates_cb_) {
      stop_time_updates_cb_.Run();
    }
    client_->OnError(status);
  }
  void OnFallback(PipelineStatus fallback) override {
    client_->OnFallback(fallback);
  }
  void OnEnded() override {
    if (stop_time_updates_cb_) {
      stop_time_updates_cb_.Run();
    }
    client_->OnEnded();
  }
  void OnStatisticsUpdate(const PipelineStatistics& stats) override {
    if (bridge_) {
      bridge_->PostStatisticsUpdate(stats);
    } else {
      client_->OnStatisticsUpdate(stats);
    }
  }
  void OnBufferingStateChange(BufferingState state,
                              BufferingStateChangeReason reason) override {
    if (state == BUFFERING_HAVE_ENOUGH && buffering_have_enough_cb_) {
      buffering_have_enough_cb_.Run();
    }
    client_->OnBufferingStateChange(state, reason);
  }
  void OnWaiting(WaitingReason reason) override { client_->OnWaiting(reason); }
  void OnAudioConfigChange(const AudioDecoderConfig& config) override {
    client_->OnAudioConfigChange(config);
  }
  void OnVideoConfigChange(const VideoDecoderConfig& config) override {
    client_->OnVideoConfigChange(config);
  }
  void OnVideoNaturalSizeChange(const gfx::Size& size) override {
    client_->OnVideoNaturalSizeChange(size);
  }
  void OnVideoOpacityChange(bool opaque) override {
    client_->OnVideoOpacityChange(opaque);
  }
  void OnVideoFrameRateChange(std::optional<int> fps) override {
    client_->OnVideoFrameRateChange(fps);
  }

 private:
  raw_ptr<RendererClient> client_;
  scoped_refptr<MojoRendererBypassBridge> bridge_;
  base::RepeatingClosure stop_time_updates_cb_;
  base::RepeatingClosure buffering_have_enough_cb_;
};

StarboardRendererWrapper::StarboardRendererWrapper(
    StarboardRendererTraits traits
#if BUILDFLAG(IS_ANDROID)
    ,
    scoped_refptr<gpu::RefCountedLock> drdc_lock)
    : gpu::RefCountedLockHelperDrDc(std::move(drdc_lock)),
#else   // BUILDFLAG(IS_ANDROID)
    )
    :
#endif  // BUILDFLAG(IS_ANDROID)
      video_geometry_setter_service_(traits.video_geometry_setter_service),
      overlay_plane_id_(traits.overlay_plane_id),
      update_media_time_on_buffering_have_enough_(
          traits.experimental_features.GetBool(
              kMediaUpdateMediaTimeOnBufferingHaveEnough)),
      renderer_(
          traits.task_runner,
          std::make_unique<MojoMediaLog>(std::move(traits.media_log_remote),
                                         traits.task_runner),
          traits.overlay_plane_id,
          traits.audio_write_duration_local,
          traits.audio_write_duration_remote,
          traits.max_video_capabilities,
          traits.max_video_resolution,
          traits.experimental_features,
          traits.viewport_size
#if BUILDFLAG(IS_ANDROID)
          ,
          std::move(traits.android_overlay_factory_cb)
#endif  // BUILDFLAG(IS_ANDROID)
              ),
      renderer_extension_receiver_(
          this,
          std::move(traits.renderer_extension_receiver)),
      client_extension_remote_(std::move(traits.client_extension_remote),
                               traits.task_runner) {
  DETACH_FROM_THREAD(thread_checker_);
  base::SequenceBound<StarboardGpuFactoryImpl> gpu_factory_impl(
      traits.gpu_task_runner,
      std::move(traits.get_starboard_command_buffer_stub_cb));
  gpu_factory_ = std::move(gpu_factory_impl);
  gpu_task_runner_ = std::move(traits.gpu_task_runner);
}

StarboardRendererWrapper::~StarboardRendererWrapper() = default;

void StarboardRendererWrapper::Initialize(MediaResource* media_resource,
                                          RendererClient* client,
                                          PipelineStatusCallback init_cb) {
  DCHECK_CALLED_ON_VALID_THREAD(thread_checker_);
  DCHECK(init_cb);

  DCHECK(video_geometry_setter_service_);
  video_geometry_setter_service_->GetVideoGeometryChangeSubscriber(
      video_geometry_change_subcriber_remote_.BindNewPipeAndPassReceiver());
  DCHECK(video_geometry_change_subcriber_remote_);
  video_geometry_change_subcriber_remote_->SubscribeToVideoGeometryChange(
      overlay_plane_id_,
      video_geometry_change_client_receiver_.BindNewPipeAndPassRemote(),
      base::BindOnce(
          &StarboardRendererWrapper::OnSubscribeToVideoGeometryChange,
          base::Unretained(this), media_resource, client));

  GetRenderer()->SetStarboardRendererCallbacks(
      base::BindRepeating(
          &StarboardRendererWrapper::OnPaintVideoHoleFrameByStarboard,
          weak_factory_.GetWeakPtr()),
      base::BindRepeating(
          &StarboardRendererWrapper::OnUpdateStarboardRenderingModeByStarboard,
          weak_factory_.GetWeakPtr()),
#if BUILDFLAG(IS_STARBOARD)
      base::BindRepeating(&StarboardRendererWrapper::OnGetSbWindowHandle,
                          weak_factory_.GetWeakPtr())
#else   // BUILDFLAG(IS_STARBOARD)
      base::NullCallback()
#endif  // BUILDFLAG(IS_STARBOARD)
#if BUILDFLAG(IS_ANDROID)
          ,
      base::BindRepeating(
          &StarboardRendererWrapper::OnRequestOverlayInfoByStarboard,
          weak_factory_.GetWeakPtr())
#endif  // BUILDFLAG(IS_ANDROID)
  );

#if BUILDFLAG(IS_IOS_TVOS)
  // Wire duration and buffered ranges callbacks.
  GetRenderer()->SetDurationChangeCB(base::BindRepeating(
      &StarboardRendererWrapper::OnDurationChange, weak_factory_.GetWeakPtr()));
  GetRenderer()->SetBufferedRangesCB(
      base::BindRepeating(&StarboardRendererWrapper::OnBufferedTimeRangesChange,
                          weak_factory_.GetWeakPtr()));
  GetRenderer()->SetEncryptedMediaInitDataCB(
      base::BindRepeating(&StarboardRendererWrapper::OnEncryptedMediaInitData,
                          weak_factory_.GetWeakPtr()));
  GetRenderer()->SetUrlPlayerMetadataCB(
      base::BindRepeating(&StarboardRendererWrapper::OnUrlPlayerMetadata,
                          weak_factory_.GetWeakPtr()));
#endif  // BUILDFLAG(IS_IOS_TVOS)

  base::ScopedClosureRunner scoped_init_cb(
      base::BindOnce(&StarboardRendererWrapper::ContinueInitialization,
                     weak_factory_.GetWeakPtr(), std::move(media_resource),
                     std::move(client), std::move(init_cb)));

  // OnGpuChannelTokenReady() is called before Initialize()
  // in StarboardRendererClient if GpuVideoAcceleratorFactories is available.
  // In this case, it is safe to access |command_buffer_id_| for posting gpu
  // tasks.
  if (IsGpuChannelTokenAvailable()) {
    // Create StarboardGpuFactory using |command_buffer_id_|.
    base::OnceClosure init_callback = scoped_init_cb.Release();
    GetGpuFactory()
        ->AsyncCall(&StarboardGpuFactory::Initialize)
        .WithArgs(command_buffer_id_->channel_token,
                  command_buffer_id_->route_id,
                  base::BindPostTaskToCurrentDefault(std::move(init_callback)));
    return;
  }
}

void StarboardRendererWrapper::Flush(base::OnceClosure flush_cb) {
  DCHECK_CALLED_ON_VALID_THREAD(thread_checker_);
  CancelPeriodicMediaTimeUpdates();
  GetRenderer()->Flush(std::move(flush_cb));
}

void StarboardRendererWrapper::StartPlayingFrom(base::TimeDelta time) {
  DCHECK_CALLED_ON_VALID_THREAD(thread_checker_);
  GetRenderer()->StartPlayingFrom(time);
  SchedulePeriodicMediaTimeUpdates();
}

void StarboardRendererWrapper::SetPlaybackRate(double playback_rate) {
  DCHECK_CALLED_ON_VALID_THREAD(thread_checker_);
  playback_rate_ = playback_rate;
  GetRenderer()->SetPlaybackRate(playback_rate);
}

void StarboardRendererWrapper::SetVolume(float volume) {
  DCHECK_CALLED_ON_VALID_THREAD(thread_checker_);
  GetRenderer()->SetVolume(volume);
}

void StarboardRendererWrapper::SetCdm(CdmContext* cdm_context,
                                      CdmAttachedCB cdm_attached_cb) {
  DCHECK_CALLED_ON_VALID_THREAD(thread_checker_);
  if (cdm_context) {
    // StarboardRenderer never detaches a CDM (switching CDMs fails and keeps
    // the existing one), so this is never reset.
    has_cdm_ = true;
  }
  GetRenderer()->SetCdm(cdm_context, std::move(cdm_attached_cb));
}

void StarboardRendererWrapper::SetLatencyHint(
    std::optional<base::TimeDelta> latency_hint) {
  DCHECK_CALLED_ON_VALID_THREAD(thread_checker_);
  GetRenderer()->SetLatencyHint(latency_hint);
}

base::TimeDelta StarboardRendererWrapper::GetMediaTime() {
  DCHECK_CALLED_ON_VALID_THREAD(thread_checker_);
  return GetRenderer()->GetMediaTime();
}

RendererType StarboardRendererWrapper::GetRendererType() {
  DCHECK_CALLED_ON_VALID_THREAD(thread_checker_);
  return RendererType::kStarboard;
}

void StarboardRendererWrapper::OnGpuChannelTokenReady(
    mojom::CommandBufferIdPtr command_buffer_id) {
  DCHECK_CALLED_ON_VALID_THREAD(thread_checker_);
  command_buffer_id_ = std::move(command_buffer_id);
}

void StarboardRendererWrapper::GetCurrentVideoFrame(
    GetCurrentVideoFrameCallback callback) {
  DCHECK_CALLED_ON_VALID_THREAD(thread_checker_);
  {
    // Post GetRenderer()->GetSbDecodeTarget() on the gpu thread.
    base::OnceCallback<void()> get_current_decode_target_cb =
        base::BindOnce(&StarboardRendererWrapper::GetCurrentDecodeTarget,
                       base::Unretained(this));
    base::WaitableEvent done_event(
        base::WaitableEvent::ResetPolicy::MANUAL,
        base::WaitableEvent::InitialState::NOT_SIGNALED);
    GetGpuFactory()
        ->AsyncCall(&StarboardGpuFactory::RunCallbackOnGpu)
        .WithArgs(std::move(get_current_decode_target_cb), &done_event);
    // This call blocks because the underlying Starboard API
    // (SbPlayerGetCurrentFrame) is synchronous and needs to be executed on the
    // GPU thread.
    base::ScopedAllowBaseSyncPrimitivesOutsideBlockingScope allow_wait;
    done_event.Wait();
  }
  if (SbDecodeTargetIsValid(decode_target_)) {
    auto info = std::make_unique<SbDecodeTargetInfo>();
    *info = {};
    if (!SbDecodeTargetGetInfo(decode_target_, info.get())) {
      LOG(ERROR) << "SbDecodeTargetGetInfo failed";
      GetGpuFactory()
          ->AsyncCall(&StarboardGpuFactory::PostCallbackToGpu)
          .WithArgs(base::BindOnce(
              [](void* target) {
                SbDecodeTarget decode_target =
                    reinterpret_cast<SbDecodeTarget>(target);
                if (SbDecodeTargetIsValid(decode_target)) {
                  SbDecodeTargetRelease(decode_target);
                }
              },
              reinterpret_cast<void*>(decode_target_)));
      decode_target_ = kSbDecodeTargetInvalid;
      std::move(callback).Run(nullptr);
      return;
    }

    VideoPixelFormat format;
    viz::SharedImageFormat viz_format;
    std::vector<uint32_t> texture_service_ids;
    std::vector<uint32_t> texture_targets;
    scoped_refptr<gpu::ClientSharedImage> shared_image;
    int plane_count = SbDecodeTargetNumberOfPlanesForFormat(info.get()->format);
    DCHECK_GE(plane_count, 1);
    const SbDecodeTargetInfoPlane& plane = info.get()->planes[0];
    auto coded_size = gfx::Size(info.get()->width, info.get()->height);
    auto visible_rect = gfx::Rect(
        gfx::Point(
            static_cast<int>(std::round(std::min(plane.content_region.left,
                                                 plane.content_region.right))),
            static_cast<int>(std::round(std::min(
                plane.content_region.top, plane.content_region.bottom)))),
        gfx::Size(
            static_cast<int>(std::round(std::abs(plane.content_region.right -
                                                 plane.content_region.left))),
            static_cast<int>(std::round(std::abs(
                plane.content_region.top - plane.content_region.bottom)))));
    auto natural_size = visible_rect.size();

    if (info.get()->format == kSbDecodeTargetFormat1PlaneRGBA) {
      DCHECK_EQ(static_cast<size_t>(plane_count), 1u);
      format = PIXEL_FORMAT_ABGR;
      viz_format = viz::SinglePlaneFormat::kRGBA_8888;
    } else if (info.get()->format == kSbDecodeTargetFormat3PlaneYUVI420) {
      DCHECK_EQ(static_cast<size_t>(plane_count), 3u);
      format = PIXEL_FORMAT_I420;
      viz_format = viz::MultiPlaneFormat::kI420;
    } else {
      LOG(ERROR) << "Unsupported SbDecodeTargetFormat: "
                 << static_cast<int>(info.get()->format);
      GetGpuFactory()
          ->AsyncCall(&StarboardGpuFactory::PostCallbackToGpu)
          .WithArgs(base::BindOnce(
              [](void* target) {
                SbDecodeTarget decode_target =
                    reinterpret_cast<SbDecodeTarget>(target);
                if (SbDecodeTargetIsValid(decode_target)) {
                  SbDecodeTargetRelease(decode_target);
                }
              },
              reinterpret_cast<void*>(decode_target_)));
      decode_target_ = kSbDecodeTargetInvalid;
      std::move(callback).Run(nullptr);
      return;
    }

    for (int plane_index = 0; plane_index < plane_count; plane_index++) {
      texture_service_ids.push_back(info.get()->planes[plane_index].texture);
      texture_targets.push_back(
          info.get()->planes[plane_index].gl_texture_target);
    }
    DCHECK_EQ(texture_service_ids.size(), static_cast<size_t>(plane_count));
    DCHECK_EQ(texture_targets.size(), static_cast<size_t>(plane_count));

    if (current_shared_image_ &&
        texture_service_ids == last_texture_service_ids_) {
      shared_image = current_shared_image_;
      GetGpuFactory()
          ->AsyncCall(&StarboardGpuFactory::PostCallbackToGpu)
          .WithArgs(base::BindOnce(
              [](void* target) {
                SbDecodeTarget decode_target =
                    reinterpret_cast<SbDecodeTarget>(target);
                if (SbDecodeTargetIsValid(decode_target)) {
                  SbDecodeTargetRelease(decode_target);
                }
              },
              reinterpret_cast<void*>(decode_target_)));
      decode_target_ = kSbDecodeTargetInvalid;
    } else {
      base::WaitableEvent done_event(
          base::WaitableEvent::ResetPolicy::MANUAL,
          base::WaitableEvent::InitialState::NOT_SIGNALED);
      GetGpuFactory()
          ->AsyncCall(&StarboardGpuFactory::CreateImageOnGpu)
          .WithArgs(coded_size, GetRenderer()->color_space(), viz_format,
                    std::ref(shared_image), std::ref(texture_service_ids),
                    std::ref(texture_targets),
                    reinterpret_cast<uint64_t>(decode_target_),
#if BUILDFLAG(IS_ANDROID)
                    GetDrDcLock(),
#endif  // BUILDFLAG(IS_ANDROID)
                    &done_event);
      // Blocking is okay here to create image from textures on gpu thread.
      base::ScopedAllowBaseSyncPrimitivesOutsideBlockingScope allow_wait;
      done_event.Wait();
      if (shared_image) {
        current_shared_image_ = shared_image;
        last_texture_service_ids_ = texture_service_ids;
        decode_target_ = kSbDecodeTargetInvalid;
      }
    }

    if (shared_image) {
      CreateVideoFrame_OnImageReady(format, coded_size, visible_rect,
                                    natural_size, std::move(shared_image));
    }
  }
  std::move(callback).Run(current_frame_);
}

void StarboardRendererWrapper::OnSbWindowHandleReady(
    const uint64_t sb_window_handle) {
  DCHECK_CALLED_ON_VALID_THREAD(thread_checker_);
  GetRenderer()->OnSbWindowHandleReady(sb_window_handle);
}

void StarboardRendererWrapper::InitializeWithBypassBridge(
    uint32_t bypass_bridge_id,
    InitializeWithBypassBridgeCallback callback) {
  DCHECK_CALLED_ON_VALID_THREAD(thread_checker_);
  bypass_bridge_ = BypassBridgeRegistry::Get(bypass_bridge_id);
  if (!bypass_bridge_) {
    LOG(WARNING) << __func__ << ": Bypass bridge not found for ID "
                 << bypass_bridge_id;
    std::move(callback).Run(false);
    return;
  }

  std::unique_ptr<ProxyDemuxerStream> audio_proxy;
  std::unique_ptr<ProxyDemuxerStream> video_proxy;

  AudioDecoderConfig audio_config = bypass_bridge_->GetAudioConfig();
  if (audio_config.IsValidConfig()) {
    audio_proxy = std::make_unique<ProxyDemuxerStream>(bypass_bridge_,
                                                       DemuxerStream::AUDIO);
  }
  VideoDecoderConfig video_config = bypass_bridge_->GetVideoConfig();
  if (video_config.IsValidConfig()) {
    video_proxy = std::make_unique<ProxyDemuxerStream>(bypass_bridge_,
                                                       DemuxerStream::VIDEO);
  }

  if (!audio_proxy && !video_proxy) {
    LOG(ERROR) << __func__
               << ": No valid audio or video config found in bypass bridge.";
    bypass_bridge_ = nullptr;
    std::move(callback).Run(false);
    return;
  }

  proxy_media_resource_ = std::make_unique<ProxyMediaResource>(
      std::move(audio_proxy), std::move(video_proxy));
  std::move(callback).Run(true);
}

#if BUILDFLAG(IS_IOS_TVOS)
void StarboardRendererWrapper::InitializeWithUrl(
    const std::string& url,
    InitializeWithUrlCallback callback) {
  DCHECK_CALLED_ON_VALID_THREAD(thread_checker_);
  if (url.empty()) {
    LOG(ERROR) << "[UrlPlayer] " << __func__ << ": Empty source URL.";
    std::move(callback).Run(false);
    return;
  }
  GetRenderer()->SetSourceUrl(url);
  std::move(callback).Run(true);
}
#endif  // BUILDFLAG(IS_IOS_TVOS)

#if BUILDFLAG(IS_ANDROID)
void StarboardRendererWrapper::OnOverlayInfoChanged(
    const OverlayInfo& overlay_info) {
  DCHECK_CALLED_ON_VALID_THREAD(thread_checker_);
  GetRenderer()->OnOverlayInfoChanged(overlay_info);
}
#endif  // BUILDFLAG(IS_ANDROID)

StarboardRenderer* StarboardRendererWrapper::GetRenderer() {
  if (test_renderer_) {
    return test_renderer_;
  }
  return &renderer_;
}

base::SequenceBound<StarboardGpuFactory>*
StarboardRendererWrapper::GetGpuFactory() {
  if (test_gpu_factory_) {
    return test_gpu_factory_;
  }
  return &gpu_factory_;
}

void StarboardRendererWrapper::OnVideoGeometryChange(
    const gfx::RectF& rect_f,
    gfx::OverlayTransform /* transform */,
    int32_t z_index) {
  DCHECK_CALLED_ON_VALID_THREAD(thread_checker_);
  // Use gfx::ToEnclosedRect() to align with `NotifyOverlayPromotion()`
  // in //components/viz/service/display/overlay_processor_android.cc.
  gfx::Rect new_bounds = gfx::ToEnclosedRect(rect_f);
  GetRenderer()->OnVideoGeometryChange(new_bounds, z_index);
}

void StarboardRendererWrapper::ContinueInitialization(
    MediaResource* media_resource,
    RendererClient* client,
    PipelineStatusCallback init_cb) {
  DCHECK_CALLED_ON_VALID_THREAD(thread_checker_);
  DCHECK(init_cb);
  is_gpu_factory_initialized_ = true;
  decode_target_graphics_context_provider_.gles_context_runner_context = this;
  decode_target_graphics_context_provider_.gles_context_runner =
      &StarboardRendererWrapper::GraphicsContextRunner;
  GetRenderer()->set_decode_target_graphics_context_provider(
      base::BindRepeating(
          &StarboardRendererWrapper::GetSbDecodeTargetGraphicsContextProvider,
          base::Unretained(this)));

  if (bypass_bridge_) {
    proxy_renderer_client_ = std::make_unique<ProxyRendererClient>(
        client, bypass_bridge_,
        base::BindRepeating(
            &StarboardRendererWrapper::CancelPeriodicMediaTimeUpdates,
            weak_factory_.GetWeakPtr()),
        base::BindRepeating(&StarboardRendererWrapper::OnBufferingHaveEnough,
                            weak_factory_.GetWeakPtr()));
    client = proxy_renderer_client_.get();
  }

  GetRenderer()->Initialize(
      proxy_media_resource_ ? proxy_media_resource_.get() : media_resource,
      client, std::move(init_cb));
}

void StarboardRendererWrapper::UpdateMediaTime(bool force) {
  DCHECK_CALLED_ON_VALID_THREAD(thread_checker_);
  if (!bypass_bridge_) {
    return;
  }

  const base::TimeDelta media_time = GetRenderer()->GetMediaTime();
  if (!force && media_time == last_media_time_) {
    return;
  }

  base::TimeDelta max_time = media_time;
  // Allow some slop to account for delays in scheduling time update tasks.
  // Matches MojoRendererService::UpdateMediaTime().
  if (time_update_timer_.IsRunning() && playback_rate_ > 0) {
    max_time += 2 * kTimeUpdateInterval;
  }

  bypass_bridge_->PostTimeUpdate(media_time, max_time, base::TimeTicks::Now());
  last_media_time_ = media_time;
}

void StarboardRendererWrapper::OnBufferingHaveEnough() {
  DCHECK_CALLED_ON_VALID_THREAD(thread_checker_);
  if (!update_media_time_on_buffering_have_enough_ ||
      !time_update_timer_.IsRunning()) {
    return;
  }
  UpdateMediaTime(/*force=*/true);
}

void StarboardRendererWrapper::CancelPeriodicMediaTimeUpdates() {
  DCHECK_CALLED_ON_VALID_THREAD(thread_checker_);
  if (!bypass_bridge_) {
    return;
  }
  time_update_timer_.Stop();
  UpdateMediaTime(/*force=*/false);
}

void StarboardRendererWrapper::SchedulePeriodicMediaTimeUpdates() {
  DCHECK_CALLED_ON_VALID_THREAD(thread_checker_);
  if (!bypass_bridge_) {
    return;
  }
  // Stop first, so that the forced update below never carries the allowance
  // even if this is called while the timer is still running.
  time_update_timer_.Stop();
  UpdateMediaTime(/*force=*/true);
  time_update_timer_.Start(
      FROM_HERE, kTimeUpdateInterval,
      base::BindRepeating(&StarboardRendererWrapper::UpdateMediaTime,
                          weak_factory_.GetWeakPtr(), /*force=*/false));
}

void StarboardRendererWrapper::OnPaintVideoHoleFrameByStarboard(
    const gfx::Size& size) {
  DCHECK_CALLED_ON_VALID_THREAD(thread_checker_);
  client_extension_remote_->PaintVideoHoleFrame(size);
}

void StarboardRendererWrapper::OnUpdateStarboardRenderingModeByStarboard(
    const StarboardRenderingMode mode) {
  DCHECK_CALLED_ON_VALID_THREAD(thread_checker_);
  client_extension_remote_->UpdateStarboardRenderingMode(mode);
}

void StarboardRendererWrapper::OnGetSbWindowHandle() {
  DCHECK_CALLED_ON_VALID_THREAD(thread_checker_);
  client_extension_remote_->GetSbWindowHandle();
}

#if BUILDFLAG(IS_IOS_TVOS)
void StarboardRendererWrapper::OnEncryptedMediaInitData(
    const std::string& init_data_type,
    const std::vector<uint8_t>& init_data) {
  DCHECK_CALLED_ON_VALID_THREAD(thread_checker_);
  client_extension_remote_->OnEncryptedMediaInitDataEncountered(init_data_type,
                                                                init_data);
}

void StarboardRendererWrapper::OnDurationChange(base::TimeDelta duration) {
  DCHECK_CALLED_ON_VALID_THREAD(thread_checker_);
  client_extension_remote_->OnDurationChange(duration);
}

void StarboardRendererWrapper::OnBufferedTimeRangesChange(
    base::TimeDelta start,
    base::TimeDelta length) {
  DCHECK_CALLED_ON_VALID_THREAD(thread_checker_);
  client_extension_remote_->OnBufferedTimeRangesChange(start, length);
}

void StarboardRendererWrapper::OnUrlPlayerMetadata(
    base::TimeDelta duration,
    const gfx::Size& natural_size) {
  DCHECK_CALLED_ON_VALID_THREAD(thread_checker_);
  client_extension_remote_->OnUrlPlayerMetadata(duration, natural_size);
}
#endif  // BUILDFLAG(IS_IOS_TVOS)

void StarboardRendererWrapper::OnSubscribeToVideoGeometryChange(
    MediaResource* /* media_resource */,
    RendererClient* /* client */) {
  DCHECK_CALLED_ON_VALID_THREAD(thread_checker_);
}

#if BUILDFLAG(IS_ANDROID)
void StarboardRendererWrapper::OnRequestOverlayInfoByStarboard() {
  DCHECK_CALLED_ON_VALID_THREAD(thread_checker_);
  client_extension_remote_->RequestOverlayInfo();
}
#endif  // BUILDFLAG(IS_ANDROID)

SbDecodeTargetGraphicsContextProvider*
StarboardRendererWrapper::GetSbDecodeTargetGraphicsContextProvider() {
  return &decode_target_graphics_context_provider_;
}

void StarboardRendererWrapper::GetCurrentDecodeTarget() {
  decode_target_ = GetRenderer()->GetSbDecodeTarget();
}

void StarboardRendererWrapper::CreateVideoFrame_OnImageReady(
    VideoPixelFormat format,
    const gfx::Size& coded_size,
    const gfx::Rect& visible_rect,
    const gfx::Size& natural_size,
    scoped_refptr<gpu::ClientSharedImage> shared_image) {
  DCHECK_CALLED_ON_VALID_THREAD(thread_checker_);

  auto release_cb = base::BindOnce(
      [](scoped_refptr<gpu::ClientSharedImage> shared_image,
         const gpu::SyncToken& sync_token) {
        if (sync_token.HasData()) {
          shared_image->BackingWasExternallyUpdated(sync_token);
        }
      },
      shared_image);

  const auto shared_image_cs = shared_image->color_space();
  auto frame = VideoFrame::WrapSharedImage(
      format, std::move(shared_image), gpu::SyncToken(), std::move(release_cb),
      visible_rect, natural_size, base::TimeDelta());
  if (!frame) {
    LOG(ERROR) << __func__ << " failed to create video frame";
    return;
  }
  frame->set_color_space(shared_image_cs);
  if (has_cdm_) {
    // Mark frames from encrypted playback as protected content, matching
    // upstream decoders such as CdmAdapter and MediaCodecVideoDecoder. These
    // are GPU-readable textures, so they are not hardware protected and
    // `hw_protected` stays false.
    frame->metadata().protected_video = true;
  }
  current_frame_ = std::move(frame);
}

scoped_refptr<VideoFrame> StarboardRendererWrapper::CreateVideoFrameForTesting(
    VideoPixelFormat format,
    const gfx::Size& coded_size,
    const gfx::Rect& visible_rect,
    const gfx::Size& natural_size,
    scoped_refptr<gpu::ClientSharedImage> shared_image) {
  CreateVideoFrame_OnImageReady(format, coded_size, visible_rect, natural_size,
                                std::move(shared_image));
  return current_frame_;
}

// static
// Disable CFI checks for this method because it executes function pointers
// provided by the Starboard library, which cannot be verified across the
// DSO boundary.
NO_SANITIZE("cfi-icall")
void StarboardRendererWrapper::GraphicsContextRunner(
    SbDecodeTargetGraphicsContextProvider* graphics_context_provider,
    SbDecodeTargetGlesContextRunnerTarget target_function,
    void* target_function_context) {
  using GlesClosureRun = StarboardGpuFactory::GlesClosureRun;
  using Outcome = GlesClosureRun::Outcome;

  // The constants below bound the time this call may block its caller
  // (normally an SbPlayer worker thread, during decode target creation in
  // MediaCodecVideoDecoder::InitializeCodec() or release in TeardownCodec()).
  // Worst case is ~kGpuWaitTimeout (wedged gpu thread) or ~kRetryBudget plus
  // one gpu round trip (persistent context loss).

  // How long to keep retrying while the gpu thread reports that the GL
  // context could not be made current. This is a transient condition after
  // the app sat idle; in the lab the context was always back within a few
  // hundred ms. There is no retry at all when the command buffer stub is gone
  // (kNoStub), which is what happens when a player is torn down after its
  // renderer lost the stub: waiting cannot help, and this path used to stall
  // SbPlayerDestroy().
  constexpr base::TimeDelta kRetryBudget = base::Seconds(1);

  // Pause between two retries of a kContextNotCurrent request.
  constexpr base::TimeDelta kRetryDelay = base::Milliseconds(100);

  // How long to wait for the gpu thread to service one request. If it does
  // not respond (wedged gpu main thread) the request is abandoned and the
  // caller fails the decode target, which surfaces as a decode error on the
  // player rather than a hang or a process abort.
  constexpr base::TimeDelta kGpuWaitTimeout = base::Seconds(2);

  auto provider = reinterpret_cast<StarboardRendererWrapper*>(
      graphics_context_provider->gles_context_runner_context);
  if (!provider || !provider->is_gpu_factory_initialized_) {
    // The provider is only handed to SbPlayer from ContinueInitialization(),
    // after |is_gpu_factory_initialized_| is set, so this is not expected.
    LOG(ERROR) << __func__
               << ": decode target closure dropped, gpu factory not "
               << "initialized.";
    return;
  }
  if (provider->gpu_task_runner_->RunsTasksInCurrentSequence()) {
    // If it is on the gpu thread, run target_function() directly on it.
    target_function(target_function_context);
    return;
  }
  if (!provider->gpu_factory_) {
    LOG(ERROR) << __func__
               << ": decode target closure dropped, no gpu factory.";
    return;
  }

  // Not on the gpu thread: post target_function() with |gpu_factory_| and
  // wait for it. Blocking is okay here to allow SbPlayer to post
  // |target_function| on the gpu thread, and StarboardRenderer waits for the
  // execution. Callers (e.g. DecodeTarget's constructor) assume the closure
  // ran when this returns, so do not return silently when it did not: retry
  // transient failures within the budget, and log the rest.
  const base::TimeTicks start = base::TimeTicks::Now();
  int attempt = 0;
  while (true) {
    ++attempt;
    auto run = base::MakeRefCounted<GlesClosureRun>();
    provider->gpu_factory_
        .AsyncCall(&StarboardGpuFactory::RunSbDecodeTargetFunctionOnGpu)
        .WithArgs(target_function, target_function_context, run);

    bool timed_out = false;
    {
      base::ScopedAllowBaseSyncPrimitives allow_wait;
      timed_out = !run->done.TimedWait(kGpuWaitTimeout);
    }
    if (timed_out) {
      // Taking the lock excludes the gpu task: either it has not started and
      // will see |abandoned|, or it is running and we wait for it to finish,
      // so |target_function_context| stays valid for as long as it is used.
      base::AutoLock lock(run->lock);
      if (!run->done.IsSignaled()) {
        run->abandoned = true;
        LOG(ERROR) << __func__ << ": gpu thread did not run the decode target "
                   << "closure within " << kGpuWaitTimeout
                   << "; giving up (attempt " << attempt << ").";
        return;
      }
    }

    switch (run->outcome) {
      case Outcome::kRan:
        if (attempt > 1) {
          LOG(WARNING) << __func__ << ": decode target closure ran after "
                       << attempt << " attempts ("
                       << (base::TimeTicks::Now() - start) << ").";
        }
        return;
      case Outcome::kNoStub:
        LOG(WARNING) << __func__ << ": decode target closure not run, no "
                     << "command buffer stub (not retrying).";
        return;
      case Outcome::kContextNotCurrent:
        break;
      case Outcome::kPending:
        NOTREACHED();
    }

    if (base::TimeTicks::Now() - start >= kRetryBudget) {
      LOG(ERROR) << __func__ << ": giving up on decode target closure after "
                 << attempt << " attempts (" << kRetryBudget << ").";
      return;
    }
    base::PlatformThread::Sleep(kRetryDelay);
  }
}

}  // namespace media
