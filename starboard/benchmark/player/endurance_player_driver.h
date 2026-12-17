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

#ifndef STARBOARD_BENCHMARK_PLAYER_ENDURANCE_PLAYER_DRIVER_H_
#define STARBOARD_BENCHMARK_PLAYER_ENDURANCE_PLAYER_DRIVER_H_

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "starboard/common/result.h"
#include "starboard/media.h"
#include "starboard/player.h"
#include "starboard/shared/starboard/player/video_dmp_reader.h"
#include "starboard/shared/starboard/thread_checker.h"
#include "starboard/testing/fake_graphics_context_provider.h"

namespace starboard {

// Drives an SbPlayer for the endurance and stress tests: creates it from .dmp
// files, feeds it samples (burst or paced) until it presents, seeks it, runs
// timed playback and mid-playback video switches, and waits for player states.
// All waits on player callbacks are bounded and report failures through their
// return values (missing testdata .dmp files are reported the same way, while
// corrupt ones still fail fast via VideoDmpReader's SB_CHECKs).
//
// Lifetime and ownership: Instantiated by the endurance test for a run or a
// concurrent worker. Owns its FakeGraphicsContextProvider (unless given a
// shared one), any SbPlayer created via CreatePlayer()/InitializePlayer(), and
// all cached VideoDmpReader instances, destroying the player in DestroyPlayer()
// or on destruction and the readers on destruction.
//
// Threading model: Thread-affine; all public non-static methods must be called
// on the construction thread (enforced by |thread_checker_|). Registered
// SbPlayer callbacks may arrive on any thread and synchronize through |mutex_|.
//
// TODO(b/541298090): Much of this duplicates SbPlayerTestFixture and the
// helpers in starboard/nplb/player_test_util.* and
// starboard/nplb/player_creation_param_helpers.*. Move the shared parts into a
// library under starboard/testing/ that both nplb and the player tests use.
class EndurancePlayerDriver {
 public:
  // Monotonic clock used for phase timings and bounded waits.
  using Clock = std::chrono::steady_clock;

  enum class InitResult {
    kOk,
    kOutputModeNotSupported,
    kFailed,
  };

  enum class PhaseResult {
    kOk,
    kOutputModeNotSupported,
    kFailed,
    kDeadlineExceeded,
  };

  enum class FeedResult {
    kPresenting,
    kError,
    kStalled,
    kDeadlineExceeded,
  };

  enum class ColorMetadataMode {
    kDefault,
    kHdr10,
    kBt601,
    kAbrBt709Bt601,
  };

  // Default upper bound for the waits on player callbacks. Hitting it means
  // that the player has stalled, so the benchmark should report an error
  // rather than hang.
  static constexpr Clock::duration kDefaultTimeout = std::chrono::seconds(5);

  // Timestamps recorded by InitializePlayer(). |created| and |initialized| are
  // only set if the corresponding step succeeded; |initialized| is recorded
  // inside the status callback, like the presenting time.
  struct InitializeTimes {
    Clock::time_point create_start;
    std::optional<Clock::time_point> created;
    std::optional<Clock::time_point> initialized;
  };

  // The first error reported by the player through its error callback.
  struct PlayerError {
    SbPlayerError error;
    std::string message;
  };

  enum class PlaybackStatus {
    kOk,
    // The player reported an error through its error callback.
    kError,
    // For the timeout passed to Play(), the media time did not advance, the
    // player made no callback although a stream with samples still to come
    // was written less than 2 s ahead of the media time, or it did not
    // present again after a loop seek.
    kStalled,
  };

