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

#ifndef THIRD_PARTY_BLINK_RENDERER_MODULES_COBALT_WASM_WASM_WEB_MEDIA_PLAYER_H_
#define THIRD_PARTY_BLINK_RENDERER_MODULES_COBALT_WASM_WASM_WEB_MEDIA_PLAYER_H_

#include <stdint.h>

#include <memory>
#include <optional>

#include "base/memory/raw_ptr.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "base/task/sequenced_task_runner.h"
#include "base/task/single_thread_task_runner.h"
#include "base/unguessable_token.h"
#include "cobalt/media/service/mojom/video_geometry_setter.mojom-blink.h"
#include "cobalt/wasm/host/media/player_registry.h"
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

// WebMediaPlayer for a <video> element paired with a Wasm host player by
// `video_surface_id` (via setVideoSurfaceId() and
// cobalt::wasm::PlayerRegistry).
//
// Plays no media of its own. Instead it attaches a punch-through video hole
// while the host player has video, subscribes to hole geometry via Mojo to
// forward bounds to the host player, and mirrors host playback state (tracks,
// natural size, playing/audible) back to the element for MediaSession and audio
// focus. Element controls (pause, seek, volume) do not affect the host player,
// and CurrentTime() stays 0.
//
// Lives on the Blink main thread; OnHostPlayerStateChanged() may be called from
// any thread and posts back to the main thread.
class WasmWebMediaPlayer final
    : public WebMediaPlayer,
      public cobalt::wasm::PlayerRegistry::WebPlayerClient,
      public cobalt::media::mojom::blink::VideoGeometryChangeClient {
 public:
  // Returns nullptr for non-outermost-main-frame elements so subframes cannot
  // claim another document's video surface.
  static std::unique_ptr<WebMediaPlayer> Create(HTMLMediaElement& element,
                                                WebMediaPlayerClient* client);

  // `video_surface_id` must be non-zero.
  WasmWebMediaPlayer(
      MediaPlayerClient* client,
      uint32_t video_surface_id,
      scoped_refptr<base::SingleThreadTaskRunner> main_task_runner,
      scoped_refptr<base::SingleThreadTaskRunner> compositor_task_runner);
  WasmWebMediaPlayer(const WasmWebMediaPlayer&) = delete;
  WasmWebMediaPlayer& operator=(const WasmWebMediaPlayer&) = delete;
  ~WasmWebMediaPlayer() override;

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
  // Provides a static video-hole frame to `video_layer_` on the compositor
  // thread.
  class HoleFrameProvider;

  // cobalt::wasm::PlayerRegistry::WebPlayerClient:
  // Called on any thread; hops to `main_task_runner_` if needed.
  void OnHostPlayerStateChanged(
      const cobalt::wasm::WasmPlayerState& state) override;

  // cobalt::media::mojom::blink::VideoGeometryChangeClient:
  void OnVideoGeometryChange(const gfx::RectF& rect_f,
                             gfx::mojom::blink::OverlayTransform transform,
                             int32_t z_index) override;

  // Reports audio/video metadata to the browser. Audio is only reported once
  // playback has been audible, matching WebMediaPlayerImpl so muted playback
  // does not take audio focus.
  void ReportMetadata();

  // Completes Load() asynchronously and registers with PlayerRegistry.
  void FinishLoad();

  // Attaches or detaches `video_layer_` based on `has_host_video_`.
  void UpdateVideoLayer();

  const raw_ptr<MediaPlayerClient> client_;
  const scoped_refptr<base::SingleThreadTaskRunner> main_task_runner_;
  // Identifies this player's video hole in Viz.
  const base::UnguessableToken overlay_plane_id_ =
      base::UnguessableToken::Create();
  // Used and destroyed on the compositor thread.
  const std::unique_ptr<HoleFrameProvider, base::OnTaskRunnerDeleter> provider_;
  scoped_refptr<cc::VideoLayer> video_layer_;
  mojo::Remote<cobalt::media::mojom::blink::VideoGeometryChangeSubscriber>
      geometry_subscriber_;
  mojo::Receiver<cobalt::media::mojom::blink::VideoGeometryChangeClient>
      geometry_receiver_{this};
  gfx::Size natural_size_;
  NetworkState network_state_ = kNetworkStateEmpty;
  ReadyState ready_state_ = kReadyStateHaveNothing;
  bool paused_ = true;
  // Frame-unique ID used by the browser to track this player.
  const int player_id_;
  // Last state reported by the paired host player.
  bool has_host_audio_ = false;
  bool has_host_video_ = false;
  bool host_playing_ = false;
  // Latched true once the host player plays with volume > 0.
  bool was_audible_ = false;
  // Last metadata sent by ReportMetadata().
  std::optional<bool> reported_has_audio_;
  std::optional<bool> reported_has_video_;
  // Cached for thread-safe copies in OnHostPlayerStateChanged().
  base::WeakPtr<WasmWebMediaPlayer> weak_this_;
  base::WeakPtrFactory<WasmWebMediaPlayer> weak_factory_{this};
};

}  // namespace blink

#endif  // THIRD_PARTY_BLINK_RENDERER_MODULES_COBALT_WASM_WASM_WEB_MEDIA_PLAYER_H_
