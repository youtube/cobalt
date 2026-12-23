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

#include "starboard/benchmark/player/endurance_stress_support.h"

#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <memory>
#include <utility>

#if defined(__linux__) || defined(__ANDROID__)
#include <malloc.h>
#include <sys/mman.h>
#endif

namespace starboard {

const char* AbortActionName(AbortPhase phase) {
  switch (phase) {
    case AbortPhase::kCreating:
      return kActionAbortCreating;
    case AbortPhase::kInitialized:
      return kActionAbortInitialized;
    case AbortPhase::kPreroll:
      return kActionAbortPreroll;
    case AbortPhase::kSeeking:
      return kActionAbortSeeking;
    case AbortPhase::kNone:
    case AbortPhase::kCycle:
      return "";
  }
  return "";
}

bool IsExpectedStressStatus(std::string_view status) {
  return status == kStatusAbortedCreating ||
         status == kStatusAbortedInitialized ||
         status == kStatusAbortedPreroll || status == kStatusAbortedSeeking ||
         status == kStatusAbandoned || status == kStatusSeekAbandoned ||
         status == kStatusSurfaceLost;
}

bool IsAbortedStatus(std::string_view status) {
  return status == kStatusAbortedCreating ||
         status == kStatusAbortedInitialized ||
         status == kStatusAbortedPreroll || status == kStatusAbortedSeeking;
}

bool IsSurfaceLostErrorMessage(std::string_view message) {
  constexpr std::string_view kSurfaceLostMessages[] = {
      "Video surface is not available now",
      "Video surface does not exist",
      "Could not acquire video surface for ExoPlayer",
      "ExoPlayer surface is destroyed before playback ended",
      // ExoPlayerManager.createExoPlayerBridge() returns null only when the
      // surface became invalid after it was acquired.
      "Could not create Java ExoPlayerBridge",
  };
  for (std::string_view surface_lost_message : kSurfaceLostMessages) {
    if (message.find(surface_lost_message) != std::string_view::npos) {
      return true;
    }
  }
  return false;
}

bool ShouldForceZeroSeek(int seek_zero_every, int iteration, int seek_index) {
  return seek_zero_every > 0 && (iteration % seek_zero_every) == 0 &&
         seek_index == 0;
}

StressIterationPlan StressIterationController::PlanIteration(
    int iteration,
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
      const CycleStep& step = kAbortCycle[seq % std::size(kAbortCycle)];
      plan.effective_abort = step.phase;
      plan.effective_abort_delay_ms =
          (step.phase != AbortPhase::kNone && abort_delay_ms > 0)
              ? abort_delay_ms
              : step.default_delay_ms;
    } else {
      plan.effective_abort = configured_abort;
      plan.effective_abort_delay_ms = abort_delay_ms;
    }
  }

  plan.initial_stress_action = AbortActionName(plan.effective_abort);
  if (plan.initial_stress_action.empty() && plan.in_retry_burst) {
    plan.initial_stress_action = kActionRetryBurst;
  }
  return plan;
}

void StressIterationController::OnIterationEnd(std::string_view status,
                                               bool in_retry_burst,
                                               int abandon_retries) {
  const bool is_expected_stress = IsExpectedStressStatus(status);
  if (status == kStatusOk) {
    retry_burst_remaining_ = 0;
    return;
  }
  if (IsAbortedStatus(status)) {
    force_zero_gap_next_ = true;
    return;
  }
  if (status == kStatusAbandoned || status == kStatusSeekAbandoned) {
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

std::optional<int64_t> ReadProcMemAvailableKb() {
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

MemoryBallast::MemoryBallast(int requested_mb, MemAvailableReader avail_reader)
    : avail_reader_(std::move(avail_reader)) {
  if (requested_mb <= 0) {
    return;
  }
#if defined(__linux__) || defined(__ANDROID__)
  int remaining_mb = requested_mb;
  uint64_t rng = kGoldenRatio64;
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
      rng = XorShift64(rng);
      words[i] = rng | 1ULL;
    }
    sink_ ^= words[word_count - 1];
    chunks_.push_back({mapping, chunk_bytes, chunk_mb});
    allocated_mb_ += chunk_mb;
    remaining_mb -= chunk_mb;
  }
#endif
}

MemoryBallast::~MemoryBallast() {
#if defined(__linux__) || defined(__ANDROID__)
  for (auto it = chunks_.rbegin(); it != chunks_.rend(); ++it) {
    munmap(it->ptr, it->bytes);
  }
#endif
}

int MemoryBallast::Maintain(std::optional<int64_t> current_avail_kb) {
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
        words[idx] = (words[idx] ^ kGoldenRatio64) | 1ULL;
        acc ^= words[idx];
      }
      retouch_cursor_ = (retouch_cursor_ + 1) % chunks_.size();
    }
    sink_ ^= acc;
  }