  // What Play() observed. All fields are set whatever |status| is.
  struct PlaybackResult {
    PlaybackStatus status = PlaybackStatus::kOk;
    // Wall time spent in Play(), including the loop seeks.
    Clock::duration wall = Clock::duration::zero();
    // Media time played, summed over the loops: the change of the
    // |current_media_timestamp| of SbPlayerGetInfo() from the start of Play(),
    // or from the moment the player presented again after a loop seek, to the
    // end of the loop. The player extrapolates that timestamp between its
    // periodic updates, so each end of each loop is off by up to one update
    // period, in either direction.
    std::chrono::microseconds media_advanced{0};
    // Number of times playback was restarted from 0.
    int loops = 0;
    // Number of video frames of the clip whose timestamps lie in the media
    // time played, summed over the loops: the frames the player was due to
    // show. Its ends are as inexact as those of |media_advanced|.
    int total_video_frames = 0;
    // Increase of the |dropped_video_frames| of SbPlayerGetInfo() during
    // Play().
    int dropped_video_frames = 0;
    // Increase of the |total_video_frames| of SbPlayerGetInfo() during
    // Play(): the video samples written to the player. A player that takes
    // many samples ahead (a whole short clip on Android) is given most of a
    // pass before the pass is played, even before Play() is called, so this
    // says how the player was fed and not how much it played.
    int written_video_frames = 0;
    // Media time and wall time over the steady spans of the loops, and the
    // number of such spans. A steady span lies inside one loop: it starts at
    // the first read of the media time made at least |kSteadySpanStartGuard|
    // after the media time of the loop was first seen to move, and ends at
    // the last read made while
    // the media time was at least |kSteadySpanEndGuard| before the end of
    // the clip (or at the last read of Play()). It contains no seek, no
    // start of the audio sink and no wait at the end of the media, so
    // |steady_media| / |steady_wall| is the rate of the player's clock,
    // stalls in mid-playback included. Spans shorter than |kMinSteadySpan|
    // are not counted. Each end of a span is a media time the player
    // extrapolates with the monotonic clock since its last update (every
    // 200 ms), so it is off by (1 - true rate) times the age of that update.
    std::chrono::microseconds steady_media{0};
    Clock::duration steady_wall = Clock::duration::zero();
    int steady_spans = 0;
    // The slope of the least-squares line of media time over wall time
    // through all reads of a span (about 20 a second), averaged over the
    // spans by their wall time; not set without a span. It depends less on
    // the error of single reads than the quotient of the ends does.
    std::optional<double> steady_rate;
    // The largest distance of a read from the line of its span. A clock that
    // runs evenly, at whatever rate, stays near the line; a stall in
    // mid-playback moves the reads away from it by a good part of its length.
    std::chrono::microseconds steady_max_residual{0};
    // Increase of the |dropped_video_frames| of SbPlayerGetInfo() over the
    // first |kEarlyDropWindow| of Play(); not set if Play() ended sooner.
    std::optional<int> early_dropped_video_frames;
    // Number of in-player ABR video clip switches performed during Play().
    int video_switches = 0;
    // True when a video stream was loaded during Play().
    bool has_video = false;
    // Video samples written with timestamp >= seek target across all played
    // passes in Play(), including preroll of each pass (excludes pre-seek
    // decode-only frames from earlier keyframes).
    int pass_written_video_frames = 0;
    // Total video samples deallocated via SbPlayerDeallocateSampleFunc across
    // preroll and active playback of all played passes (excluding pre-seek
    // decode-only frames, seek flushes, and teardown). On Android MediaCodec,
    // an InputBuffer is deallocated only after MediaCodec supplies a free input
    // buffer and QueueInputBuffer() succeeds, so this tracks hardware decoder
    // consumption in both punch_out and decode_to_texture modes.
    int consumed_video_frames = 0;
    // Subset of |consumed_video_frames| deallocated during preroll before the
    // active playback window opened for each pass.
    int consumed_video_frames_preroll = 0;
    // Subset of |consumed_video_frames| deallocated during active playback
    // windows inside Play().
    int consumed_video_frames_play = 0;
    // Sum across played passes of min(pass_due, pass_consumed_total), bounding
    // each pass at its due frames so excess preroll/pipeline buffering in one
    // pass cannot mask a stalled subsequent pass or dropped frames.
    int effective_consumed_video_frames = 0;
  };

  // Configuration for in-player ABR video resolution switching during Play().
  // Leaving |video_files| empty or |switch_every| <= 0 disables switching.
  struct VideoSwitchConfig {
    // Cyclic list of same-codec video DMP clips to switch among.
    std::vector<std::string> video_files;
    // Media-time interval between switches during Play().
    Clock::duration switch_every = Clock::duration::zero();
  };

  static constexpr Clock::duration kEarlyDropWindow = std::chrono::seconds(1);

  // How samples are handed to the player. The default hands them over as
  // fast as the player asks, which no network does; with it, a player that
  // prepares its decoders while it waits for data looks no faster than one
  // that does not.
  struct FeedModel {
    // No sample is written until this long after each seek, the one that
    // starts a player included.
    Clock::duration first_write_delay = Clock::duration::zero();
    // If positive, the largest number of samples in one write of a stream.
    int samples_per_write = 0;
    // The shortest time between two writes of the same stream. With
    // |samples_per_write| this sets the rate of each stream, which has to
    // stay above its rate of playback or the player starves.
    Clock::duration write_interval = Clock::duration::zero();
  };

