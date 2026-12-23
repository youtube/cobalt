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

#include "third_party/blink/renderer/modules/cobalt/wasm/wasm_web_media_player.h"

#include <limits>
#include <utility>

#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/location.h"
#include "base/logging.h"
#include "base/synchronization/lock.h"
#include "base/thread_annotations.h"
#include "base/time/time.h"
#include "cc/layers/video_frame_provider.h"
#include "cc/layers/video_layer.h"
#include "components/viz/common/frame_sinks/begin_frame_args.h"
#include "media/base/audio_codecs.h"
#include "media/base/media_content_type.h"
#include "media/base/video_codecs.h"
#include "media/base/video_frame.h"
#include "media/base/video_transformation.h"
#include "third_party/blink/public/platform/browser_interface_broker_proxy.h"
#include "third_party/blink/public/platform/platform.h"
#include "third_party/blink/public/platform/task_type.h"
#include "third_party/blink/public/platform/web_media_player_client.h"
#include "third_party/blink/public/platform/web_string.h"
#include "third_party/blink/public/platform/web_time_range.h"
#include "third_party/blink/renderer/core/dom/document.h"
#include "third_party/blink/renderer/core/frame/local_frame.h"
#include "third_party/blink/renderer/core/html/media/html_media_element.h"
#include "third_party/blink/renderer/platform/media/media_player_client.h"
#include "third_party/blink/renderer/platform/media/player_id_generator.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/geometry/rect_conversions.h"
#include "ui/gfx/geometry/rect_f.h"

