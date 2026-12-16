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

#if defined(__linux__) || defined(__ANDROID__)
#include <malloc.h>
#include <sys/mman.h>
#endif
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace starboard {

enum class AbortPhase {
  kNone,
  kCreating,
  kInitialized,
  kPreroll,
  kSeeking,
  kCycle,
};

inline bool IsExpectedStressStatus(const std::string& status) {
  return status == "aborted_creating" || status == "aborted_initialized" ||
         status == "aborted_preroll" || status == "aborted_seeking" ||
         status == "abandoned" || status == "seek_abandoned" ||
         status == "surface_lost";
}

// Matches Android Starboard's video-surface-unavailable errors raised when the
// test activity is in the background (`player_create.cc`,
// `media_codec_video_decoder.cc` and, for the ExoPlayer based player,
// `exoplayer_bridge.cc`), so they are reported as an expected `surface_lost`
// status rather than a codec failure, whichever player is in use.
inline bool IsSurfaceLostErrorMessage(const std::string& message) {
  constexpr const char* kSurfaceLostMessages[] = {
      "Video surface is not available now",
      "Video surface does not exist",
      "Could not acquire video surface for ExoPlayer",
      "ExoPlayer surface is destroyed before playback ended",
      // ExoPlayerManager.createExoPlayerBridge() returns null only when the
      // surface became invalid after it was acquired.
      "Could not create Java ExoPlayerBridge",
  };
  for (const char* surface_lost_message : kSurfaceLostMessages) {
    if (message.find(surface_lost_message) != std::string::npos) {
      return true;
    }
  }
  return false;
}

// Mode 3 (--endurance_seek_zero_every): gates Seek(0) on the iteration index
// (`iteration % seek_zero_every == 0`) on the first seek of that iteration, so
// `--seeks 1 --seek-zero-every 5` seeks to 0 on every 5th iteration rather than
// on every iteration.
inline bool ShouldForceZeroSeek(int seek_zero_every,
                                int iteration,
                                int seek_index) {
  return seek_zero_every > 0 && (iteration % seek_zero_every) == 0 &&
         seek_index == 0;
}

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
                                    int abort_every) {
    StressIterationPlan plan;
    plan.in_retry_burst = (retry_burst_remaining_ > 0);
    if (plan.in_retry_burst) {
      --retry_burst_remaining_;
    }
    plan.skip_gap = force_zero_gap_next_ || plan.in_retry_burst;
    force_zero_gap_next_ = false;

    if (!plan.in_retry_burst && configured_abort != AbortPhase::kNone &&
        abort_every >= 1 && (iteration % abort_every) == 0) {
      const int seq = abort_sequence_++;
      if (configured_abort == AbortPhase::kCycle) {
        switch (seq % 5) {
          case 0:
            plan.effective_abort = AbortPhase::kCreating;
            plan.effective_abort_delay_ms =
                abort_delay_ms > 0 ? abort_delay_ms : 0;
            break;
          case 1:
            plan.effective_abort = AbortPhase::kPreroll;
            plan.effective_abort_delay_ms =
                abort_delay_ms > 0 ? abort_delay_ms : 0;
            break;
          case 2:
            plan.effective_abort = AbortPhase::kPreroll;
            plan.effective_abort_delay_ms =
                abort_delay_ms > 0 ? abort_delay_ms : 25;
            break;
          case 3:
            plan.effective_abort = AbortPhase::kSeeking;
            plan.effective_abort_delay_ms =
                abort_delay_ms > 0 ? abort_delay_ms : 10;
            break;
          case 4:
            plan.effective_abort = AbortPhase::kNone;
            plan.effective_abort_delay_ms = 0;
            break;
        }
      } else {
        plan.effective_abort = configured_abort;
        plan.effective_abort_delay_ms = abort_delay_ms;
      }
    }

    switch (plan.effective_abort) {
      case AbortPhase::kCreating:
        plan.initial_stress_action = "abort_creating";
        break;
      case AbortPhase::kInitialized:
        plan.initial_stress_action = "abort_initialized";
        break;
      case AbortPhase::kPreroll:
        plan.initial_stress_action = "abort_preroll";
        break;
      case AbortPhase::kSeeking:
        plan.initial_stress_action = "abort_seeking";
        break;
      case AbortPhase::kNone:
      case AbortPhase::kCycle:
        if (plan.in_retry_burst) {
          plan.initial_stress_action = "retry_burst";
        }
        break;
    }
    return plan;
  }

  void OnIterationEnd(const std::string& status,
                      bool in_retry_burst,
                      int abandon_retries) {
    const bool is_expected_stress = IsExpectedStressStatus(status);
    if (status == "ok") {
      retry_burst_remaining_ = 0;
      return;
    }
    if (status == "aborted_creating" || status == "aborted_initialized" ||
        status == "aborted_preroll" || status == "aborted_seeking") {
      force_zero_gap_next_ = true;
      return;
    }
    if (status == "abandoned" || status == "seek_abandoned") {
      force_zero_gap_next_ = true;
      if (abandon_retries > 0 && !in_retry_burst) {
        retry_burst_remaining_ = abandon_retries;
      }
      return;
    }
    if (!is_expected_stress && abandon_retries > 0 && !in_retry_burst) {
      force_zero_gap_next_ = true;
      retry_burst_remaining_ = abandon_retries;
    }
  }

  int retry_burst_remaining() const { return retry_burst_remaining_; }
  bool force_zero_gap_next() const { return force_zero_gap_next_; }

 private:
  bool force_zero_gap_next_ = false;
  int retry_burst_remaining_ = 0;
  int abort_sequence_ = 0;
};