  // Applies to the writes made from now on, by FeedUntilPresenting() and
  // Play().
  void SetFeedModel(const FeedModel& feed_model) { feed_model_ = feed_model; }

  // Configures optional in-player ABR video switching for players created from
  // now on. Must be called when no player is active.
  void SetVideoSwitchConfig(const VideoSwitchConfig& config);

  // Preloads and validates all initial and switch video DMP clips: verifies
  // that every file loads with video samples and at least one keyframe, that
  // |output_mode| is supported for each, that all video clips share the same
  // SbMediaVideoCodec (required by MediaCodecVideoDecoder), and that each
  // initial clip produces a switch ladder of at least 2 clips. When
  // |clear_after_validation| is true, each clip's sample buffers are freed
  // immediately after validating it while keeping only its ~1 KB stream spec.
  // An empty |audio_file| means no audio stream. On failure, the error says
  // which clip is at fault.
  Result<void> ValidateVideoSwitchClips(
      std::string_view audio_file,
      const std::vector<std::string>& initial_videos,
      const std::vector<std::string>& switch_videos,
      SbPlayerOutputMode output_mode,
      bool clear_after_validation = false);

  static constexpr Clock::duration kSteadySpanStartGuard =
      std::chrono::seconds(1);
  static constexpr std::chrono::microseconds kSteadySpanEndGuard =
      std::chrono::seconds(1);
  static constexpr Clock::duration kMinSteadySpan = std::chrono::seconds(2);

  // Tag selecting deferred FakeGraphicsContextProvider binding so callers
  // waiting in the background on a start trigger avoid allocating EGL/PBuffer
  // memory until after the trigger fires.
  struct DeferGraphicsContextProvider {};

  explicit EndurancePlayerDriver(
      FakeGraphicsContextProvider* shared_graphics_context_provider = nullptr);
  explicit EndurancePlayerDriver(DeferGraphicsContextProvider);
  ~EndurancePlayerDriver();

  // Binds an externally owned FakeGraphicsContextProvider after construction
  // with DeferGraphicsContextProvider. Must be called when no player is active
  // and before CreatePlayerOnly() / InitializePlayer().
  void SetSharedGraphicsContextProvider(FakeGraphicsContextProvider* provider);

  // Frees all cached VideoDmpReader buffers (releasing sample payloads and
  // 1 MiB file-cache buffers) while keeping lightweight stream creation specs
  // (~1 KB per clip) so CreatePlayerOnly(..., /*defer_sample_load=*/true) can
  // still call SbPlayerCreate() immediately without filesystem I/O. Must not be
  // called while a player exists.
  void ClearLoadedDmpFiles();

  // Copies cached lightweight stream creation specs from |other| without
  // loading any DMP sample payloads.
  void CopyCachedCreationSpecsFrom(const EndurancePlayerDriver& other);

  // Loads and caches the audio and video DMP files (an empty name means no
  // stream of that type) and selects them as the active files, reusing any
  // file that was already loaded on this helper. Cached files stay in memory
  // across DestroyPlayer() and subsequent LoadDmpFiles() calls so switching
  // between preloaded clips does not touch the filesystem. Fails if a file
  // cannot be found or has no samples of its type. Must not be called while a
  // player exists, as the player may still reference samples of the loaded
  // files.
  Result<void> LoadDmpFiles(std::string_view audio_file,
                            std::string_view video_file);

  // Loads the active player's DMP sample payloads (and ABR switch ladder if
  // configured) after CreatePlayerOnly(..., /*defer_sample_load=*/true) and
  // strictly before WaitInitializedAndStartZeroSeek() writes any samples, so
  // DMP loading overlaps with asynchronous MediaCodec creation on the player
  // worker thread.
  Result<void> EnsureDmpFilesLoadedForActivePlayer(std::string_view audio_file,
                                                   std::string_view video_file);

  // Returns true if |output_mode| is supported for the loaded DMP files.
  bool IsOutputModeSupportedForDmpFiles(SbPlayerOutputMode output_mode);

  // Returns the playable duration of the active DMP files, or the shorter of
  // audio and video when both are loaded.
  std::chrono::microseconds GetDuration() const;