namespace blink {

namespace {

// Initial natural size before the host player reports video dimensions.
constexpr gfx::Size kDefaultNaturalSize(1920, 1080);

}  // namespace

// Provides a static video-hole frame for `overlay_plane_id`. Used and
// destroyed on the compositor thread.
class WasmWebMediaPlayer::HoleFrameProvider final
    : public cc::VideoFrameProvider {
 public:
  explicit HoleFrameProvider(const base::UnguessableToken& overlay_plane_id)
      : frame_(media::VideoFrame::CreateVideoHoleFrame(overlay_plane_id,
                                                       kDefaultNaturalSize,
                                                       base::TimeDelta())) {}
  HoleFrameProvider(const HoleFrameProvider&) = delete;
  HoleFrameProvider& operator=(const HoleFrameProvider&) = delete;

  ~HoleFrameProvider() override {
    base::AutoLock auto_lock(lock_);
    if (client_) {
      client_->StopUsingProvider();
    }
  }

  // cc::VideoFrameProvider:
  void SetVideoFrameProviderClient(Client* client) override {
    base::AutoLock auto_lock(lock_);
    if (client_ && client_ != client) {
      client_->StopUsingProvider();
    }
    client_ = client;
  }
  bool UpdateCurrentFrame(base::TimeTicks, base::TimeTicks) override {
    return false;
  }
  bool HasCurrentFrame() override { return true; }
  scoped_refptr<media::VideoFrame> GetCurrentFrame() override { return frame_; }
  void PutCurrentFrame() override {}
  base::TimeDelta GetPreferredRenderInterval() override {
    return viz::BeginFrameArgs::MinInterval();
  }
  void OnContextLost() override {}

 private:
  base::Lock lock_;
  raw_ptr<Client> client_ GUARDED_BY(lock_) = nullptr;
  const scoped_refptr<media::VideoFrame> frame_;
};

// static
std::unique_ptr<WebMediaPlayer> WasmWebMediaPlayer::Create(
    HTMLMediaElement& element,
    WebMediaPlayerClient* client) {
  LocalFrame* frame = element.GetDocument().GetFrame();
  if (!frame || !frame->IsOutermostMainFrame()) {
    return nullptr;
  }
  scoped_refptr<base::SingleThreadTaskRunner> main_task_runner =
      element.GetDocument().GetTaskRunner(TaskType::kInternalMedia);
  // Fall back to the main thread when there is no separate compositor thread.
  scoped_refptr<base::SingleThreadTaskRunner> compositor_task_runner =
      Platform::Current()->CompositorThreadTaskRunner();
  if (!compositor_task_runner) {
    compositor_task_runner = main_task_runner;
  }
  auto player = std::make_unique<WasmWebMediaPlayer>(
      // HTMLMediaElement implements MediaPlayerClient (see
      // WebMediaPlayerBuilder).
      static_cast<MediaPlayerClient*>(client), client->GetWasmVideoSurfaceId(),
      std::move(main_task_runner), std::move(compositor_task_runner));
  // Forwarded by the browser to the GPU process (primary main frame only).
  frame->GetBrowserInterfaceBroker().GetInterface(
      player->geometry_subscriber_.BindNewPipeAndPassReceiver(
          player->main_task_runner_));
  player->geometry_subscriber_.set_disconnect_handler(base::BindOnce([] {
    LOG(WARNING) << "WasmWebMediaPlayer: the video geometry subscriber is "
                    "disconnected.";
  }));
  return player;
}

WasmWebMediaPlayer::WasmWebMediaPlayer(
    MediaPlayerClient* client,
    uint32_t video_surface_id,
    scoped_refptr<base::SingleThreadTaskRunner> main_task_runner,
    scoped_refptr<base::SingleThreadTaskRunner> compositor_task_runner)
    : WebPlayerClient(video_surface_id),
      client_(client),
      main_task_runner_(std::move(main_task_runner)),
      provider_(new HoleFrameProvider(overlay_plane_id_),
                base::OnTaskRunnerDeleter(std::move(compositor_task_runner))),
      natural_size_(kDefaultNaturalSize),
      player_id_(GetNextMediaPlayerId()) {
  weak_this_ = weak_factory_.GetWeakPtr();
  LOG(INFO) << "WasmWebMediaPlayer: an element has the video surface id "
            << video_surface_id << ".";
}

WasmWebMediaPlayer::~WasmWebMediaPlayer() {
  // Unregister first to stop cross-thread callbacks before tearing down.
  Unregister();
  client_->SetCcLayer(nullptr);
  if (video_layer_) {
    video_layer_->StopUsingProvider();
  }
}

WebMediaPlayer::LoadTiming WasmWebMediaPlayer::Load(
    LoadType,
    const WebMediaPlayerSource&,
    CorsMode,
    bool /*is_cache_disabled*/) {
  network_state_ = kNetworkStateLoading;
  // Subscribe to video-hole geometry when bound via Create().
  if (!geometry_receiver_.is_bound() && geometry_subscriber_.is_bound()) {
    geometry_subscriber_->SubscribeToVideoGeometryChange(
        overlay_plane_id_,
        geometry_receiver_.BindNewPipeAndPassRemote(main_task_runner_),
        base::DoNothing());
    geometry_receiver_.set_disconnect_handler(base::BindOnce([] {
      LOG(WARNING) << "WasmWebMediaPlayer: the video geometry subscription "
                      "is disconnected; the video no longer follows its "
                      "element.";
    }));
  }
  main_task_runner_->PostTask(
      FROM_HERE, base::BindOnce(&WasmWebMediaPlayer::FinishLoad, weak_this_));
  return kImmediate;
}

void WasmWebMediaPlayer::Play() {
  paused_ = false;
  // Report metadata first so the browser does not ignore start-playing.
  ReportMetadata();
  client_->DidPlayerStartPlaying();
}

void WasmWebMediaPlayer::Pause(PauseReason) {
  // HTMLMediaElement calls Pause() even when already paused.
  if (paused_) {
    return;
  }
  paused_ = true;
  client_->DidPlayerPaused(/*stream_ended=*/false);
}

// Playback is driven by the Wasm host player; element controls are no-ops.
void WasmWebMediaPlayer::Seek(double) {}
void WasmWebMediaPlayer::SetRate(double) {}
void WasmWebMediaPlayer::SetVolume(double) {}
void WasmWebMediaPlayer::SetLatencyHint(double) {}
void WasmWebMediaPlayer::SetPreservesPitch(bool) {}
void WasmWebMediaPlayer::SetWasPlayedWithUserActivationAndHighMediaEngagement(
    bool) {}
void WasmWebMediaPlayer::SetShouldPauseWhenFrameIsHidden(bool) {}
void WasmWebMediaPlayer::OnRequestPictureInPicture() {}
void WasmWebMediaPlayer::OnFrozen() {}
void WasmWebMediaPlayer::SetVolumeMultiplier(double) {}
void WasmWebMediaPlayer::SuspendForFrameClosed() {}
void WasmWebMediaPlayer::Paint(cc::PaintCanvas*,
                               const gfx::Rect&,
                               cc::PaintFlags&) {}
void WasmWebMediaPlayer::RecordAutoPictureInPictureInfo(
    const media::PictureInPictureEventsInfo::AutoPipInfo&) {}

WebTimeRanges WasmWebMediaPlayer::Buffered() const {
  return {};
}

WebTimeRanges WasmWebMediaPlayer::Seekable() const {
  return {};
}

bool WasmWebMediaPlayer::SetSinkId(const WebString&,
                                   WebSetSinkIdCompleteCallback callback) {
  std::move(callback).Run(std::nullopt);
  return true;
}

bool WasmWebMediaPlayer::HasVideo() const {
  return has_host_video_;
}

bool WasmWebMediaPlayer::HasAudio() const {
  return has_host_audio_;
}

gfx::Size WasmWebMediaPlayer::NaturalSize() const {
  return natural_size_;
}

gfx::Size WasmWebMediaPlayer::VisibleSize() const {
  return natural_size_;
}

bool WasmWebMediaPlayer::Paused() const {
  return paused_;
}

bool WasmWebMediaPlayer::Seeking() const {
  return false;
}

double WasmWebMediaPlayer::Duration() const {
  return std::numeric_limits<double>::infinity();
}

double WasmWebMediaPlayer::CurrentTime() const {
  // Media time is tracked by the guest via the host player.
  return 0;
}

bool WasmWebMediaPlayer::IsEnded() const {
  return false;
}

WebMediaPlayer::NetworkState WasmWebMediaPlayer::GetNetworkState() const {
  return network_state_;
}

WebMediaPlayer::ReadyState WasmWebMediaPlayer::GetReadyState() const {
  return ready_state_;
}

WebString WasmWebMediaPlayer::GetErrorMessage() const {
  return {};
}

bool WasmWebMediaPlayer::DidLoadingProgress() {
  return false;
}

bool WasmWebMediaPlayer::WouldTaintOrigin() const {
  return false;
}

double WasmWebMediaPlayer::MediaTimeForTimeValue(double time_value) const {
  return time_value;
}

unsigned WasmWebMediaPlayer::DecodedFrameCount() const {
  return 0;
}

unsigned WasmWebMediaPlayer::DroppedFrameCount() const {
  return 0;
}

uint64_t WasmWebMediaPlayer::AudioDecodedByteCount() const {
  return 0;
}

uint64_t WasmWebMediaPlayer::VideoDecodedByteCount() const {
  return 0;
}

bool WasmWebMediaPlayer::PassedTimingAllowOriginCheck() const {
  return true;
}

bool WasmWebMediaPlayer::HasAvailableVideoFrame() const {
  // Show the video hole only while a host player has video.
  return has_host_video_;
}

bool WasmWebMediaPlayer::HasReadableVideoFrame() const {
  return false;
}

scoped_refptr<media::VideoFrame>
WasmWebMediaPlayer::GetCurrentFrameThenUpdate() {
  return nullptr;
}

std::optional<media::VideoFrame::ID> WasmWebMediaPlayer::CurrentFrameId()
    const {
  return std::nullopt;
}

base::WeakPtr<WebMediaPlayer> WasmWebMediaPlayer::AsWeakPtr() {
  return weak_this_;
}

int WasmWebMediaPlayer::GetPlayerId() {
  return player_id_;
}

void WasmWebMediaPlayer::OnHostPlayerStateChanged(
    const cobalt::wasm::WasmPlayerState& state) {
  if (!main_task_runner_->RunsTasksInCurrentSequence()) {
    // Only access immutable members here; the registry lock may be held.
    main_task_runner_->PostTask(
        FROM_HERE, base::BindOnce(&WasmWebMediaPlayer::OnHostPlayerStateChanged,
                                  weak_this_, state));
    return;
  }
  has_host_audio_ = state.has_audio;
  if (state.has_video != has_host_video_) {
    has_host_video_ = state.has_video;
    LOG(INFO) << "WasmWebMediaPlayer: the element has "
              << (has_host_video_ ? "a" : "no") << " video of a host player.";
    UpdateVideoLayer();
  }
  // Keep the previous size if there is no video or its size is unknown.
  const gfx::Size video_size(state.video_width, state.video_height);
  if (has_host_video_ && !video_size.IsEmpty() && video_size != natural_size_) {
    natural_size_ = video_size;
    client_->SizeChanged();
    client_->DidPlayerSizeChange(natural_size_);
  }
  was_audible_ |= state.playing && state.audible;
  // Mirror host play/pause transitions into the element for MediaSession.
  // Only act on transitions so a browser-initiated pause (e.g. audio focus
  // loss) persists until the host player starts again.
  if (state.playing != host_playing_) {
    host_playing_ = state.playing;
    if (host_playing_) {
      client_->ResumePlayback();
    } else {
      client_->PausePlayback(PauseReason::kPauseRequestedInternally);
    }
  }
  // Also while paused, so the browser drops the media session once the host
  // player is gone.
  ReportMetadata();
}

void WasmWebMediaPlayer::OnVideoGeometryChange(
    const gfx::RectF& rect_f,
    gfx::mojom::blink::OverlayTransform /*transform*/,
    int32_t z_index) {
  // Matches StarboardRendererWrapper::OnVideoGeometryChange().
  const gfx::Rect rect = gfx::ToEnclosedRect(rect_f);
  UpdateWebPlayerBounds(
      {rect.x(), rect.y(), rect.width(), rect.height(), z_index});
}

void WasmWebMediaPlayer::ReportMetadata() {
  const bool has_audio = HasAudio() && was_audible_;
  const bool has_video = HasVideo();
  if (reported_has_audio_ == has_audio && reported_has_video_ == has_video) {
    return;
  }
  reported_has_audio_ = has_audio;
  reported_has_video_ = has_video;
  // kPersistent requests full audio focus and system media controls.
  client_->DidMediaMetadataChange(
      has_audio, has_video, media::AudioCodec::kUnknown,
      media::VideoCodec::kUnknown, media::MediaContentType::kPersistent,
      /*is_encrypted_media=*/false);
}

void WasmWebMediaPlayer::FinishLoad() {
  video_layer_ =
      cc::VideoLayer::Create(provider_.get(), media::VideoTransformation());
  video_layer_->SetContentsOpaque(true);
  // Register once `video_layer_` exists so replayed state can attach it.
  Register();
  base::WeakPtr<WasmWebMediaPlayer> weak_this = weak_this_;
  ready_state_ = kReadyStateHaveEnoughData;
  client_->ReadyStateChanged();
  if (!weak_this) {
    return;
  }
  network_state_ = kNetworkStateIdle;
  client_->NetworkStateChanged();
}

void WasmWebMediaPlayer::UpdateVideoLayer() {
  if (!video_layer_) {
    return;
  }
  client_->SetCcLayer(has_host_video_ ? video_layer_.get() : nullptr);
  client_->Repaint();
}

}  // namespace blink