// Reads MemAvailable from /proc/meminfo in kB, or nullopt if unavailable.
inline std::optional<int64_t> ReadProcMemAvailableKb() {
  struct FileCloser {
    void operator()(FILE* f) const {
      if (f) {
        std::fclose(f);
      }
    }
  };
  std::unique_ptr<FILE, FileCloser> file(std::fopen("/proc/meminfo", "r"));
  if (!file) {
    return std::nullopt;
  }
  char line[256];
  while (std::fgets(line, sizeof(line), file.get())) {
    long long value_kb;
    if (std::sscanf(line, "MemAvailable: %lld kB", &value_kb) == 1) {
      return value_kb;
    }
  }
  return std::nullopt;
}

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
      MemAvailableReader avail_reader = ReadProcMemAvailableKb)
      : avail_reader_(std::move(avail_reader)) {
    if (requested_mb <= 0) {
      return;
    }
#if defined(__linux__) || defined(__ANDROID__)
    int remaining_mb = requested_mb;
    uint64_t rng = 0x9e3779b97f4a7c15ULL;
    while (remaining_mb > 0) {
      const int chunk_mb = std::min(kMaxChunkMb, remaining_mb);
      const int64_t chunk_kb = static_cast<int64_t>(chunk_mb) * 1024;
      const std::optional<int64_t> avail_kb =
          avail_reader_ ? avail_reader_() : std::nullopt;
      if (!avail_kb || *avail_kb - chunk_kb < kMemAvailableFloorKb) {
        stopped_at_floor_ = true;
        last_seen_avail_kb_ = avail_kb;
        break;
      }
      const size_t chunk_bytes = static_cast<size_t>(chunk_mb) * 1024 * 1024;
      void* mapping = mmap(nullptr, chunk_bytes, PROT_READ | PROT_WRITE,
                           MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
      if (mapping == MAP_FAILED) {
        mmap_errno_ = errno;
        break;
      }
      // Fill every 8-byte word across all 4 KiB pages so pages are resident and
      // incompressible by zero-page deduplication or zram swap.
      auto* words = static_cast<uint64_t*>(mapping);
      const size_t word_count = chunk_bytes / sizeof(uint64_t);
      for (size_t i = 0; i < word_count; ++i) {
        rng ^= rng << 13;
        rng ^= rng >> 7;
        rng ^= rng << 17;
        words[i] = rng | 1ULL;
      }
      sink_ ^= words[word_count - 1];
      chunks_.push_back({mapping, chunk_bytes, chunk_mb});
      allocated_mb_ += chunk_mb;
      remaining_mb -= chunk_mb;
    }
#endif
  }

  MemoryBallast(const MemoryBallast&) = delete;
  MemoryBallast& operator=(const MemoryBallast&) = delete;

  ~MemoryBallast() {
#if defined(__linux__) || defined(__ANDROID__)
    for (auto it = chunks_.rbegin(); it != chunks_.rend(); ++it) {
      munmap(it->ptr, it->bytes);
    }
#endif
  }

  // Called once after each iteration's player teardown and memory sample
  // (outside all player/CPU timing spans). Releases chunks if MemAvailable
  // fell below `kMemAvailableFloorKb` after codecs/surfaces allocated, and
  // touches one 64-bit word per 4 KiB page on a rotating slice of chunks so all
  // remaining ballast stays resident in physical RAM across long runs.
  // Returns the number of MiB shed during this maintenance step.
  int Maintain(std::optional<int64_t> current_avail_kb) {
    if (chunks_.empty()) {
      return 0;
    }
    int shed_mb = 0;
#if defined(__linux__) || defined(__ANDROID__)
    std::optional<int64_t> avail_kb = current_avail_kb;
    while (!chunks_.empty() && avail_kb.has_value() &&
           *avail_kb < kMemAvailableFloorKb) {
      const Chunk chunk = chunks_.back();
      chunks_.pop_back();
      munmap(chunk.ptr, chunk.bytes);
      allocated_mb_ -= chunk.mb;
      shed_mb += chunk.mb;
      const int64_t estimated_kb =
          *avail_kb + static_cast<int64_t>(chunk.mb) * 1024;
      const std::optional<int64_t> refreshed =
          avail_reader_ ? avail_reader_() : std::nullopt;
      avail_kb = refreshed.has_value() ? refreshed : estimated_kb;
    }

    if (!chunks_.empty()) {
      if (retouch_cursor_ >= chunks_.size()) {
        retouch_cursor_ = 0;
      }
      const size_t chunks_per_step =
          std::max<size_t>(1, (chunks_.size() + 15) / 16);
      constexpr size_t kWordsPerPage = kPageBytes / sizeof(uint64_t);
      uint64_t acc = 0;
      for (size_t c = 0; c < chunks_per_step; ++c) {
        const Chunk& chunk = chunks_[retouch_cursor_];
        auto* words = static_cast<uint64_t*>(chunk.ptr);
        const size_t word_count = chunk.bytes / sizeof(uint64_t);
        for (size_t idx = 0; idx < word_count; idx += kWordsPerPage) {
          words[idx] = (words[idx] ^ 0x9e3779b97f4a7c15ULL) | 1ULL;
          acc ^= words[idx];
        }
        retouch_cursor_ = (retouch_cursor_ + 1) % chunks_.size();
      }
      sink_ ^= acc;
      ++retouch_steps_;
    }
#else
    (void)current_avail_kb;
#endif
    return shed_mb;
  }

  int allocated_mb() const { return allocated_mb_; }
  size_t chunk_count() const { return chunks_.size(); }
  bool stopped_at_floor() const { return stopped_at_floor_; }
  std::optional<int64_t> last_seen_avail_kb() const {
    return last_seen_avail_kb_;
  }
  int mmap_errno() const { return mmap_errno_; }
  uint64_t retouch_steps() const { return retouch_steps_; }

  uint64_t ReadPageWordForTest(size_t chunk_index, size_t page_index) const {
    const Chunk& chunk = chunks_.at(chunk_index);
    const auto* words = static_cast<const uint64_t*>(chunk.ptr);
    return words[page_index * (kPageBytes / sizeof(uint64_t))];
  }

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
  uint64_t retouch_steps_ = 0;
  volatile uint64_t sink_ = 0;
};

