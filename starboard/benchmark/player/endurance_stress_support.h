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

#ifndef STARBOARD_BENCHMARK_PLAYER_ENDURANCE_STRESS_SUPPORT_H_
#define STARBOARD_BENCHMARK_PLAYER_ENDURANCE_STRESS_SUPPORT_H_

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace starboard {

// 2^64 divided by the golden ratio: an odd number with well-mixed bits, used
// as a seed and as a mask that changes the contents of memory.
inline constexpr uint64_t kGoldenRatio64 = 0x9e3779b97f4a7c15ULL;

// One step of the xorshift64 pseudo-random generator, with its usual shifts.
// Used for busy work and for memory contents that do not compress, not where
// the quality of the numbers matters. |state| must not be 0.
inline uint64_t XorShift64(uint64_t state) {
  state ^= state << 13;
  state ^= state >> 7;
  state ^= state << 17;
  return state;
}

enum class AbortPhase {
  kNone,
  kCreating,
  kInitialized,
  kPreroll,
  kSeeking,
  kCycle,
};

// The values of the `status` column of the CSV: how an iteration ended. The
// host tools that read the CSV know these names, so changing one changes the
// contract with them.
inline constexpr char kStatusOk[] = "ok";
// The player reported an error although the iteration had got through.
inline constexpr char kStatusError[] = "error";
// A step of the iteration failed.
inline constexpr char kStatusLoadFailed[] = "load_failed";
inline constexpr char kStatusOutputModeNotSupported[] =
    "output_mode_not_supported";
inline constexpr char kStatusCreateFailed[] = "create_failed";
inline constexpr char kStatusInitializeFailed[] = "initialize_failed";
inline constexpr char kStatusPresentingFailed[] = "presenting_failed";
inline constexpr char kStatusSeekFailed[] = "seek_failed";
inline constexpr char kStatusPlaybackError[] = "playback_error";
inline constexpr char kStatusPlaybackStalled[] = "playback_stalled";
inline constexpr char kStatusPlaybackVideoStalled[] = "playback_video_stalled";
inline constexpr char kStatusTriggerTimeout[] = "trigger_timeout";
// The test ended the iteration on purpose (--endurance_abort_phase,
// --endurance_present_timeout_ms), or the video surface was taken away.
inline constexpr char kStatusAbortedCreating[] = "aborted_creating";
inline constexpr char kStatusAbortedInitialized[] = "aborted_initialized";
inline constexpr char kStatusAbortedPreroll[] = "aborted_preroll";
inline constexpr char kStatusAbortedSeeking[] = "aborted_seeking";
inline constexpr char kStatusAbandoned[] = "abandoned";
inline constexpr char kStatusSeekAbandoned[] = "seek_abandoned";
inline constexpr char kStatusSurfaceLost[] = "surface_lost";
// The second player of --endurance_concurrent_mode failed.
inline constexpr char kStatusHolderError[] = "holder_error";
inline constexpr char kStatusOverlapError[] = "overlap_error";
// Appended to the name of a step that did not return, e.g. "destroy_hung".
inline constexpr char kStatusHungSuffix[] = "_hung";

// The values of the `stress_action` column of the CSV: what the test did to
// the iteration on purpose. Also part of the contract with the host tools.
inline constexpr char kActionAbortCreating[] = "abort_creating";
inline constexpr char kActionAbortInitialized[] = "abort_initialized";
inline constexpr char kActionAbortPreroll[] = "abort_preroll";
inline constexpr char kActionAbortSeeking[] = "abort_seeking";
inline constexpr char kActionRetryBurst[] = "retry_burst";
inline constexpr char kActionAbandonTimeout[] = "abandon_timeout";
inline constexpr char kActionSeekZero[] = "seek_zero";

// Returns the `stress_action` of an abort in |phase|, or an empty string for
// the phases that abort nothing.
const char* AbortActionName(AbortPhase phase);

// Returns true if |status| is one the test brought about on purpose, or the
// loss of the video surface.
bool IsExpectedStressStatus(std::string_view status);

// Returns true if |status| is that of an iteration aborted in mid-phase.
bool IsAbortedStatus(std::string_view status);

// Matches Android Starboard's video-surface-unavailable errors raised when the
// test activity is in the background (`player_create.cc`,
// `media_codec_video_decoder.cc` and, for the ExoPlayer based player,
// `exoplayer_bridge.cc`), so they are reported as an expected `surface_lost`
// status rather than a codec failure, whichever player is in use.
bool IsSurfaceLostErrorMessage(std::string_view message);

// Mode 3 (--endurance_seek_zero_every): gates Seek(0) on the iteration index
// (`iteration % seek_zero_every == 0`) on the first seek of that iteration, so
// `--seeks 1 --seek-zero-every 5` seeks to 0 on every 5th iteration rather than
// on every iteration.
bool ShouldForceZeroSeek(int seek_zero_every, int iteration, int seek_index);

struct StressIterationPlan {
  bool in_retry_burst = false;
  bool skip_gap = false;
  AbortPhase effective_abort = AbortPhase::kNone;
  int effective_abort_delay_ms = 0;
  std::string initial_stress_action;
};

// Tracks inter-iteration stress state for Mode 1 (mid-phase aborts) and Mode 2
// (abandon + next-iteration 0 ms-gap retry bursts).
//
// Contract for `--endurance_abandon_retries=K`:
//   - Retries consume up to the next K iterations of `options.iterations` with
//     `0 ms` gap (`stress_action = "retry_burst"` unless overridden by
//     `"abandon_timeout"`).
//   - Any `"abandoned"` or `"seek_abandoned"` iteration ALWAYS forces a `0 ms`
//     gap before the very next iteration, even when `K == 0` or when the Kth
//     retry itself also abandons.
//   - Mid-phase aborts (`--endurance_abort_phase`) are suppressed while
//     `in_retry_burst` is true so retry iterations test startup recovery.
//   - A retry iteration finishing with `"ok"` clears any remaining burst count.
class StressIterationController {
 public:
  StressIterationPlan PlanIteration(int iteration,
                                    AbortPhase configured_abort,
                                    int abort_delay_ms,
                                    int abort_every);

  void OnIterationEnd(std::string_view status,
                      bool in_retry_burst,
                      int abandon_retries);

  int retry_burst_remaining() const { return retry_burst_remaining_; }

 private:
  // One abort of --endurance_abort_phase=cycle, with the delay it uses when
  // --endurance_abort_delay_ms is not set.
  struct CycleStep {
    AbortPhase phase;
    int default_delay_ms;
  };
  // The last step aborts nothing, so every fifth player of a cycle is left
  // to start up.
  static constexpr CycleStep kAbortCycle[] = {
      {AbortPhase::kCreating, 0}, {AbortPhase::kPreroll, 0},
      {AbortPhase::kPreroll, 25}, {AbortPhase::kSeeking, 10},
      {AbortPhase::kNone, 0},
  };

  bool force_zero_gap_next_ = false;
  int retry_burst_remaining_ = 0;
  int abort_sequence_ = 0;
};

// Reads MemAvailable from /proc/meminfo in kB, or nullopt if unavailable.
std::optional<int64_t> ReadProcMemAvailableKb();

// Holds resident anonymous pages filled with a non-zero PRNG pattern for the
// duration of the test (Stress Mode 5), stopping early or shedding chunks if
// /proc/meminfo MemAvailable drops below |kMemAvailableFloorKb| (200 MiB), and
// periodically touching one word per 4 KiB page outside player timing spans.
class MemoryBallast {
 public:
  using MemAvailableReader = std::function<std::optional<int64_t>()>;

  static constexpr int64_t kMemAvailableFloorKb = 200 * 1024;
  static constexpr int kMaxChunkMb = 16;
  static constexpr size_t kPageBytes = 4096;

  explicit MemoryBallast(
      int requested_mb,
      MemAvailableReader avail_reader = ReadProcMemAvailableKb);

  MemoryBallast(const MemoryBallast&) = delete;
  MemoryBallast& operator=(const MemoryBallast&) = delete;

  ~MemoryBallast();

  // Called once after each iteration's player teardown and memory sample
  // (outside all player/CPU timing spans). Releases chunks if MemAvailable
  // fell below `kMemAvailableFloorKb` after codecs/surfaces allocated, and
  // touches one 64-bit word per 4 KiB page on a rotating slice of chunks so all
  // remaining ballast stays resident in physical RAM across long runs.
  // Returns the number of MiB shed during this maintenance step.
  int Maintain(std::optional<int64_t> current_avail_kb);

  int allocated_mb() const { return allocated_mb_; }
  size_t chunk_count() const { return chunks_.size(); }
  bool stopped_at_floor() const { return stopped_at_floor_; }
  std::optional<int64_t> last_seen_avail_kb() const;
  int mmap_errno() const { return mmap_errno_; }

  uint64_t ReadPageWordForTest(size_t chunk_index, size_t page_index) const;

 private:
  struct Chunk {
    void* ptr = nullptr;
    size_t bytes = 0;
    int mb = 0;
  };

  MemAvailableReader avail_reader_;
  std::vector<Chunk> chunks_;
  int allocated_mb_ = 0;
  bool stopped_at_floor_ = false;
  std::optional<int64_t> last_seen_avail_kb_;
  int mmap_errno_ = 0;
  size_t retouch_cursor_ = 0;
  volatile uint64_t sink_ = 0;
};

// The clips an iteration switches among, in order and cyclically, and the
// index of the one it starts on.
struct VideoSwitchLadder {
  std::vector<std::string> clips;
  size_t start_index = 0;
};

// Builds the cyclic ABR resolution-switch ladder for an iteration starting
// with |initial_video| and configured with |switch_videos|.
// - If |initial_video| appears in |switch_videos| at index k, the ladder is
//   |switch_videos| and starts at k, so playback begins on |initial_video|
//   and switches to (k + 1) % N, (k + 2) % N, ...
// - Otherwise |initial_video| is put in front: [initial_video,
//   switch_videos...], starting at 0.
VideoSwitchLadder BuildVideoSwitchLadder(
    std::string_view initial_video,
    const std::vector<std::string>& switch_videos);

// Estimates the nominal video frame duration from presentation-ordered
// timestamps, falling back to |fallback_fps| or 30 fps (33,333 us).
std::chrono::microseconds ComputeClipFrameDuration(
    const std::vector<std::chrono::microseconds>& sorted_timestamps,
    int fallback_fps);

// Where a switched or wrapped video clip continues the stream.
struct MonotonicTimestampOffset {
  // Added to the raw timestamps of the clip.
  std::chrono::microseconds offset{0};
  // The presentation timestamp its starting keyframe gets.
  std::chrono::microseconds next_start_pts{0};
};

// Computes the timestamp offset to add to raw timestamps of a switched/wrapped
// video clip so that every frame from its starting keyframe onward has
// presentation timestamp strictly greater than |last_written_video_time|.
MonotonicTimestampOffset ComputeMonotonicTimestampOffset(
    std::chrono::microseconds last_written_video_time,
    std::chrono::microseconds prev_frame_duration,
    std::chrono::microseconds next_clip_min_raw_ts);

// Returns true when the current decoding-order position is a safe boundary at
// which to splice in a new clip's keyframe without orphaning pending B-frames
// whose presentation timestamps precede an already-written reference frame.
bool IsCleanReorderBoundary(bool has_next_sample,
                            std::chrono::microseconds next_raw_ts,
                            bool next_is_key_frame,
                            std::chrono::microseconds segment_max_raw_ts);

// Bounds video write-ahead during preroll when in-player ABR switching is
// armed, so preroll supplies well over Android's 8-frame preroll threshold
// without dumping an entire short clip into MediaCodec before Play() starts.
std::chrono::microseconds ComputeSwitchPrerollRunway(
    std::chrono::microseconds switch_every);

// Carries the unelapsed portion of the current ABR switch interval across an
// audio-bounded loop Seek(0) so short audio clips do not suppress switches or
// stretch the interval across loop boundaries.
std::chrono::microseconds ComputeNextSwitchMediaTimeAfterLoop(
    std::chrono::microseconds next_switch_media_time,
    std::chrono::microseconds prev_loop_media_time,
    std::chrono::microseconds switch_every,
    std::chrono::microseconds new_loop_start_time);

// Concurrent two-decoder stress mode (--endurance_concurrent_mode).
// Default is kNone (single serialized player).
enum class ConcurrentMode {
  kNone,
  kHolder,
  kOverlap,
};

struct OverlapSchedule {
  // True when overlap_ms < 0: destroy player N on a background thread
  // concurrently with creating player N+1 on the main thread.
  bool concurrent_destroy = false;
  // Delay on the main thread after the background teardown thread enters
  // SbPlayerDestroy before calling SbPlayerCreate for player N+1.
  // -1 starts create and destroy simultaneously (0 ms stagger); values < -1
  // give teardown a |overlap_ms| ms head start so create lands mid-release.
  int pre_create_delay_ms = 0;
  // Extra wall time to keep player N alive after player N+1 finishes startup
  // (presenting or abort) before destroying N on the main thread
  // (for overlap_ms >= 0).
  int post_present_hold_ms = 0;
};

OverlapSchedule ClassifyOverlapSchedule(int overlap_ms);

// In overlap mode, alternate punch_out and decode_to_texture on consecutive
// iterations so at most one punch_out player exists at any time (avoiding
// Android VideoSurfaceHolder::IsVideoSurfaceAvailable() refusal).
bool ShouldUseDecodeToTextureForIteration(ConcurrentMode mode,
                                          bool base_is_decode_to_texture,
                                          int iteration);

// Returns true when the background holder player should be destroyed and
// recreated before |iteration| (never on iteration 0, which just started it).
bool ShouldRecreateHolder(int holder_recreate_every, int iteration);

struct ConcurrentErrorInput {
  std::string player_id;
  std::optional<int> error_code;
  std::string message;
};

struct MergedConcurrentError {
  std::optional<int> error_code;
  std::string message;
  bool has_error = false;
};

// Appends |incoming| into |target|, keeping the first error_code and combining
// messages with "; " so draining multiple secondary-player failures within one
// iteration never drops an error or leaves one queued for the next iteration.
void AppendSecondaryError(std::optional<ConcurrentErrorInput>* target,
                          const ConcurrentErrorInput& incoming);

// Formats and merges errors from the main player and an optional secondary
// player ("holder" or "prev_overlap"). When |concurrent_active| is false and
// only |main_error| is present, returns |main_error| verbatim so default-off
// CSV rows are unchanged.
MergedConcurrentError MergeConcurrentPlayerErrors(
    bool concurrent_active,
    const std::optional<ConcurrentErrorInput>& main_error,
    const std::optional<ConcurrentErrorInput>& secondary_error);

// Computes the authoritative iteration status taking into account any main
// player error, any secondary concurrent player error, and any hung watchdog
// step. A secondary error is a real failure that ok or an expected stress
// status never masks, unless |secondary_error_is_surface_lost| says that the
// secondary player only lost the video surface: the status is then
// `surface_lost`, as it is when the main player loses the surface.
std::string ResolveConcurrentIterationStatus(
    std::string_view main_status,
    bool has_main_player_error,
    bool main_initialized,
    bool has_secondary_error,
    ConcurrentMode concurrent_mode,
    std::optional<std::string_view> hung_step,
    bool main_error_is_surface_lost = false,
    bool secondary_error_is_surface_lost = false);

// Parses a finite decimal floating-point value in [min_value, max_value],
// rejecting empty strings, whitespace, hex floats, non-finite values, and
// trailing characters.
bool ParseBoundedDouble(const std::string& value,
                        double min_value,
                        double max_value,
                        double* out_value);

// Raw video sample counters for one played pass (one seek ticket from first
// write through preroll and active playback, excluding pre-seek decode-only
// frames, seek flushes, and teardown).
struct VideoPlaybackPassStats {
  int frames_due = 0;
  int frames_written = 0;
  int frames_consumed_preroll = 0;
  int frames_consumed_play = 0;
};

// Per-iteration playback video progress summary computed from the clip's due
// video frames, video input samples consumed by the decoder across preroll and
// active playback (via SbPlayerDeallocateSampleFunc), and SbPlayerInfo dropped
// video frames.
struct VideoPlaybackProgress {
  int frames_due = 0;
  int frames_written = 0;
  int frames_consumed = 0;
  int frames_consumed_preroll = 0;
  int frames_consumed_play = 0;
  int frames_effective_consumed = 0;
  int frames_dropped = 0;
  int frames_presented = 0;
  double presented_ratio = 1.0;
  bool first_frame_only = false;
  bool stalled = false;
};

VideoPlaybackProgress EvaluateVideoPlaybackProgress(
    int frames_due,
    int frames_written,
    int frames_consumed_preroll,
    int frames_consumed_play,
    int frames_effective_consumed,
    int frames_dropped,
    double min_presented_ratio);

VideoPlaybackProgress EvaluateVideoPlaybackPasses(
    const std::vector<VideoPlaybackPassStats>& passes,
    int frames_dropped,
    double min_presented_ratio);

std::string FormatVideoStallMessage(const VideoPlaybackProgress& progress,
                                    double min_presented_ratio);

// Start trigger mode (--endurance_start_trigger): blocks before selected
// iterations until the activity returns to the foreground (`surface`) or a
// device file appears (`file:<absolute_path>`). Default is `kNone`.
enum class StartTriggerMode {
  kNone,
  kSurface,
  kFile,
};

struct StartTriggerSpec {
  StartTriggerMode mode = StartTriggerMode::kNone;
  std::string raw = "none";
  std::string file_path;
};

bool ParseStartTrigger(std::string_view raw,
                       StartTriggerSpec* out_spec,
                       std::string* out_error);

// Returns true when |iteration| should block on the configured start trigger.
// When |trigger_every| == 0, waits only before iteration 0; when >= 1, waits
// before every iteration where (iteration % trigger_every) == 0.
bool ShouldArmStartTrigger(StartTriggerMode mode,
                           int trigger_every,
                           int iteration);

// Tracks `VideoSurfaceHolder::IsVideoSurfaceAvailable()` transitions for
// `--endurance_start_trigger=surface` when CobaltTestActivity's packed surface
// generation counter is unavailable: fires only once the video surface is
// available AGAIN after having been observed unavailable at least once.
class SurfaceReturnTriggerTracker {
 public:
  bool Update(bool surface_available, bool* out_just_lost = nullptr);

  bool saw_lost() const { return saw_lost_; }

 private:
  bool saw_lost_ = false;
};

// Array layout matching CobaltTestActivity.getSurfaceTriggerState():
//   [0]: live (0/1)
//   [1]: everLost (0/1)
//   [2]: returnGeneration (monotonic count of surfaceCreated after a loss)
constexpr int kSurfaceTriggerStateArrayLength = 3;

struct SurfaceTriggerState {
  int64_t return_generation = 0;
  bool surface_live = false;
  bool ever_lost = false;
};

SurfaceTriggerState DecodeSurfaceTriggerState(int64_t live,
                                              int64_t ever_lost,
                                              int64_t return_generation);

// Cross-iteration generation latch for `--endurance_start_trigger=surface`.
// Persists |consumed_generation_| across armed iterations so a
// `surfaceCreated` event that arrived while the previous iteration was still
// running or tearing down (before this iteration armed) is latched and fires
// immediately instead of waiting until `trigger_timeout`.
class SurfaceReturnTriggerLatch {
 public:
  void BeginWait();

  bool Poll(const SurfaceTriggerState& state,
            bool native_surface_available,
            bool* out_just_lost = nullptr);

  // Advances |consumed_generation_| without firing. Called at the start of
  // unarmed iterations (--trigger-every N > 1) so a transient surface return
  // during an earlier unarmed iteration does not cause a later armed iteration
  // to fire immediately, while a return during iteration N-1's playback or
  // teardown still latches for iteration N.
  void SyncGeneration(int64_t return_generation);

  int64_t consumed_generation() const { return consumed_generation_; }
  bool saw_lost_this_wait() const { return saw_lost_this_wait_; }
  bool latched_on_first_poll() const { return latched_on_first_poll_; }

 private:
  int64_t consumed_generation_ = 0;
  bool saw_lost_this_wait_ = false;
  bool latched_on_first_poll_ = false;
  bool polled_in_wait_ = false;
};

struct FileTriggerPollResult {
  bool fired = false;
  int unlink_errno = 0;
};

// Polls |path| for `--endurance_start_trigger=file:<path>`, deleting it once
// observed so repeated triggers wait for the file to be recreated.
FileTriggerPollResult PollAndConsumeFileTrigger(const std::string& path);

// Best-effort hint to return freed heap pages (such as unloaded DMP buffers)
// back to the OS before blocking in the background on a start trigger.
void ReleaseUnusedHeapMemory();

}  // namespace starboard

#endif  // STARBOARD_BENCHMARK_PLAYER_ENDURANCE_STRESS_SUPPORT_H_
