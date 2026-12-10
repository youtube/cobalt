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

#include "third_party/blink/renderer/modules/cobalt/wasm/wasm_web_media_player_impl.h"

#include <string.h>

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
#include "cobalt/media/service/video_geometry_setter_service.h"
#include "components/viz/common/frame_sinks/begin_frame_args.h"
#include "media/base/audio_codecs.h"
#include "media/base/media_content_type.h"
#include "media/base/video_codecs.h"
#include "media/base/video_frame.h"
#include "media/base/video_transformation.h"
#include "third_party/blink/public/platform/platform.h"
#include "third_party/blink/public/platform/task_type.h"
#include "third_party/blink/public/platform/web_media_player_client.h"
#include "third_party/blink/public/platform/web_media_player_source.h"
#include "third_party/blink/public/platform/web_string.h"
#include "third_party/blink/public/platform/web_time_range.h"
#include "third_party/blink/renderer/core/dom/document.h"
#include "third_party/blink/renderer/core/frame/local_frame.h"
#include "third_party/blink/renderer/core/html/media/html_media_element.h"
#include "third_party/blink/renderer/platform/media/media_player_client.h"
#include "third_party/blink/renderer/platform/media/player_id_generator.h"
#include "third_party/blink/renderer/platform/weborigin/kurl.h"
#include "third_party/blink/renderer/platform/wtf/text/wtf_string.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/geometry/rect_conversions.h"
#include "ui/gfx/geometry/rect_f.h"
#include "ui/gfx/overlay_transform.h"