#else
  (void)current_avail_kb;
#endif
  return shed_mb;
}

std::optional<int64_t> MemoryBallast::last_seen_avail_kb() const {
  return last_seen_avail_kb_;
}

uint64_t MemoryBallast::ReadPageWordForTest(size_t chunk_index,
                                            size_t page_index) const {
  const Chunk& chunk = chunks_.at(chunk_index);
  const auto* words = static_cast<const uint64_t*>(chunk.ptr);
  return words[page_index * (kPageBytes / sizeof(uint64_t))];
}

VideoSwitchLadder BuildVideoSwitchLadder(
    std::string_view initial_video,
    const std::vector<std::string>& switch_videos) {
  for (size_t i = 0; i < switch_videos.size(); ++i) {
    if (switch_videos[i] == initial_video) {
      return {switch_videos, i};
    }
  }
  VideoSwitchLadder ladder;
  ladder.clips.reserve(switch_videos.size() + 1);
  ladder.clips.emplace_back(initial_video);
  ladder.clips.insert(ladder.clips.end(), switch_videos.begin(),
                      switch_videos.end());
  return ladder;
}

std::chrono::microseconds ComputeClipFrameDuration(
    const std::vector<std::chrono::microseconds>& sorted_timestamps,
    int fallback_fps) {
  using std::chrono::microseconds;
  constexpr microseconds kShortestFrame(1'000);
  if (sorted_timestamps.size() >= 2) {
    const microseconds first = sorted_timestamps.front();
    for (size_t i = 1; i < sorted_timestamps.size(); ++i) {
      if (sorted_timestamps[i] > first) {
        return std::max(kShortestFrame, sorted_timestamps[i] - first);
      }
    }
  }
  if (fallback_fps > 0) {
    return std::max(kShortestFrame, microseconds(1'000'000LL / fallback_fps));
  }
  return microseconds(33'333);
}

MonotonicTimestampOffset ComputeMonotonicTimestampOffset(
    std::chrono::microseconds last_written_video_time,
    std::chrono::microseconds prev_frame_duration,
    std::chrono::microseconds next_clip_min_raw_ts) {
  const std::chrono::microseconds step =
      std::max(std::chrono::microseconds(1), prev_frame_duration);
  const std::chrono::microseconds next_start_pts =
      last_written_video_time + step;
  return {next_start_pts - next_clip_min_raw_ts, next_start_pts};
}

bool IsCleanReorderBoundary(bool has_next_sample,
                            std::chrono::microseconds next_raw_ts,
                            bool next_is_key_frame,
                            std::chrono::microseconds segment_max_raw_ts) {
  if (!has_next_sample || next_is_key_frame) {
    return true;
  }
  return next_raw_ts >= segment_max_raw_ts;
}

std::chrono::microseconds ComputeSwitchPrerollRunway(
    std::chrono::microseconds switch_every) {
  return std::clamp<std::chrono::microseconds>(
      switch_every, std::chrono::seconds(1), std::chrono::seconds(2));
}

std::chrono::microseconds ComputeNextSwitchMediaTimeAfterLoop(
    std::chrono::microseconds next_switch_media_time,
    std::chrono::microseconds prev_loop_media_time,
    std::chrono::microseconds switch_every,
    std::chrono::microseconds new_loop_start_time) {
  const std::chrono::microseconds remaining =
      std::clamp(next_switch_media_time - prev_loop_media_time,
                 std::chrono::microseconds::zero(), switch_every);
  return new_loop_start_time + remaining;
}

OverlapSchedule ClassifyOverlapSchedule(int overlap_ms) {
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

bool ShouldUseDecodeToTextureForIteration(ConcurrentMode mode,
                                          bool base_is_decode_to_texture,
                                          int iteration) {
  if (mode != ConcurrentMode::kOverlap) {
    return base_is_decode_to_texture;
  }
  return (iteration % 2 == 0) ? base_is_decode_to_texture
                              : !base_is_decode_to_texture;
}

bool ShouldRecreateHolder(int holder_recreate_every, int iteration) {
  return holder_recreate_every > 0 && iteration > 0 &&
         (iteration % holder_recreate_every) == 0;
}

void AppendSecondaryError(std::optional<ConcurrentErrorInput>* target,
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

MergedConcurrentError MergeConcurrentPlayerErrors(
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

std::string ResolveConcurrentIterationStatus(
    std::string_view main_status,
    bool has_main_player_error,
    bool main_initialized,
    bool has_secondary_error,
    ConcurrentMode concurrent_mode,
    std::optional<std::string_view> hung_step,
    bool main_error_is_surface_lost,
    bool secondary_error_is_surface_lost) {
  std::string status(main_status);
  if (has_main_player_error) {
    if (main_error_is_surface_lost) {
      status = kStatusSurfaceLost;
    } else if (status == kStatusOk || status == kStatusAbortedCreating ||
               status == kStatusAbortedInitialized) {
      status = kStatusError;
    } else if (status == kStatusAbortedPreroll || status == kStatusAbandoned) {
      status =
          main_initialized ? kStatusPresentingFailed : kStatusInitializeFailed;
    } else if (status == kStatusAbortedSeeking ||
               status == kStatusSeekAbandoned) {
      status = kStatusSeekFailed;
    }
  }
  if (has_secondary_error &&
      (status == kStatusOk || IsExpectedStressStatus(status))) {
    if (secondary_error_is_surface_lost) {
      status = kStatusSurfaceLost;
    } else {
      status = (concurrent_mode == ConcurrentMode::kHolder)
                   ? kStatusHolderError
                   : kStatusOverlapError;
    }
  }
  if (hung_step) {
    status = std::string(*hung_step) + kStatusHungSuffix;
  }
  return status;
}

bool ParseBoundedDouble(const std::string& value,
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

VideoPlaybackProgress EvaluateVideoPlaybackProgress(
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

VideoPlaybackProgress EvaluateVideoPlaybackPasses(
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

std::string FormatVideoStallMessage(const VideoPlaybackProgress& progress,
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

bool ParseStartTrigger(std::string_view raw,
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
    const std::string path(raw.substr(kFilePrefixLen));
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

bool ShouldArmStartTrigger(StartTriggerMode mode,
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

bool SurfaceReturnTriggerTracker::Update(bool surface_available,
                                         bool* out_just_lost) {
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

SurfaceTriggerState DecodeSurfaceTriggerState(int64_t live,
                                              int64_t ever_lost,
                                              int64_t return_generation) {
  SurfaceTriggerState state;
  state.surface_live = live != 0;
  state.ever_lost = ever_lost != 0;
  state.return_generation = return_generation;
  return state;
}

void SurfaceReturnTriggerLatch::BeginWait() {
  saw_lost_this_wait_ = false;
  latched_on_first_poll_ = false;
  polled_in_wait_ = false;
}

bool SurfaceReturnTriggerLatch::Poll(const SurfaceTriggerState& state,
                                     bool native_surface_available,
                                     bool* out_just_lost) {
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

void SurfaceReturnTriggerLatch::SyncGeneration(int64_t return_generation) {
  if (return_generation > consumed_generation_) {
    consumed_generation_ = return_generation;
  }
}

FileTriggerPollResult PollAndConsumeFileTrigger(const std::string& path) {
  FileTriggerPollResult result;
  struct stat st;
  if (stat(path.c_str(), &st) != 0) {
    return result;
  }
  result.fired = true;
  if (unlink(path.c_str()) != 0 && errno != ENOENT) {
    result.unlink_errno = errno;
  }
  return result;
}

void ReleaseUnusedHeapMemory() {
#if defined(__ANDROID__) && defined(M_PURGE)
  if (__builtin_available(android 28, *)) {
    mallopt(M_PURGE, 0);
  }
#elif defined(__GLIBC__)
  malloc_trim(0);
#endif
}

}  // namespace starboard
