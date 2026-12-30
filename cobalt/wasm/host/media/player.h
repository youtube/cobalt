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

#ifndef COBALT_WASM_HOST_MEDIA_PLAYER_H_
#define COBALT_WASM_HOST_MEDIA_PLAYER_H_

#include <stddef.h>
#include <stdint.h>

#include <atomic>
#include <memory>
#include <string>
#include <vector>

#include "base/containers/circular_deque.h"
#include "base/containers/span.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "base/task/single_thread_task_runner.h"
#include "cobalt/wasm/gen/host/media_host.h"
#include "cobalt/wasm/gen/host/player_host.h"
#include "cobalt/wasm/host/core/wasm_env.h"
#include "cobalt/wasm/host/core/wasm_resource.h"
#include "cobalt/wasm/host/media/buffer_store.h"
#include "cobalt/wasm/host/media/player_registry.h"
#include "media/starboard/sbplayer_interface.h"
#include "starboard/drm.h"
#include "starboard/media.h"
#include "starboard/player.h"

namespace cobalt::wasm {

// Defined in player.cc: host copies of guest stream configs.
struct AudioStreamInfo;
struct VideoStreamInfo;

// Wraps an SbPlayer as a WasmResource. Tells the guest when a decoder needs
// data, and passes the samples that the guest then writes (backed by a
// BufferStore) to Starboard. It keeps no samples to feed later.
//
// Threading: all non-static methods run on the instance thread without a lock.
// Starboard callbacks (and PlayerRegistry bounds updates from the web player
// thread) post back to `task_runner_`; only `has_error_` is atomic.
//
// If `video_surface_id` is non-zero, registers with PlayerRegistry to pair
// with the matching <video> web player (reporting playback state and receiving
// bounds, which override guest SetBounds() once received). `video_surface_id`
// must be non-zero when video is present.
class Player final : public WasmResource,
                     public PlayerRegistry::HostPlayerClient {
 public:
  static constexpr WasmResourceType kType = WasmResourceType::kPlayer;

  // Returns COBALT_PLAYER_OUTPUT_MODE_INVALID if neither audio nor video has a
  // valid codec.
  static CobaltPlayerOutputMode GetPreferredOutputMode(
      SbDrmSystem sb_drm_system,
      const guest::CobaltMediaAudioStreamInfo& audio_stream_info,
      const guest::CobaltMediaVideoStreamInfo& video_stream_info,
      CobaltPlayerOutputMode output_mode);

  // Creates an SbPlayer. `output_mode` must already be validated as punch-out.
  // Reads guest strings/arrays during construction; if any read faults `env`
  // or SbPlayer creation fails, is_valid() is false and `error_message` says
  // why. Otherwise register with `env->AddResource()`.
  Player(const WasmEnvPtr& env,
         base::WeakPtr<BufferStore> store,
         SbDrmSystem sb_drm_system,
         uint32_t video_surface_id,
         const guest::CobaltMediaAudioStreamInfo& audio_stream_info,
         const guest::CobaltMediaVideoStreamInfo& video_stream_info,
         CobaltPlayerOutputMode output_mode,
         base::span<const guest::CobaltPlayerExperimentalFeature>
             experimental_features,
         CobaltPlayerDecoderStatusCallback decoder_status_callback,
         CobaltPlayerStatusCallback status_callback,
         CobaltPlayerErrorCallback error_callback,
         CobaltRuntimeErrorMessage* error_message);
  ~Player() override;

  // True if SbPlayerCreate() made a player, also after the player has reported
  // an error.
  bool is_valid() const { return SbPlayerIsValid(sb_player_); }

  // Starboard player operations (no-ops when is_valid() is false, or after the
  // player has reported an error).
  void Seek(int64_t seek_to_timestamp);
  void UpdateAudioStreamInfo(
      const guest::CobaltMediaAudioStreamInfo& stream_info);
  void UpdateVideoStreamInfo(
      const guest::CobaltMediaVideoStreamInfo& stream_info);
  // Each answers one decoder status report (RunDecoderStatus()) with one
  // Starboard write. They return COBALT_PLAYER_WRITE_RESULT_WRITTEN, or why
  // nothing was written: the player is then unchanged.
  CobaltPlayerWriteResult WriteAudioSamples(
      base::span<const guest::CobaltPlayerAudioSample> samples);
  CobaltPlayerWriteResult WriteVideoSamples(
      base::span<const guest::CobaltPlayerVideoSample> samples);
  CobaltPlayerWriteResult WriteEndOfStream(CobaltMediaType media_type);
  // Returns 0 if the player has no such track.
  uint32_t GetMaximumNumberOfSamplesPerWrite(CobaltMediaType media_type) const;
  // Ignored once the paired web player has supplied bounds.
  void SetBounds(int32_t z_index,
                 int32_t x,
                 int32_t y,
                 int32_t width,
                 int32_t height);
  // Clamps rate to [0, 16] and volume to [0, 1]; ignores NaN.
  bool SetPlaybackRate(double playback_rate);
  void SetVolume(double volume);
  // Fills `info` with zeros if is_valid() is false, or after an error.
  void GetInfo(CobaltPlayerInfo* info);

 private:
  // What Starboard still reads after the write of a sample, until
  // OnSbDeallocateSample(): its buffer, and its side data (empty if the sample
  // has none).
  struct WrittenSample {
    scoped_refptr<BufferStore::Buffer> buffer;
    std::vector<uint8_t> side_data;
  };

  // WasmResource: destroys SbPlayer early so it tears down before DrmSystem.
  void OnWasmEnvShutdown() override;

  // PlayerRegistry::HostPlayerClient: may be called on any thread.
  void OnWebPlayerBoundsChanged(const WasmPlayerBounds& bounds) override;

  void PublishPlayerState();
  void DestroySbPlayer();

  // Starboard callbacks (arbitrary threads). Post to `task_runner_`;
  // OnSbPlayerError() also sets `has_error_` and drops all but the first error.
  // An error that SbPlayerCreate() reports for the player it does not make is
  // kept in `creation_error_message_` instead.
  static void OnSbDecoderStatus(SbPlayer sb_player,
                                void* context,
                                SbMediaType type,
                                SbPlayerDecoderState state,
                                int ticket);
  static void OnSbPlayerStatus(SbPlayer sb_player,
                               void* context,
                               SbPlayerState state,
                               int ticket);
  static void OnSbPlayerError(SbPlayer sb_player,
                              void* context,
                              SbPlayerError error,
                              const char* message);
  static void OnSbDeallocateSample(SbPlayer sb_player,
                                   void* context,
                                   const void* sample_buffer);

  // Instance-thread handlers. Guest callbacks in RunDecoderStatus()/
  // RunStatus()/RunError() may destroy `this`, so no member may be touched
  // after Run().
  void RunDecoderStatus(SbMediaType type, int ticket);
  void HandleDeallocateSample(const void* sample_buffer);
  void RunStatus(SbPlayerState state, int ticket);
  void RunError(SbPlayerError error, const std::string& message);

  const scoped_refptr<base::SingleThreadTaskRunner> task_runner_;
  const base::WeakPtr<BufferStore> store_;
  const CobaltPlayerDecoderStatusCallback decoder_status_callback_;
  const CobaltPlayerStatusCallback status_callback_;
  const CobaltPlayerErrorCallback error_callback_;
  const raw_ptr<::media::SbPlayerInterface> sb_player_interface_;
  SbPlayer sb_player_ = kSbPlayerInvalid;
  // Latched true on the first Starboard error.
  std::atomic<bool> has_error_{false};
  // Why SbPlayerCreate() made no player: it says so through OnSbPlayerError(),
  // on the instance thread, before it returns. Only the constructor reads it.
  std::string creation_error_message_;
  // Current seek ticket; callbacks with stale tickets are ignored.
  int ticket_ = SB_PLAYER_INITIAL_TICKET;
  // Cached state published to the paired web player.
  double playback_rate_ = 1.0;
  double volume_ = 1.0;
  int video_width_ = 0;
  int video_height_ = 0;
  bool is_placed_by_web_player_ = false;
  // True from kSbPlayerStatePresenting until kSbPlayerStateEndOfStream (stays
  // true across preroll after a seek). Combined with `playback_rate_ > 0` and
  // `!has_error_` to report playing state to the web player.
  bool has_presented_ = false;
  // The stream info of the samples written from now on. Non-null iff the
  // player was created with that track; fixed for the SbPlayer's lifetime.
  std::unique_ptr<AudioStreamInfo> audio_stream_info_;
  std::unique_ptr<VideoStreamInfo> video_stream_info_;
  // True once the end of the stream is written, until the next Seek().
  bool audio_has_eos_ = false;
  bool video_has_eos_ = false;
  // True from a Starboard request for data, for the current seek ticket, until
  // the guest answers it with a write. Starboard takes one write per request.
  bool audio_needs_data_ = false;
  bool video_needs_data_ = false;
  // The most samples that Starboard takes in one write: at least 1, or 0 if
  // the player has no such track.
  uint32_t audio_max_samples_per_write_ = 0;
  uint32_t video_max_samples_per_write_ = 0;
  // The samples that Starboard has not deallocated yet, in the order of the
  // writes. Starboard deallocates the samples of a track mostly in that order.
  // A buffer that is in flight more than once (e.g., written again after a
  // seek before Starboard deallocates the earlier write) has one entry for
  // each write.
  base::circular_deque<WrittenSample> audio_written_samples_;
  base::circular_deque<WrittenSample> video_written_samples_;
  // Initialized before SbPlayerCreate() so Starboard and registry threads can
  // safely copy it (WeakPtrFactory::GetWeakPtr() is not thread-safe).
  base::WeakPtr<Player> weak_this_;
  base::WeakPtrFactory<Player> weak_factory_{this};
};

}  // namespace cobalt::wasm

#endif  // COBALT_WASM_HOST_MEDIA_PLAYER_H_