// Builds the cyclic ABR resolution-switch ladder for an iteration starting
// with |initial_video| and configured with |switch_videos|.
// - If |initial_video| appears in |switch_videos| at index k, returns
//   |switch_videos| with |*out_start_index = k| so playback begins on
//   |initial_video| and switches to (k + 1) % N, (k + 2) % N, ...
// - Otherwise prepends |initial_video| -> [initial_video, switch_videos...]
//   with |*out_start_index = 0|.
inline std::vector<std::string> BuildVideoSwitchLadder(
    const std::string& initial_video,
    const std::vector<std::string>& switch_videos,
    size_t* out_start_index) {
  for (size_t i = 0; i < switch_videos.size(); ++i) {
    if (switch_videos[i] == initial_video) {
      if (out_start_index) {
        *out_start_index = i;
      }
      return switch_videos;
    }
  }
  std::vector<std::string> ladder;
  ladder.reserve(switch_videos.size() + 1);
  ladder.push_back(initial_video);
  ladder.insert(ladder.end(), switch_videos.begin(), switch_videos.end());
  if (out_start_index) {
    *out_start_index = 0;
  }
  return ladder;
}

// Estimates the nominal video frame duration in microseconds from presentation-
// ordered timestamps, falling back to |fallback_fps| or 30 fps (33,333 us).
inline int64_t ComputeClipFrameDurationUs(
    const std::vector<int64_t>& sorted_timestamps_us,
    int fallback_fps) {
  if (sorted_timestamps_us.size() >= 2) {
    const int64_t first = sorted_timestamps_us.front();
    for (size_t i = 1; i < sorted_timestamps_us.size(); ++i) {
      if (sorted_timestamps_us[i] > first) {
        return std::max<int64_t>(1'000, sorted_timestamps_us[i] - first);
      }
    }
  }
  if (fallback_fps > 0) {
    return std::max<int64_t>(1'000, 1'000'000LL / fallback_fps);
  }
  return 33'333LL;
}

// Computes the timestamp offset to add to raw timestamps of a switched/wrapped
// video clip so that every frame from its starting keyframe onward has
// presentation timestamp strictly greater than |last_written_video_us|.
inline int64_t ComputeMonotonicTimestampOffsetUs(
    int64_t last_written_video_us,
    int64_t prev_frame_duration_us,
    int64_t next_clip_min_raw_ts_us,
    int64_t* out_next_start_pts_us = nullptr) {
  const int64_t step_us = std::max<int64_t>(1, prev_frame_duration_us);
  const int64_t next_start_pts_us = last_written_video_us + step_us;
  if (out_next_start_pts_us) {
    *out_next_start_pts_us = next_start_pts_us;
  }
  return next_start_pts_us - next_clip_min_raw_ts_us;
}

// Returns true when the current decoding-order position is a safe boundary at
// which to splice in a new clip's keyframe without orphaning pending B-frames
// whose presentation timestamps precede an already-written reference frame.
inline bool IsCleanReorderBoundary(bool has_next_sample,
                                   int64_t next_raw_ts_us,
                                   bool next_is_key_frame,
                                   int64_t segment_max_raw_ts_us) {
  if (!has_next_sample || next_is_key_frame) {
    return true;
  }
  return next_raw_ts_us >= segment_max_raw_ts_us;
}

// Bounds video write-ahead during preroll when in-player ABR switching is
// armed, so preroll supplies well over Android's 8-frame preroll threshold
// without dumping an entire short clip into MediaCodec before Play() starts.
inline int64_t ComputeSwitchPrerollRunwayUs(int64_t switch_every_us) {
  return std::clamp<int64_t>(switch_every_us, 1'000'000LL, 2'000'000LL);
}

// Carries the unelapsed portion of the current ABR switch interval across an
// audio-bounded loop Seek(0) so short audio clips do not suppress switches or
// stretch the interval across loop boundaries.
inline int64_t ComputeNextSwitchMediaUsAfterLoop(int64_t next_switch_media_us,
                                                 int64_t prev_loop_media_us,
                                                 int64_t switch_every_us,
                                                 int64_t new_loop_start_us) {
  const int64_t remaining_us = std::clamp<int64_t>(
      next_switch_media_us - prev_loop_media_us, 0, switch_every_us);
  return new_loop_start_us + remaining_us;
}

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

inline OverlapSchedule ClassifyOverlapSchedule(int overlap_ms) {
  OverlapSchedule schedule;
  if (overlap_ms < 0) {
    schedule.concurrent_destroy = true;
    schedule.pre_create_delay_ms = (overlap_ms == -1) ? 0 : -overlap_ms;
  } else {
    schedule.concurrent_destroy = false;
    schedule.post_present_hold_ms = overlap_ms;
  }
  return schedule;
}

// In overlap mode, alternate punch_out and decode_to_texture on consecutive
// iterations so at most one punch_out player exists at any time (avoiding
// Android VideoSurfaceHolder::IsVideoSurfaceAvailable() refusal).
inline bool ShouldUseDecodeToTextureForIteration(ConcurrentMode mode,
                                                 bool base_is_decode_to_texture,
                                                 int iteration) {
  if (mode != ConcurrentMode::kOverlap) {
    return base_is_decode_to_texture;
  }
  return (iteration % 2 == 0) ? base_is_decode_to_texture
                              : !base_is_decode_to_texture;
}

// Returns true when the background holder player should be destroyed and
// recreated before |iteration| (never on iteration 0, which just started it).
inline bool ShouldRecreateHolder(int holder_recreate_every, int iteration) {
  return holder_recreate_every > 0 && iteration > 0 &&
         (iteration % holder_recreate_every) == 0;
}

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
inline void AppendSecondaryError(std::optional<ConcurrentErrorInput>* target,
                                 const ConcurrentErrorInput& incoming) {
  if (!target->has_value()) {
    *target = incoming;
    return;
  }
  if (!(*target)->error_code.has_value() && incoming.error_code.has_value()) {
    (*target)->error_code = incoming.error_code;
  }
  if (!incoming.message.empty()) {
    if (!(*target)->message.empty()) {
      (*target)->message += "; ";
    }
    (*target)->message += incoming.message;
  }
}

// Formats and merges errors from the main player and an optional secondary
// player ("holder" or "prev_overlap"). When |concurrent_active| is false and
// only |main_error| is present, returns |main_error| verbatim so default-off
// CSV rows are unchanged.
inline MergedConcurrentError MergeConcurrentPlayerErrors(
    bool concurrent_active,
    const std::optional<ConcurrentErrorInput>& main_error,
    const std::optional<ConcurrentErrorInput>& secondary_error) {
  MergedConcurrentError merged;
  if (!main_error && !secondary_error) {
    return merged;
  }
  merged.has_error = true;
  if (!concurrent_active && main_error && !secondary_error) {
    merged.error_code = main_error->error_code;
    merged.message = main_error->message;
    return merged;
  }
  if (main_error && main_error->error_code) {
    merged.error_code = main_error->error_code;
  } else if (secondary_error && secondary_error->error_code) {
    merged.error_code = secondary_error->error_code;
  }
  if (main_error) {
    merged.message = "[" + main_error->player_id + "] " + main_error->message;
  }
  if (secondary_error) {
    if (!merged.message.empty()) {
      merged.message += "; ";
    }
    merged.message +=
        "[" + secondary_error->player_id + "] " + secondary_error->message;
  }
  return merged;
}

// Computes the authoritative iteration status taking into account any main
// player error, any secondary concurrent player error (always a real failure,
// never masked by ok or an expected stress status), and any hung watchdog step.
inline std::string ResolveConcurrentIterationStatus(
    const std::string& main_status,
    bool has_main_player_error,
    bool main_initialized,
    bool has_secondary_error,
    ConcurrentMode concurrent_mode,
    const std::optional<std::string>& hung_step,
    bool main_error_is_surface_lost = false) {
  std::string status = main_status;
  if (has_main_player_error) {
    if (main_error_is_surface_lost) {
      status = "surface_lost";
    } else if (status == "ok" || status == "aborted_creating" ||
               status == "aborted_initialized") {
      status = "error";
    } else if (status == "aborted_preroll" || status == "abandoned") {
      status = main_initialized ? "presenting_failed" : "initialize_failed";
    } else if (status == "aborted_seeking" || status == "seek_abandoned") {
      status = "seek_failed";
    }
  }
  if (has_secondary_error &&
      (status == "ok" || IsExpectedStressStatus(status))) {
    status = (concurrent_mode == ConcurrentMode::kHolder) ? "holder_error"
                                                          : "overlap_error";
  }
  if (hung_step) {
    status = *hung_step + "_hung";
  }
  return status;
}

// Parses a finite decimal floating-point value in [min_value, max_value],
// rejecting empty strings, whitespace, hex floats, non-finite values, and
// trailing characters.
inline bool ParseBoundedDouble(const std::string& value,
                               double min_value,
                               double max_value,
                               double* out_value) {
  if (!out_value || value.empty()) {
    return false;
  }
  for (unsigned char c : value) {
    if (std::isspace(c) || c == 'x' || c == 'X') {
      return false;
    }
  }
  errno = 0;
  char* end = nullptr;
  const double parsed = std::strtod(value.c_str(), &end);
  if (errno == ERANGE || end != value.c_str() + value.size() ||
      !std::isfinite(parsed) || parsed < min_value || parsed > max_value) {
    return false;
  }
  *out_value = parsed;
  return true;
}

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

inline VideoPlaybackProgress EvaluateVideoPlaybackProgress(
    int frames_due,
    int frames_written,
    int frames_consumed_preroll,
    int frames_consumed_play,
    int frames_effective_consumed,
    int frames_dropped,
    double min_presented_ratio) {
  VideoPlaybackProgress progress;
  progress.frames_due = std::max(0, frames_due);
  progress.frames_written = std::max(0, frames_written);
  progress.frames_consumed_preroll = std::max(0, frames_consumed_preroll);
  progress.frames_consumed_play = std::max(0, frames_consumed_play);
  progress.frames_consumed =
      progress.frames_consumed_preroll + progress.frames_consumed_play;
  progress.frames_effective_consumed =
      std::clamp(frames_effective_consumed, 0,
                 std::min(progress.frames_due, progress.frames_consumed));
  progress.frames_dropped = std::max(0, frames_dropped);
  progress.frames_presented =
      std::max(0, progress.frames_effective_consumed - progress.frames_dropped);
  if (progress.frames_due > 0) {
    progress.presented_ratio = static_cast<double>(progress.frames_presented) /
                               static_cast<double>(progress.frames_due);
    // Allow up to ~200 ms of media-clock extrapolation jitter before treating
    // zero post-preroll consumption as a real post-preroll freeze.
    const int jitter_margin = (progress.frames_consumed_preroll <= 1) ? 5 : 12;
    progress.first_frame_only =
        (progress.frames_presented == 0) ||
        (progress.frames_consumed_play == 0 &&
         progress.frames_written > progress.frames_consumed_preroll &&
         progress.frames_due >
             progress.frames_consumed_preroll + jitter_margin);
    progress.stalled = (min_presented_ratio > 0.0 &&
                        progress.presented_ratio < min_presented_ratio);
  } else {
    progress.presented_ratio = 1.0;
    progress.first_frame_only = false;
    progress.stalled = false;
  }
  return progress;
}

inline VideoPlaybackProgress EvaluateVideoPlaybackPasses(
    const std::vector<VideoPlaybackPassStats>& passes,
    int frames_dropped,
    double min_presented_ratio) {
  int total_due = 0;
  int total_written = 0;
  int total_preroll = 0;
  int total_play = 0;
  int total_effective = 0;
  for (const VideoPlaybackPassStats& pass : passes) {
    const int due = std::max(0, pass.frames_due);
    const int written = std::max(0, pass.frames_written);
    const int preroll = std::max(0, pass.frames_consumed_preroll);
    const int play = std::max(0, pass.frames_consumed_play);
    total_due += due;
    total_written += written;
    total_preroll += preroll;
    total_play += play;
    total_effective += std::min(due, preroll + play);
  }
  return EvaluateVideoPlaybackProgress(total_due, total_written, total_preroll,
                                       total_play, total_effective,
                                       frames_dropped, min_presented_ratio);
}

inline std::string FormatVideoStallMessage(
    const VideoPlaybackProgress& progress,
    double min_presented_ratio) {
  char buf[320];
  std::snprintf(
      buf, sizeof(buf),
      "video playback stalled: presented=%d due=%d written=%d consumed=%d "
      "(preroll=%d play=%d) dropped=%d ratio=%.3f < "
      "min_presented_ratio=%.3f first_frame_only=%d",
      progress.frames_presented, progress.frames_due, progress.frames_written,
      progress.frames_consumed, progress.frames_consumed_preroll,
      progress.frames_consumed_play, progress.frames_dropped,
      progress.presented_ratio, min_presented_ratio,
      progress.first_frame_only ? 1 : 0);
  return std::string(buf);
}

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

inline bool ParseStartTrigger(const std::string& raw,
                              StartTriggerSpec* out_spec,
                              std::string* out_error) {
  if (!out_spec || !out_error) {
    return false;
  }
  out_error->clear();
  *out_spec = {};
  if (raw == "none") {
    out_spec->mode = StartTriggerMode::kNone;
    out_spec->raw = raw;
    return true;
  }
  if (raw == "surface") {
    out_spec->mode = StartTriggerMode::kSurface;
    out_spec->raw = raw;
    return true;
  }
  constexpr char kFilePrefix[] = "file:";
  constexpr size_t kFilePrefixLen = sizeof(kFilePrefix) - 1;
  if (raw.rfind(kFilePrefix, 0) == 0) {
    const std::string path = raw.substr(kFilePrefixLen);
    if (path.empty() || path[0] != '/' ||
        path.find_first_of(" \t\r\n") != std::string::npos) {
      *out_error =
          "--endurance_start_trigger=file:<path> requires an absolute path "
          "without whitespace";
      return false;
    }
    out_spec->mode = StartTriggerMode::kFile;
    out_spec->raw = raw;
    out_spec->file_path = path;
    return true;
  }
  *out_error =
      "--endurance_start_trigger must be none, surface, or "
      "file:<absolute_path>";
  return false;
}

// Returns true when |iteration| should block on the configured start trigger.
// When |trigger_every| == 0, waits only before iteration 0; when >= 1, waits
// before every iteration where (iteration % trigger_every) == 0.
inline bool ShouldArmStartTrigger(StartTriggerMode mode,
                                  int trigger_every,
                                  int iteration) {
  if (mode == StartTriggerMode::kNone || iteration < 0) {
    return false;
  }
  if (trigger_every <= 0) {
    return iteration == 0;
  }
  return (iteration % trigger_every) == 0;
}

// Tracks `VideoSurfaceHolder::IsVideoSurfaceAvailable()` transitions for
// `--endurance_start_trigger=surface` when CobaltTestActivity's packed surface
// generation counter is unavailable: fires only once the video surface is
// available AGAIN after having been observed unavailable at least once.
class SurfaceReturnTriggerTracker {
 public:
  bool Update(bool surface_available, bool* out_just_lost = nullptr) {
    if (out_just_lost) {
      *out_just_lost = false;
    }
    if (!surface_available) {
      if (!saw_lost_) {
        saw_lost_ = true;
        if (out_just_lost) {
          *out_just_lost = true;
        }
      }
      return false;
    }
    return saw_lost_;
  }

  bool saw_lost() const { return saw_lost_; }

 private:
  bool saw_lost_ = false;
};

// Bit layout matching CobaltTestActivity.getSurfaceTriggerState().
constexpr int64_t kSurfaceStateLiveBit = 1;
constexpr int64_t kSurfaceStateEverLostBit = 1 << 1;
constexpr int kSurfaceStateGenerationShift = 2;

struct SurfaceTriggerState {
  int64_t return_generation = 0;
  bool surface_live = false;
  bool ever_lost = false;
};

inline SurfaceTriggerState DecodeSurfaceTriggerState(int64_t packed) {
  SurfaceTriggerState state;
  state.surface_live = (packed & kSurfaceStateLiveBit) != 0;
  state.ever_lost = (packed & kSurfaceStateEverLostBit) != 0;
  state.return_generation = static_cast<int64_t>(
      static_cast<uint64_t>(packed) >> kSurfaceStateGenerationShift);
  return state;
}

inline int64_t EncodeSurfaceTriggerState(int64_t return_generation,
                                         bool surface_live,
                                         bool ever_lost) {
  const uint64_t gen_bits = static_cast<uint64_t>(return_generation)
                            << kSurfaceStateGenerationShift;
  const uint64_t live_bit =
      surface_live ? static_cast<uint64_t>(kSurfaceStateLiveBit) : 0u;
  const uint64_t lost_bit =
      ever_lost ? static_cast<uint64_t>(kSurfaceStateEverLostBit) : 0u;
  return static_cast<int64_t>(gen_bits | live_bit | lost_bit);
}

// Cross-iteration generation latch for `--endurance_start_trigger=surface`.
// Persists |consumed_generation_| across armed iterations so a
// `surfaceCreated` event that arrived while the previous iteration was still
// running or tearing down (before this iteration armed) is latched and fires
// immediately instead of waiting until `trigger_timeout`.
class SurfaceReturnTriggerLatch {
 public:
  void BeginWait() {
    saw_lost_this_wait_ = false;
    latched_on_first_poll_ = false;
    polled_in_wait_ = false;
  }

  bool Poll(const SurfaceTriggerState& state,
            bool native_surface_available,
            bool* out_just_lost = nullptr) {
    if (out_just_lost) {
      *out_just_lost = false;
    }
    const bool first_poll = !polled_in_wait_;
    polled_in_wait_ = true;

    const bool currently_available =
        state.surface_live && native_surface_available;
    if (!currently_available) {
      if (!saw_lost_this_wait_) {
        saw_lost_this_wait_ = true;
        if (out_just_lost) {
          *out_just_lost = true;
        }
      }
      return false;
    }

    if (state.return_generation > consumed_generation_) {
      consumed_generation_ = state.return_generation;
      latched_on_first_poll_ = first_poll;
      return true;
    }
    return false;
  }

  // Advances |consumed_generation_| without firing. Called at the start of
  // unarmed iterations (--trigger-every N > 1) so a transient surface return
  // during an earlier unarmed iteration does not cause a later armed iteration
  // to fire immediately, while a return during iteration N-1's playback or
  // teardown still latches for iteration N.
  void SyncGeneration(int64_t return_generation) {
    if (return_generation > consumed_generation_) {
      consumed_generation_ = return_generation;
    }
  }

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
  bool unlinked = false;
  int unlink_errno = 0;
};

// Polls |path| for `--endurance_start_trigger=file:<path>`, deleting it once
// observed so repeated triggers wait for the file to be recreated.
inline FileTriggerPollResult PollAndConsumeFileTrigger(
    const std::string& path) {
  FileTriggerPollResult result;
  struct stat st;
  if (stat(path.c_str(), &st) != 0) {
    return result;
  }
  result.fired = true;
  if (unlink(path.c_str()) == 0 || errno == ENOENT) {
    result.unlinked = true;
  } else {
    result.unlink_errno = errno;
  }
  return result;
}

// Best-effort hint to return freed heap pages (such as unloaded DMP buffers)
// back to the OS before blocking in the background on a start trigger.
inline void ReleaseUnusedHeapMemory() {
#if defined(__ANDROID__) && defined(M_PURGE)
  if (__builtin_available(android 28, *)) {
    mallopt(M_PURGE, 0);
  }
#elif defined(__GLIBC__)
  malloc_trim(0);
#endif
}

}  // namespace starboard

#endif  // STARBOARD_BENCHMARK_PLAYER_ENDURANCE_STRESS_SUPPORT_H_
