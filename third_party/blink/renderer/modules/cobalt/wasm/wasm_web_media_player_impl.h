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

#ifndef THIRD_PARTY_BLINK_RENDERER_MODULES_COBALT_WASM_WASM_WEB_MEDIA_PLAYER_IMPL_H_
#define THIRD_PARTY_BLINK_RENDERER_MODULES_COBALT_WASM_WASM_WEB_MEDIA_PLAYER_IMPL_H_

#include <stdint.h>

#include <memory>
#include <optional>

#include "base/memory/raw_ptr.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "base/task/sequenced_task_runner.h"
#include "base/task/single_thread_task_runner.h"
#include "base/unguessable_token.h"
#include "cobalt/media/service/mojom/video_geometry_setter.mojom.h"
#include "cobalt/wasm/host/media/wasm_player_registry.h"
#include "mojo/public/cpp/bindings/receiver.h"
#include "mojo/public/cpp/bindings/remote.h"
#include "third_party/blink/public/platform/web_media_player.h"
#include "ui/gfx/geometry/size.h"

namespace cc {
class VideoLayer;
}  // namespace cc

namespace blink {

class HTMLMediaElement;
class MediaPlayerClient;
class WebMediaPlayerClient;
class WebMediaPlayerSource;

// The web player of a <video> element that shows the video of a Wasm host
// player: a player that a guest module of the Cobalt Wasm IDL makes, with
// create() of player.widl. The app gives the element and the host player the
// same number, the video surface id, and the two are paired by it, through
// the player registry of //cobalt/wasm: the player is a WebPlayerClient. The
// element gets its number in its URL: a blob: URL whose fragment is
// "cobalt-video-surface=N" gives it the number N.
//
// The web player plays nothing. It puts a video hole where the element is,
// for as long as a host player has a video for it, and tells the host player
// where the hole is. The video geometry service of the process tells it that,
// as it tells a StarboardRenderer where the hole of a regular element is: the
// player is the client of the service for its hole. Cobalt runs in a single
// process, and the player needs that: in a process without the service, the
// host player is told no bounds.
//
// The web player gives the element what the host player says of the
// playback: its tracks, the size of the video, and whether it plays and can
// be heard, which is what the media session of the browser follows. Nothing
// goes from the element to the host player but the bounds: a pause of the
// element, or its volume, does not reach it. The time of the element stays 0.
//
// The player lives on the main thread. The player registry calls
// OnHostPlayerStateChanged() on the thread of a host player: the function
// then only posts itself to the main thread.
class WasmWebMediaPlayerImpl final
    : public WebMediaPlayer,
      public cobalt::wasm::WasmPlayerRegistry::WebPlayerClient,
      public cobalt::media::mojom::VideoGeometryChangeClient {
 public:
  // The web player of `element` if the URL of `source` gives it a video
  // surface id, and null if not: the element then gets a regular web player.
  // Only an element of the top-level document gets one, so that an embedded
  // frame can't take the video of another document. `client` is `element`,
  // as the player talks to it.
  static std::unique_ptr<WebMediaPlayer> MaybeCreate(
      HTMLMediaElement& element,
      const WebMediaPlayerSource& source,
      WebMediaPlayerClient* client);

  // `video_surface_id` is not 0. `main_task_runner` is that of the thread
  // where the player lives, and `compositor_task_runner` that of the thread
  // where the video layer asks for the frame of the hole.
  WasmWebMediaPlayerImpl(
      MediaPlayerClient* client,
      uint32_t video_surface_id,
      scoped_refptr<base::SingleThreadTaskRunner> main_task_runner,
      scoped_refptr<base::SingleThreadTaskRunner> compositor_task_runner);
  WasmWebMediaPlayerImpl(const WasmWebMediaPlayerImpl&) = delete;
  WasmWebMediaPlayerImpl& operator=(const WasmWebMediaPlayerImpl&) = delete;
  ~WasmWebMediaPlayerImpl() override;

  // WebMediaPlayer:
  LoadTiming Load(LoadType,
                  const WebMediaPlayerSource&,
                  CorsMode,
                  bool is_cache_disabled) override;
  void Play() override;
  void Pause(PauseReason) override;
  void Seek(double seconds) override;
  void SetRate(double) override;
  void SetVolume(double) override;
  void SetLatencyHint(double seconds) override;
  void SetPreservesPitch(bool) override;
  void SetWasPlayedWithUserActivationAndHighMediaEngagement(bool) override;
  void SetShouldPauseWhenFrameIsHidden(bool) override;
  void OnRequestPictureInPicture() override;
  WebTimeRanges Buffered() const override;
  WebTimeRanges Seekable() const override;
  void OnFrozen() override;
  bool SetSinkId(const WebString& sink_id,
                 WebSetSinkIdCompleteCallback) override;
  bool HasVideo() const override;
  bool HasAudio() const override;
  gfx::Size NaturalSize() const override;
  gfx::Size VisibleSize() const override;
  bool Paused() const override;
  bool Seeking() const override;
  double Duration() const override;
  double CurrentTime() const override;
  bool IsEnded() const override;
  NetworkState GetNetworkState() const override;
  ReadyState GetReadyState() const override;
  WebString GetErrorMessage() const override;
  bool DidLoadingProgress() override;
  bool WouldTaintOrigin() const override;
  double MediaTimeForTimeValue(double time_value) const override;
  unsigned DecodedFrameCount() const override;
  unsigned DroppedFrameCount() const override;
  uint64_t AudioDecodedByteCount() const override;
  uint64_t VideoDecodedByteCount() const override;
  bool PassedTimingAllowOriginCheck() const override;
  void SetVolumeMultiplier(double) override;
  void SuspendForFrameClosed() override;
  bool HasAvailableVideoFrame() const override;
  bool HasReadableVideoFrame() const override;
  void Paint(cc::PaintCanvas*, const gfx::Rect&, cc::PaintFlags&) override;
  scoped_refptr<media::VideoFrame> GetCurrentFrameThenUpdate() override;
  std::optional<media::VideoFrame::ID> CurrentFrameId() const override;
  base::WeakPtr<WebMediaPlayer> AsWeakPtr() override;
  void RecordAutoPictureInPictureInfo(
      const media::PictureInPictureEventsInfo::AutoPipInfo&) override;
  int GetPlayerId() override;

 private:
  // Gives the video layer its one frame: the hole.
  class HoleFrameProvider;

  // cobalt::wasm::WasmPlayerRegistry::WebPlayerClient: the host player has
  // said its state, or there is no host player any more: `state` is then the
  // default one. The registry calls it on any thread: on another thread than
  // the main one, it only posts itself to the main thread.
  void OnHostPlayerStateChanged(
      const cobalt::wasm::WasmPlayerState& state) override;

  // cobalt::media::mojom::VideoGeometryChangeClient: the compositor has put
  // the hole at `rect_f`.
  void OnVideoGeometryChange(const gfx::RectF& rect_f,
                             gfx::OverlayTransform transform,
                             int32_t z_index) override;

  // Tells the browser whether the playback has video, and whether it counts
  // as one with audio. As with WebMediaPlayerImpl, it does once it has
  // played unmuted, so that a muted playback takes no audio focus.
  void ReportMetadata();

  // The second half of Load(), in a task of its own. It registers the
  // player.
  void FinishLoad();

  // Gives the element the layer of the hole if a host player has a video
  // for it, and takes it away if none has: the element then shows nothing.
  void UpdateVideoLayer();

  const raw_ptr<MediaPlayerClient> client_;
  const scoped_refptr<base::SingleThreadTaskRunner> main_task_runner_;
  // The overlay plane of the hole: what the compositor names the hole by
  // when it says where it is. Each player has its own, as each regular
  // player has (media::VideoOverlayFactory).
  const base::UnguessableToken overlay_plane_id_ =
      base::UnguessableToken::Create();
  // Used and destroyed on the compositor thread.
  const std::unique_ptr<HoleFrameProvider, base::OnTaskRunnerDeleter> provider_;
  scoped_refptr<cc::VideoLayer> video_layer_;
  mojo::Remote<cobalt::media::mojom::VideoGeometryChangeSubscriber>
      geometry_subscriber_;
  mojo::Receiver<cobalt::media::mojom::VideoGeometryChangeClient>
      geometry_receiver_{this};
  // Until the host player says the size of its video, a size whose aspect
  // ratio is a common one.
  gfx::Size natural_size_;
  NetworkState network_state_ = kNetworkStateEmpty;
  ReadyState ready_state_ = kReadyStateHaveNothing;
  bool paused_ = true;
  // The browser keys the player of the element by this id, so it is unique
  // in the frame, as that of WebMediaPlayerImpl is.
  const int player_id_;
  // The tracks of the host player, as it said last: HasAudio() and
  // HasVideo(). The hole is there while it has a video. The default state,
  // that of no host player, has no track.
  bool has_host_audio_ = false;
  bool has_host_video_ = false;
  // Whether the host player plays, as it said last.
  bool host_playing_ = false;
  // Whether the host player has played with a volume above 0.
  bool was_audible_ = false;
  // What ReportMetadata() reported last, if anything.
  std::optional<bool> reported_has_audio_;
  std::optional<bool> reported_has_video_;
  // Set in the constructor, and the same from then on:
  // OnHostPlayerStateChanged() copies it on the thread of a host player. A
  // weak pointer may be copied on any thread. The factory may not be asked
  // for one there.
  base::WeakPtr<WasmWebMediaPlayerImpl> weak_this_;
  base::WeakPtrFactory<WasmWebMediaPlayerImpl> weak_factory_{this};
};

}  // namespace blink

#endif  // THIRD_PARTY_BLINK_RENDERER_MODULES_COBALT_WASM_WASM_WEB_MEDIA_PLAYER_IMPL_H_