  // Initializes the player with specific audio and video DMP files (an empty
  // name means no stream of that type), loading them with LoadDmpFiles()
  // first. If the player was created but did not initialize, it is left for
  // DestroyPlayer() (or the destructor), so that the caller can time its
  // destruction.
  InitResult InitializePlayer(std::string_view audio_file,
                              std::string_view video_file,
                              SbPlayerOutputMode output_mode);

  // Phase 1 of InitializePlayer(): resets callback state, loads DMP files (or
  // reuses cached lightweight creation specs when |defer_sample_load| is true),
  // verifies output mode support, and calls SbPlayerCreate(), setting |player_|
  // and the |create_start| and |created| of initialize_times() without
  // waiting for kSbPlayerStateInitialized. Used by stress
  // abort_phase=creating and low-RSS start triggers.
  PhaseResult CreatePlayerOnly(std::string_view audio_file,
                               std::string_view video_file,
                               SbPlayerOutputMode output_mode,
                               bool defer_sample_load = false);

  // Phase 2 of InitializePlayer(): waits for kSbPlayerStateInitialized (bounded
  // by |timeout| and optional wall-clock |hard_deadline|), records the
  // |initialized| of initialize_times(), and calls Seek(0) +
  // SbPlayerSetPlaybackRate(1.0).
  // Returns kDeadlineExceeded without logging an error if |hard_deadline| is
  // reached before initialization completes and no player error occurred.
  PhaseResult WaitInitializedAndStartZeroSeek(
      Clock::duration timeout = kDefaultTimeout,
      std::optional<Clock::time_point> hard_deadline = std::nullopt);

  // The timestamps of the creation steps of the last player: reset by
  // CreatePlayerOnly() and filled in by it and by
  // WaitInitializedAndStartZeroSeek().
  const InitializeTimes& initialize_times() const { return initialize_times_; }

  // Safely destroys the player, if any.
  void DestroyPlayer();

  // Detaches and returns the active SbPlayer handle without calling
  // SbPlayerDestroy(). The caller takes ownership of destroying the returned
  // handle (potentially on another thread) and MUST keep this helper alive
  // until SbPlayerDestroy() returns because callbacks still reference |this|.
  SbPlayer DetachPlayer();

  // Signals an active Play() (and any loop-seek preroll inside it) to stop
  // promptly without treating the stop as a stall. Thread-safe; may be called
  // from any thread while this helper is alive.
  void RequestStopPlayback();

  // Sets the Starboard experimental features (key and integer value pairs) for
  // the players created from now on; the constructor sets none.
  // SbPlayerCreate() reads the features of the calling thread, so this must be
  // called on the thread that initializes the players. Starboard ignores keys
  // it does not know. Returns false if the platform does not support
  // experimental features.
  bool SetExperimentalFeatures(const std::map<std::string, int64_t>& features);

  // Sets the maximum video resolution of the players created from now on by
  // the calling thread, through the player settings extension, as the media
  // pipeline does for a `max_video_resolution` it is given (for example
  // "width=1920; height=1920"); an empty string clears it. Returns false if
  // the platform has no such setting.
  bool SetMaxVideoResolution(const std::string& max_video_resolution);

  void SetColorMetadataMode(ColorMetadataMode mode) {
    color_metadata_mode_ = mode;
  }

  // Returns the first error reported by the current player, if any.
  std::optional<PlayerError> GetPlayerError();

  // Returns true if |creation_param.output_mode| is supported by the platform
  // for |creation_param|.
  static bool IsOutputModeSupported(
      const SbPlayerCreationParam& creation_param);

  // Feeds audio/video samples on demand (and polls SbPlayerGetCurrentFrame() in
  // decode-to-texture mode) until kSbPlayerStatePresenting is received for the
  // current ticket; GetPresentingTime() then gives the time it arrived.
  // Returns false if the player reports an error or stalls for |timeout|.
  bool FeedUntilPresenting(Clock::duration timeout = kDefaultTimeout);

  // Like FeedUntilPresenting(), but also enforces an optional wall-clock
  // |hard_deadline| that is not pushed out by sample writes, returning
  // FeedResult::kDeadlineExceeded if |hard_deadline| expires without a player
  // error or kSbPlayerStatePresenting.
  FeedResult FeedUntilPresentingWithDeadline(
      Clock::duration timeout = kDefaultTimeout,
      std::optional<Clock::time_point> hard_deadline = std::nullopt);

