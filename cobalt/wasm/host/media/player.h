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
#include <optional>
#include <string>
#include <unordered_map>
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

// Defined in player.cc: host copies of guest stream configs and queued samples.
struct AudioStreamInfo;
struct VideoStreamInfo;
struct AudioSampleInfo;
struct VideoSampleInfo;

// Per-track sample queue (audio or video) tracking stream-info changes,
// pending samples, and in-flight samples awaiting Starboard deallocation.
template <typename StreamInfo, typename SampleInfo>
class PlayerStream {
 public:
  explicit PlayerStream(StreamInfo stream_info);
  PlayerStream(const PlayerStream&) = delete;
  PlayerStream& operator=(const PlayerStream&) = delete;
  ~PlayerStream();

  bool has_eos() const { return has_eos_; }

  void UpdateStreamInfo(StreamInfo stream_info);
  void AddSample(std::unique_ptr<SampleInfo> sample);
  void ReachEndOfStream();

  // Drops queued samples and EOS while preserving the latest stream info and
  // in-flight Starboard samples.
  void Reset();

  // Moves up to `max_count` pending samples sharing the same stream info into
  // `infos` and retains them until DeallocateSample(). Returned pointers into
  // `runs_` remain valid until the next mutating call.
  void TakeSamples(size_t max_count, std::vector<SbPlayerSampleInfo>* infos);

  // Releases one in-flight sample for `sample_buffer`. Returns false if not
  // owned by this stream.
  bool DeallocateSample(const void* sample_buffer);

 private:
  // Consecutive queued samples sharing a single stream info.
  struct Run {
    StreamInfo stream_info;
    base::circular_deque<std::unique_ptr<SampleInfo>> samples;
  };

  // In-flight samples sharing the same buffer address (e.g., if resubmitted
  // after a seek before Starboard deallocates the earlier write). Because
  // Starboard identifies deallocations only by buffer address, all entries
  // stay alive until every write for that address has been returned.
  struct WrittenSamples {
    std::vector<std::unique_ptr<SampleInfo>> samples;
    size_t returned_count = 0;
  };

  // Always non-empty. New samples append to back(); TakeSamples() drains
  // front().
  base::circular_deque<Run> runs_;
  bool has_eos_ = false;
  // Keyed by sample buffer address as returned in OnSbDeallocateSample().
  std::unordered_map<const void*, WrittenSamples> written_samples_;
};

// Wraps an SbPlayer as a WasmResource. Queues guest-written samples (backed by
// a BufferStore) and feeds Starboard when its decoders request data.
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
  // or SbPlayer creation fails, is_valid() is false. Otherwise register with
  // `env->AddResource()`.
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
         CobaltPlayerErrorCallback error_callback);
  ~Player() override;

  bool is_valid() const { return SbPlayerIsValid(sb_player_) && !has_error_; }

  // Starboard player operations (no-ops when is_valid() is false).
  void Seek(int64_t seek_to_timestamp);
  void UpdateAudioStreamInfo(
      const guest::CobaltMediaAudioStreamInfo& stream_info);
  void UpdateVideoStreamInfo(
      const guest::CobaltMediaVideoStreamInfo& stream_info);
  // Reports a player error and stops on the first invalid sample.
  void WriteAudioSamples(
      base::span<const guest::CobaltPlayerAudioSample> samples);
  void WriteVideoSamples(
      base::span<const guest::CobaltPlayerVideoSample> samples);
  void WriteEndOfStream(CobaltMediaType media_type);
  // Ignored once the paired web player has supplied bounds.
  void SetBounds(int32_t z_index,
                 int32_t x,
                 int32_t y,
                 int32_t width,
                 int32_t height);
  // Clamps rate to [0, 16] and volume to [0, 1]; ignores NaN.
  bool SetPlaybackRate(double playback_rate);
  void SetVolume(double volume);
  // Fills `info` with zeros if is_valid() is false.
  void GetInfo(CobaltPlayerInfo* info);

 private:
  // WasmResource: destroys SbPlayer early so it tears down before DrmSystem.
  void OnWasmEnvShutdown() override;

  // PlayerRegistry::HostPlayerClient: may be called on any thread.
  void OnWebPlayerBoundsChanged(const WasmPlayerBounds& bounds) override;

  void PublishPlayerState();
  void DestroySbPlayer();

  // Feeds pending samples or EOS to any stream awaiting data from Starboard.
  void WritePendingSamples();

  // Starboard callbacks (arbitrary threads). Post to `task_runner_`;
  // OnSbPlayerError() also sets `has_error_` and drops all but the first error.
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

  // Instance-thread handlers. Guest callbacks in RunStatus()/RunError() may
  // destroy `this`, so no member may be touched after Run().
  void HandleDecoderStatus(SbMediaType type, int ticket);
  void HandleDeallocateSample(const void* sample_buffer);
  void RunStatus(SbPlayerState state, int ticket);
  void RunError(SbPlayerError error, const std::string& message);

  // Marks `has_error_` and posts RunError() so the guest callback runs after
  // the current import returns. No-op if an error was already reported.
  void ReportError(const std::string& message);

  const scoped_refptr<base::SingleThreadTaskRunner> task_runner_;
  const base::WeakPtr<BufferStore> store_;
  // Currently unused: Player feeds Starboard decoders directly from its queues.
  const CobaltPlayerDecoderStatusCallback decoder_status_callback_;
  const CobaltPlayerStatusCallback status_callback_;
  const CobaltPlayerErrorCallback error_callback_;
  const raw_ptr<::media::SbPlayerInterface> sb_player_interface_;
  SbPlayer sb_player_ = kSbPlayerInvalid;
  // Latched true on the first Starboard or host-detected error.
  std::atomic<bool> has_error_{false};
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
  // Present iff the player was created with that track; fixed for the
  // SbPlayer's lifetime.
  std::optional<PlayerStream<AudioStreamInfo, AudioSampleInfo>> audio_stream_;
  std::optional<PlayerStream<VideoStreamInfo, VideoSampleInfo>> video_stream_;
  // Set when Starboard requests data for the current seek ticket.
  bool audio_needs_data_ = false;
  bool video_needs_data_ = false;
  size_t audio_max_samples_per_write_ = 1;
  size_t video_max_samples_per_write_ = 1;
  // Initialized before SbPlayerCreate() so Starboard and registry threads can
  // safely copy it (WeakPtrFactory::GetWeakPtr() is not thread-safe).
  base::WeakPtr<Player> weak_this_;
  base::WeakPtrFactory<Player> weak_factory_{this};
};

}  // namespace cobalt::wasm

#endif  // COBALT_WASM_HOST_MEDIA_PLAYER_H_