namespace blink {

namespace {

// The fragment of the URL of an element that has a video surface id: the
// number follows.
constexpr char kVideoSurfaceFragmentPrefix[] = "cobalt-video-surface=";

// The natural size of the element until the host player says the size of
// its video. Only its aspect ratio matters: with the object-fit of the
// element, it places the hole within the element.
constexpr gfx::Size kDefaultNaturalSize(1920, 1080);

// The video surface id that `url` gives an element: the number N of a blob:
// URL whose fragment is "cobalt-video-surface=N". 0 if `url` is not such a
// URL, or if N is 0 or not a 32-bit unsigned number.
uint32_t VideoSurfaceIdFromUrl(const KURL& url) {
  if (!url.ProtocolIs("blob")) {
    return 0;
  }
  const String fragment = url.FragmentIdentifier().ToString();
  if (!fragment.StartsWith(kVideoSurfaceFragmentPrefix)) {
    return 0;
  }
  bool is_number = false;
  const unsigned video_surface_id =
      fragment.Substring(strlen(kVideoSurfaceFragmentPrefix))
          .ToUIntStrict(&is_number);
  return is_number ? video_surface_id : 0;
}

}  // namespace

// A hole for the overlay plane `overlay_plane_id`. The compositor tells the
// video geometry service where the hole is. The layer calls the provider on
// the compositor thread, where it is destroyed too.
class WasmWebMediaPlayerImpl::HoleFrameProvider final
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
std::unique_ptr<WebMediaPlayer> WasmWebMediaPlayerImpl::MaybeCreate(
    HTMLMediaElement& element,
    const WebMediaPlayerSource& source,
    WebMediaPlayerClient* client) {
  if (!source.IsURL()) {
    return nullptr;
  }
  const uint32_t video_surface_id =
      VideoSurfaceIdFromUrl(KURL(source.GetAsURL()));
  if (video_surface_id == 0) {
    return nullptr;
  }
  LocalFrame* frame = element.GetDocument().GetFrame();
  if (!frame || !frame->IsOutermostMainFrame()) {
    return nullptr;
  }
  scoped_refptr<base::SingleThreadTaskRunner> main_task_runner =
      element.GetDocument().GetTaskRunner(TaskType::kInternalMedia);
  // A process with no compositor thread composites on the main thread.
  scoped_refptr<base::SingleThreadTaskRunner> compositor_task_runner =
      Platform::Current()->CompositorThreadTaskRunner();
  if (!compositor_task_runner) {
    compositor_task_runner = main_task_runner;
  }
  return std::make_unique<WasmWebMediaPlayerImpl>(
      // An HTMLMediaElement is a MediaPlayerClient, as WebMediaPlayerBuilder
      // has it.
      static_cast<MediaPlayerClient*>(client), video_surface_id,
      std::move(main_task_runner), std::move(compositor_task_runner));
}

WasmWebMediaPlayerImpl::WasmWebMediaPlayerImpl(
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
  LOG(INFO) << "WasmWebMediaPlayerImpl: an element has the video surface id "
            << video_surface_id << ".";
}

WasmWebMediaPlayerImpl::~WasmWebMediaPlayerImpl() {
  // The registry calls the player no more. It comes first: the registry can
  // call the player on another thread until it has returned.
  Unregister();
  client_->SetCcLayer(nullptr);
  if (video_layer_) {
    video_layer_->StopUsingProvider();
  }
}

WebMediaPlayer::LoadTiming WasmWebMediaPlayerImpl::Load(
    LoadType,
    const WebMediaPlayerSource&,
    CorsMode,
    bool /*is_cache_disabled*/) {
  network_state_ = kNetworkStateLoading;
  // The video geometry service of the process tells the player where its
  // hole is. In a process without the service the player is told nothing.
  if (!geometry_receiver_.is_bound()) {
    cobalt::media::VideoGeometrySetterService::BindSubscriberInProcess(
        geometry_subscriber_.BindNewPipeAndPassReceiver(main_task_runner_));
    geometry_subscriber_->SubscribeToVideoGeometryChange(
        overlay_plane_id_,
        geometry_receiver_.BindNewPipeAndPassRemote(main_task_runner_),
        base::DoNothing());
  }
  main_task_runner_->PostTask(
      FROM_HERE,
      base::BindOnce(&WasmWebMediaPlayerImpl::FinishLoad, weak_this_));
  return kImmediate;
}

void WasmWebMediaPlayerImpl::Play() {
  paused_ = false;
  // The browser ignores the start of a player that it has no metadata for.
  ReportMetadata();
  client_->DidPlayerStartPlaying();
}

void WasmWebMediaPlayerImpl::Pause(PauseReason) {
  // The element calls this for every pause request, even while paused.
  if (paused_) {
    return;
  }
  paused_ = true;
  client_->DidPlayerPaused(/*stream_ended=*/false);
}

// The element plays nothing itself: what it is asked to do with its media
// does nothing, and does not reach the host player.
void WasmWebMediaPlayerImpl::Seek(double) {}
void WasmWebMediaPlayerImpl::SetRate(double) {}
void WasmWebMediaPlayerImpl::SetVolume(double) {}
void WasmWebMediaPlayerImpl::SetLatencyHint(double) {}
void WasmWebMediaPlayerImpl::SetPreservesPitch(bool) {}
void WasmWebMediaPlayerImpl::
    SetWasPlayedWithUserActivationAndHighMediaEngagement(bool) {}
void WasmWebMediaPlayerImpl::SetShouldPauseWhenFrameIsHidden(bool) {}
void WasmWebMediaPlayerImpl::OnRequestPictureInPicture() {}
void WasmWebMediaPlayerImpl::OnFrozen() {}
void WasmWebMediaPlayerImpl::SetVolumeMultiplier(double) {}
void WasmWebMediaPlayerImpl::SuspendForFrameClosed() {}
void WasmWebMediaPlayerImpl::Paint(cc::PaintCanvas*,
                                   const gfx::Rect&,
                                   cc::PaintFlags&) {}
void WasmWebMediaPlayerImpl::RecordAutoPictureInPictureInfo(
    const media::PictureInPictureEventsInfo::AutoPipInfo&) {}

WebTimeRanges WasmWebMediaPlayerImpl::Buffered() const {
  return {};
}

WebTimeRanges WasmWebMediaPlayerImpl::Seekable() const {
  return {};
}

bool WasmWebMediaPlayerImpl::SetSinkId(const WebString&,
                                       WebSetSinkIdCompleteCallback callback) {
  std::move(callback).Run(std::nullopt);
  return true;
}

// The tracks are those of the host player, as it said last. The element has
// none while it has no host player.
bool WasmWebMediaPlayerImpl::HasVideo() const {
  return has_host_video_;
}

bool WasmWebMediaPlayerImpl::HasAudio() const {
  return has_host_audio_;
}

gfx::Size WasmWebMediaPlayerImpl::NaturalSize() const {
  return natural_size_;
}

gfx::Size WasmWebMediaPlayerImpl::VisibleSize() const {
  return natural_size_;
}

bool WasmWebMediaPlayerImpl::Paused() const {
  return paused_;
}

bool WasmWebMediaPlayerImpl::Seeking() const {
  return false;
}

double WasmWebMediaPlayerImpl::Duration() const {
  return std::numeric_limits<double>::infinity();
}

double WasmWebMediaPlayerImpl::CurrentTime() const {
  // The media time stays with the guest, which asks its host player.
  return 0;
}

bool WasmWebMediaPlayerImpl::IsEnded() const {
  return false;
}

WebMediaPlayer::NetworkState WasmWebMediaPlayerImpl::GetNetworkState() const {
  return network_state_;
}

WebMediaPlayer::ReadyState WasmWebMediaPlayerImpl::GetReadyState() const {
  return ready_state_;
}

WebString WasmWebMediaPlayerImpl::GetErrorMessage() const {
  return {};
}

bool WasmWebMediaPlayerImpl::DidLoadingProgress() {
  return false;
}

bool WasmWebMediaPlayerImpl::WouldTaintOrigin() const {
  return false;
}

double WasmWebMediaPlayerImpl::MediaTimeForTimeValue(double time_value) const {
  return time_value;
}

unsigned WasmWebMediaPlayerImpl::DecodedFrameCount() const {
  return 0;
}

unsigned WasmWebMediaPlayerImpl::DroppedFrameCount() const {
  return 0;
}

uint64_t WasmWebMediaPlayerImpl::AudioDecodedByteCount() const {
  return 0;
}

uint64_t WasmWebMediaPlayerImpl::VideoDecodedByteCount() const {
  return 0;
}

bool WasmWebMediaPlayerImpl::PassedTimingAllowOriginCheck() const {
  return true;
}

bool WasmWebMediaPlayerImpl::HasAvailableVideoFrame() const {
  // The element shows its video, the hole, only while a host player has a
  // video to fill it.
  return has_host_video_;
}

bool WasmWebMediaPlayerImpl::HasReadableVideoFrame() const {
  return false;
}

scoped_refptr<media::VideoFrame>
WasmWebMediaPlayerImpl::GetCurrentFrameThenUpdate() {
  return nullptr;
}

std::optional<media::VideoFrame::ID> WasmWebMediaPlayerImpl::CurrentFrameId()
    const {
  return std::nullopt;
}

base::WeakPtr<WebMediaPlayer> WasmWebMediaPlayerImpl::AsWeakPtr() {
  return weak_this_;
}

int WasmWebMediaPlayerImpl::GetPlayerId() {
  return player_id_;
}

void WasmWebMediaPlayerImpl::OnHostPlayerStateChanged(
    const cobalt::wasm::WasmPlayerState& state) {
  if (!main_task_runner_->RunsTasksInCurrentSequence()) {
    // The thread of the host player, with the lock of the registry held:
    // nothing of the player is used here but what does not change after the
    // constructor.
    main_task_runner_->PostTask(
        FROM_HERE,
        base::BindOnce(&WasmWebMediaPlayerImpl::OnHostPlayerStateChanged,
                       weak_this_, state));
    return;
  }
  // The state of no host player, the default one, has no track, and nothing
  // plays in it.
  has_host_audio_ = state.has_audio;
  // The hole is there only while a host player has a video for it.
  if (state.has_video != has_host_video_) {
    has_host_video_ = state.has_video;
    LOG(INFO) << "WasmWebMediaPlayerImpl: the element has "
              << (has_host_video_ ? "a" : "no") << " video of a host player.";
    UpdateVideoLayer();
  }
  // With no video, or one whose size is not known, the element keeps the
  // size that it had.
  const gfx::Size video_size(state.video_width, state.video_height);
  if (has_host_video_ && !video_size.IsEmpty() && video_size != natural_size_) {
    natural_size_ = video_size;
    client_->SizeChanged();
    client_->DidPlayerSizeChange(natural_size_);
  }
  was_audible_ |= state.playing && state.audible;
  // The element plays and pauses with the host player, and reports that as
  // its own playback: Play() and Pause(). Only when the host player changes:
  // the browser can pause the element while the host player plays, as when
  // the app loses the audio focus, and the element then stays paused until
  // the host player next starts.
  if (state.playing != host_playing_) {
    host_playing_ = state.playing;
    if (host_playing_) {
      client_->ResumePlayback();
    } else {
      client_->PausePlayback(PauseReason::kPauseRequestedInternally);
    }
  }
  if (!paused_) {
    // The tracks of the host player have changed, or it was unmuted, while
    // it played.
    ReportMetadata();
  }
}

void WasmWebMediaPlayerImpl::OnVideoGeometryChange(
    const gfx::RectF& rect_f,
    gfx::OverlayTransform /*transform*/,
    int32_t z_index) {
  // The rect as StarboardRendererWrapper::OnVideoGeometryChange() makes it
  // for the player of a regular element.
  const gfx::Rect rect = gfx::ToEnclosedRect(rect_f);
  UpdateWebPlayerBounds(
      {rect.x(), rect.y(), rect.width(), rect.height(), z_index});
}

void WasmWebMediaPlayerImpl::ReportMetadata() {
  const bool has_audio = HasAudio() && was_audible_;
  const bool has_video = HasVideo();
  if (reported_has_audio_ == has_audio && reported_has_video_ == has_video) {
    return;
  }
  reported_has_audio_ = has_audio;
  reported_has_video_ = has_video;
  // kPersistent: the media session asks for the full audio focus, and the
  // system can control it.
  client_->DidMediaMetadataChange(
      has_audio, has_video, media::AudioCodec::kUnknown,
      media::VideoCodec::kUnknown, media::MediaContentType::kPersistent,
      /*is_encrypted_media=*/false);
}

void WasmWebMediaPlayerImpl::FinishLoad() {
  video_layer_ =
      cc::VideoLayer::Create(provider_.get(), media::VideoTransformation());
  video_layer_->SetContentsOpaque(true);
  // The player is made in full, and has its layer: the registry can call it
  // from here on. If a host player came first, OnHostPlayerStateChanged()
  // runs now, and the element gets the layer and the state of that player.
  Register();
  // The element has all that it will ever have.
  base::WeakPtr<WasmWebMediaPlayerImpl> weak_this = weak_this_;
  ready_state_ = kReadyStateHaveEnoughData;
  client_->ReadyStateChanged();
  if (!weak_this) {
    return;
  }
  network_state_ = kNetworkStateIdle;
  client_->NetworkStateChanged();
}

void WasmWebMediaPlayerImpl::UpdateVideoLayer() {
  if (!video_layer_) {
    // The player has not loaded yet, so it is not registered, and has no
    // host player.
    return;
  }
  client_->SetCcLayer(has_host_video_ ? video_layer_.get() : nullptr);
  client_->Repaint();
}

}  // namespace blink