  // The timestamp recorded inside the status callback when
  // kSbPlayerStatePresenting arrived for the current ticket. Only to be
  // called after FeedUntilPresenting() or FeedUntilPresentingWithDeadline()
  // reported that the player presents, and before the next seek.
  Clock::time_point GetPresentingTime();

  // Waits for the primary stream (video if loaded, otherwise audio) to request
  // data for the current ticket and writes a single sample batch (plus one
  // audio batch if audio also requested data and is ready), returning without
  // waiting for kSbPlayerStatePresenting. Used by stress abort_phase=preroll
  // and abort_phase=seeking.
  PhaseResult FeedFirstBatchOnly(
      Clock::duration timeout = kDefaultTimeout,
      std::optional<Clock::time_point> hard_deadline = std::nullopt);

  // Plays the presenting player for |duration| of wall time, feeding samples on
  // demand (and polling SbPlayerGetCurrentFrame() in decode-to-texture mode).
  // When the media time reaches GetDuration(), or the player reports
  // kSbPlayerStateEndOfStream, playback restarts from 0 with a seek that is fed
  // until the player presents again; these seeks go through PrepareSeek(), so
  // they also advance the kAbrBt709Bt601 color alternation. Returns early if
  // the player reports an error, or if for |timeout| the media time does not
  // advance, the player makes no callback while a stream with samples still
  // to come is written less than 2 s ahead of the media time, or it does not
  // present after a loop seek. The media time is extrapolated by the player,
  // so a player that has stopped working is only noticed once the media time
  // has caught up with what was written, or, if all input of a loop is
  // written, at the next loop seek.
  // |on_progress|,
  // if set, is called on this thread each time round the feed loop, i.e. at
  // least every 50 ms while the SbPlayer calls made here keep returning.
  PlaybackResult Play(Clock::duration duration,
                      const std::function<void()>& on_progress = nullptr,
                      Clock::duration timeout = kDefaultTimeout);

  // Prepares a seek by resetting DMP reader indices and returning the next
  // ticket. The caller then calls SbPlayerSeek() itself so that it can time it.
  int PrepareSeek(std::chrono::microseconds seek_time);

  // Waits for the player to reach |state| for |ticket|.
  // Returns false if the player reports an error or the timeout expires.
  bool WaitForPlayerState(SbPlayerState state,
                          int ticket,
                          Clock::duration timeout = kDefaultTimeout);

  SbPlayer GetPlayer() const { return player_; }

  SbWindow GetWindow() { return graphics_context_provider_->window(); }
  SbDecodeTargetGraphicsContextProvider* GetDecoderTargetProvider() {
    return graphics_context_provider_->decoder_target_provider();
  }

 private:
  static void DeallocateSampleCallback(SbPlayer player,
                                       void* context,
                                       const void* sample_buffer);
  static void DecoderStatusCallback(SbPlayer player,
                                    void* context,
                                    SbMediaType type,
                                    SbPlayerDecoderState state,
                                    int ticket);
  static void PlayerStatusCallback(SbPlayer player,
                                   void* context,
                                   SbPlayerState state,
                                   int ticket);
  static void PlayerErrorCallback(SbPlayer player,
                                  void* context,
                                  SbPlayerError error,
                                  const char* message);

  struct LoadedDmp;
  struct PlayState;

  // Which streams to write now. Decided under |mutex_|.
  struct WriteDecision {
    bool audio = false;
    bool video = false;
    // The earliest time at which a stream that wants data, but that the feed
    // model holds back, may be written; time_point::max() if none is held.
    Clock::time_point held_until = Clock::time_point::max();
  };

  Result<void> LoadDmpFilesInternal(std::string_view audio_file,
                                    std::string_view video_file);
  // Return the loaded file, loading and caching it first if it is not yet.
  Result<LoadedDmp*> LoadAudioDmp(std::string_view audio_file);
  Result<LoadedDmp*> LoadVideoDmp(std::string_view video_file);
  // Fills in what is kept about the video samples of |dmp|: their timestamps
  // in presentation order, the first keyframe and the frame duration.
  static void IndexVideoSamples(LoadedDmp* dmp);
  Result<void> SetupVideoSwitchClips(std::string_view audio_file,
                                     std::string_view video_file);
  // Not set if the spec of a file is not cached.
  std::optional<SbPlayerCreationParam> GetCreationParamFromCachedSpecs(
      std::string_view audio_file,
      std::string_view video_file,
      SbPlayerOutputMode output_mode) const;
  // Clears what is kept about the previous player.
  void ResetStateForNewPlayer();
  bool ConfigureExperimentalFeaturesForCurrentThread(
      const std::map<std::string, int64_t>& features) const;
  SbMediaColorMetadata ApplyColorMetadataOverride(
      const SbMediaColorMetadata& base) const;
  SbPlayerCreationParam GetCreationParamForDmpFiles(
      SbPlayerOutputMode output_mode);
  // Decides which streams to write at |now|. A stream is only written if it
  // is allowed, loaded, not at its end, and asked for by the player. Requires
  // |mutex_| to be held.
  WriteDecision DecideWritesLocked(Clock::time_point now,
                                   bool audio_allowed,
                                   bool video_allowed) const;
  // Waits for a callback of the player, but no longer than until the earliest
  // of the given times. |lock| holds |mutex_|.
  void WaitForFeedEvent(
      std::unique_lock<std::mutex>* lock,
      Clock::time_point deadline,
      Clock::time_point held_until,
      std::optional<Clock::time_point> hard_deadline,
      std::optional<Clock::time_point> next_decode_target_poll);
  // The steps of Play(). The ones that return bool return false when Play()
  // has to end, having set the status in |state| if that is a failure.
  // Waits until there is something to write or to look at.
  bool WaitForPlayWork(PlayState* state);
  // Reads the media time and checks that the player is still at work.
  bool ReadPlayProgress(PlayState* state, Clock::duration timeout);
  // Adds the video frames of the pass that ends to the result.
  void CommitVideoPass(PlayState* state, int pass_due);
  // Ends the current loop and seeks back to 0 for the next one.
  bool RestartPlayLoop(PlayState* state, Clock::duration timeout);
  PlaybackResult FinishPlay(PlayState* state);
  void Seek(std::chrono::microseconds seek_time);
  void WriteSamples(SbMediaType type);
  void WriteSwitchedVideoSamples(int max_samples);
  bool IsAtCleanVideoReorderBoundary() const;
  void PerformVideoSwitch();
  bool IsStopPlaybackRequested();
  // The earliest time at which the feed model allows a write of |type|.
  Clock::time_point NextWriteTime(SbMediaType type) const;
  void PumpDecodeTarget();
  size_t FindAudioStartIndex(std::chrono::microseconds target_time);
  size_t FindVideoStartIndex(std::chrono::microseconds target_time);
  // Returns the number of video frames of the active clip with a timestamp in
  // [start_time, end_time).
  int CountVideoFramesBetween(std::chrono::microseconds start_time,
                              std::chrono::microseconds end_time) const;

  struct CachedAudioSpec {
    AudioStreamInfo stream_info;
    std::string mime;
  };

  struct CachedVideoSpec {
    VideoStreamInfo stream_info;
    std::string mime;
    SbMediaVideoCodec codec = kSbMediaVideoCodecNone;
  };

  struct LoadedDmp {
    std::unique_ptr<VideoDmpReader> reader;
    std::string mime;
    // For video: the timestamps of all frames, in presentation order.
    std::vector<std::chrono::microseconds> video_timestamps;
    // For video: first keyframe index (npos if none), nominal frame duration,
    // minimum raw timestamp from |first_keyframe_index| onward, and size.
    size_t first_keyframe_index = std::string::npos;
    std::chrono::microseconds frame_duration{33'333};
    std::chrono::microseconds min_raw_timestamp_from_keyframe{0};
    int frame_width = 0;
    int frame_height = 0;
  };

  struct SwitchClip {
    std::string name;
    LoadedDmp* dmp = nullptr;
  };

  ThreadChecker thread_checker_;
  std::unique_ptr<FakeGraphicsContextProvider> owned_graphics_context_provider_;
  FakeGraphicsContextProvider* graphics_context_provider_ = nullptr;

  // Accessed only on |thread_checker_|.
  SbPlayer player_ = kSbPlayerInvalid;
  SbPlayerOutputMode output_mode_ = kSbPlayerOutputModeInvalid;

  InitializeTimes initialize_times_;

  // Keyed by file name; std::less<> allows lookups by std::string_view.
  std::map<std::string, CachedAudioSpec, std::less<>> cached_audio_specs_;
  std::map<std::string, CachedVideoSpec, std::less<>> cached_video_specs_;
  std::map<std::string, LoadedDmp, std::less<>> loaded_audio_dmps_;
  std::map<std::string, LoadedDmp, std::less<>> loaded_video_dmps_;
  VideoDmpReader* audio_reader_ = nullptr;
  VideoDmpReader* video_reader_ = nullptr;
  LoadedDmp* active_video_dmp_ = nullptr;
  // Point into |loaded_*_dmps_| and are referenced by creation parameters.
  const std::string* audio_mime_ = nullptr;
  const std::string* video_mime_ = nullptr;
  const std::vector<std::chrono::microseconds>* video_timestamps_ = nullptr;

  size_t next_audio_sample_index_ = 0;
  size_t next_video_sample_index_ = 0;

  bool audio_eos_written_ = false;
  bool video_eos_written_ = false;
  FeedModel feed_model_;
  VideoSwitchConfig video_switch_config_;
  std::vector<SwitchClip> active_switch_clips_;
  bool video_switch_enabled_ = false;
  bool video_switch_in_playback_ = false;
  std::chrono::microseconds video_switch_every_{0};
  size_t initial_switch_index_ = 0;
  size_t active_switch_index_ = 0;
  std::chrono::microseconds video_timestamp_offset_{0};
  std::chrono::microseconds last_seek_time_{0};
  size_t video_frames_written_since_seek_ = 0;
  size_t segment_frames_written_ = 0;
  std::chrono::microseconds segment_max_raw_ts_ =
      std::chrono::microseconds::min();
  std::chrono::microseconds next_switch_media_time_{0};
  std::chrono::microseconds playback_media_time_{0};
  Clock::time_point playback_start_time_;
  int playback_video_switches_ = 0;
  std::vector<std::chrono::microseconds> written_video_timestamps_;
  // The earliest time at which the feed model allows the next write: of any
  // stream after a seek, and of each stream after its last write.
  Clock::time_point feed_not_before_;
  Clock::time_point next_audio_write_;
  Clock::time_point next_video_write_;
  // Highest timestamp written to each stream since the last seek; video
  // samples are written in decoding order, so this is not the last one.
  std::chrono::microseconds last_written_audio_time_{0};
  std::chrono::microseconds last_written_video_time_{0};
  ColorMetadataMode color_metadata_mode_ = ColorMetadataMode::kDefault;
  int seek_color_phase_ = 0;
  bool initial_seek_pending_ = false;

  // Thread synchronization and callback state tracking. All the state below is
  // guarded by |mutex_|, and every callback state change is signalled through
  // |condition_variable_|.
  std::mutex mutex_;
  std::condition_variable condition_variable_;

  int ticket_ = SB_PLAYER_INITIAL_TICKET;
  std::set<SbPlayerState> received_player_states_;
  std::optional<Clock::time_point> initialized_time_;
  std::optional<Clock::time_point> presenting_time_;

  // Number of decoder and player status callbacks for the current ticket.
  int64_t callback_count_ = 0;

  bool audio_needs_data_ = false;
  bool video_needs_data_ = false;

  struct PendingVideoSample {
    int ticket = SB_PLAYER_INITIAL_TICKET;
    // True when the sample's presentation timestamp is at or after the pass's
    // seek target (excludes pre-seek keyframe-to-target decode-only frames).
    bool count_for_pass = true;
  };

  enum class VideoCountPhase {
    kNone,
    kPreroll,
    kPlayback,
  };

  // Video sample buffers currently owned by the player (keyed by sample buffer
  // pointer in FIFO order per pointer, because looped/wrapped clips reuse the
  // same DMP buffer addresses). Used by DeallocateSampleCallback() to identify
  // video samples and exclude audio, pre-seek decode-only, and flushed samples.
  std::unordered_map<const void*, std::deque<PendingVideoSample>>
      pending_video_samples_;
  std::chrono::microseconds current_seek_time_{0};
  VideoCountPhase video_count_phase_ = VideoCountPhase::kNone;
  int pass_written_video_frames_ = 0;
  int pass_consumed_preroll_video_frames_ = 0;
  int pass_consumed_play_video_frames_ = 0;

  bool error_occurred_ = false;
  bool stop_playback_requested_ = false;
  std::optional<PlayerError> player_error_;
};

}  // namespace starboard

#endif  // STARBOARD_BENCHMARK_PLAYER_ENDURANCE_PLAYER_DRIVER_H_
