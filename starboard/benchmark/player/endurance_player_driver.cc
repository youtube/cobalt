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

#include "starboard/benchmark/player/endurance_player_driver.h"

#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "starboard/benchmark/player/endurance_stress_support.h"
#include "starboard/common/check_op.h"
#include "starboard/common/log.h"
#include "starboard/configuration_constants.h"
#include "starboard/decode_target.h"
#include "starboard/extension/experimental/experimental_features.h"
#include "starboard/extension/player_settings.h"
#include "starboard/system.h"

namespace starboard {
namespace {

// Returns true if |filename| can be opened from the directory that
// ResolveTestFileName() in
// starboard/shared/starboard/player/file_cache_reader.cc picks for it. Keep the
// two in sync.
// VideoDmpReader SB_CHECKs that the file exists, so checking first turns a
// missing file into an error instead of a crash.
bool TestFileExists(std::string_view filename) {
  std::vector<char> content_path(kSbFileMaxPath + 1);
  if (!SbSystemGetPath(kSbSystemPathContentDirectory, content_path.data(),
                       content_path.size())) {
    return false;
  }
  const std::string content(content_path.data());
  const std::string sep(1, kSbFileSepChar);
  const std::string path_inside_content = sep + "test" + sep + "starboard" +
                                          sep + "shared" + sep + "starboard" +
                                          sep + "player" + sep + "testdata";
  const size_t last_sep = content.find_last_of(kSbFileSepChar);
  const std::string candidates[] = {
      content + path_inside_content,
      content.substr(0, last_sep) + sep + "starboard" + sep +
          content.substr(last_sep + 1) + path_inside_content,
      "/sdcard/chromium_tests_root" + path_inside_content,
  };
  for (const std::string& directory : candidates) {
    struct stat info;
    if (stat(directory.c_str(), &info) == 0 && S_ISDIR(info.st_mode)) {
      const std::string path = directory + sep + std::string(filename);
      return stat(path.c_str(), &info) == 0 && S_ISREG(info.st_mode) &&
             access(path.c_str(), R_OK) == 0;
    }
  }
  return false;
}

constexpr size_t kMinSwitchPrerollFrames = 24;
// Keep video writes bounded near real-time during ABR switching so switches
// happen while MediaCodec is actively decoding rather than queuing 512 frames
// (~21 s) ahead, while staying strictly above Play()'s 2 s kMinRunway.
constexpr std::chrono::microseconds kSwitchWriteTriggerAhead =
    std::chrono::milliseconds(2'500);
constexpr std::chrono::microseconds kSwitchWriteFillAhead =
    std::chrono::milliseconds(3'000);

// The error messages of this file end up in the CSV of the test, so they carry
// no source location, which Failure() would add.
Unexpected<std::string> Error(std::string message) {
  return Unexpected(std::move(message));
}

// In decode-to-texture mode, platforms without an internal video renderer
// sink (such as Linux) only advance VideoRendererImpl and release cached
// frames when SbPlayerGetCurrentFrame() is polled. Poll at ~60 Hz while
// feeding, waiting or playing so decoder buffers can drain.
constexpr auto kDecodeTargetPollInterval = std::chrono::milliseconds(16);
// Upper bound on how long the loop of Play() sleeps, so that the media time
// is sampled and |on_progress| is called regularly even when no samples are
// requested.
constexpr auto kPlayPollInterval = std::chrono::milliseconds(50);
// See ReadPlayProgress().
constexpr std::chrono::microseconds kMinRunway = std::chrono::seconds(2);

// The reads of the media time over the steady spans of Play(), and what the
// spans add up to; see PlaybackResult for what a steady span is.
class SteadySpans {
 public:
  using Clock = EndurancePlayerDriver::Clock;

  // Adds a read to the current span.
  void AddRead(std::chrono::microseconds media_time, Clock::time_point time) {
    span_.push_back({media_time, time});
  }

  // Ends the current span. It counts if it is long enough.
  void CommitSpan();

  std::chrono::microseconds media_time() const { return media_time_; }
  Clock::duration wall() const { return wall_; }
  int count() const { return count_; }
  std::chrono::microseconds max_residual_time() const { return max_residual_; }
  // The rate over all spans that count, weighted by their wall time; not set
  // without one.
  std::optional<double> rate() const;

 private:
  struct Read {
    std::chrono::microseconds media_time;
    Clock::time_point time;
  };

  std::vector<Read> span_;
  std::chrono::microseconds media_time_{0};
  Clock::duration wall_ = Clock::duration::zero();
  int count_ = 0;
  std::chrono::microseconds max_residual_{0};
  double rate_times_wall_ = 0.0;
};

void SteadySpans::CommitSpan() {
  if (span_.size() >= 2 && span_.back().time - span_.front().time >=
                               EndurancePlayerDriver::kMinSteadySpan) {
    const Clock::duration wall = span_.back().time - span_.front().time;
    media_time_ += span_.back().media_time - span_.front().media_time;
    wall_ += wall;
    ++count_;
    // Least-squares line of media time over wall time, in seconds from the
    // first read: its slope is the rate, and the largest distance of a
    // read from it tells a stall (a kink) from a clock that is slow
    // throughout (a straight line).
    double sum_t = 0, sum_m = 0, sum_tt = 0, sum_tm = 0;
    for (const Read& read : span_) {
      const double t =
          std::chrono::duration<double>(read.time - span_.front().time).count();
      const double m = std::chrono::duration<double>(read.media_time -
                                                     span_.front().media_time)
                           .count();
      sum_t += t;
      sum_m += m;
      sum_tt += t * t;
      sum_tm += t * m;
    }
    const double n = static_cast<double>(span_.size());
    const double denominator = n * sum_tt - sum_t * sum_t;
    if (denominator > 0) {
      const double slope = (n * sum_tm - sum_t * sum_m) / denominator;
      const double intercept = (sum_m - slope * sum_t) / n;
      double max_residual = 0;
      for (const Read& read : span_) {
        const double t =
            std::chrono::duration<double>(read.time - span_.front().time)
                .count();
        const double m = std::chrono::duration<double>(read.media_time -
                                                       span_.front().media_time)
                             .count();
        max_residual =
            std::max(max_residual, std::abs(m - (intercept + slope * t)));
      }
      rate_times_wall_ += slope * std::chrono::duration<double>(wall).count();
      max_residual_ = std::max(
          max_residual_,
          std::chrono::microseconds(static_cast<int64_t>(max_residual * 1e6)));
    }
  }
  span_.clear();
}

std::optional<double> SteadySpans::rate() const {
  if (wall_ <= Clock::duration::zero()) {
    return std::nullopt;
  }
  return rate_times_wall_ / std::chrono::duration<double>(wall_).count();
}

const char* VideoCodecName(SbMediaVideoCodec codec) {
  switch (codec) {
    case kSbMediaVideoCodecNone:
      return "none";
    case kSbMediaVideoCodecH264:
      return "H264";
    case kSbMediaVideoCodecH265:
      return "H265";
    case kSbMediaVideoCodecMpeg2:
      return "MPEG2";
    case kSbMediaVideoCodecTheora:
      return "Theora";
    case kSbMediaVideoCodecVc1:
      return "VC1";
    case kSbMediaVideoCodecAv1:
      return "AV1";
    case kSbMediaVideoCodecVp8:
      return "VP8";
    case kSbMediaVideoCodecVp9:
      return "VP9";
    case kSbMediaVideoCodecAv2:
      return "AV2";
  }
  return "unknown";
}

}  // namespace

// The state of one call of Play(), shared by its steps.
struct EndurancePlayerDriver::PlayState {
  PlaybackResult result;
  Clock::time_point start;
  Clock::time_point end;
  // The media time at which a loop ends; not positive if nothing bounds it.
  std::chrono::microseconds loop_duration{0};
  bool has_video = false;
  // True while the video frames of the current pass are still to be counted.
  bool pass_active = false;
  bool poll_decode_target = false;
  Clock::time_point next_decode_target_poll;
  SbPlayerInfo info = {};
  int start_total_video_frames = 0;
  int start_dropped_video_frames = 0;
  // The media time at which the current loop started, the last one read, and
  // the highest one read in this loop. The player extrapolates the media time
  // between its periodic updates and can report a lower one after an update,
  // so the time played is taken from the last one read, not from the highest.
  std::chrono::microseconds loop_start_time{0};
  std::chrono::microseconds loop_media_time{0};
  std::chrono::microseconds loop_highest_time{0};
  Clock::time_point last_advance;
  // The extrapolated media time advances even if the player has stopped
  // working, so also require that the player keeps calling back for as long
  // as it still has input to ask for.
  int64_t last_callback_count = -1;
  Clock::time_point last_activity;
  // When the media time of the current loop was first seen to move.
  std::optional<Clock::time_point> loop_moved_time;
  SteadySpans steady_spans;
  // What WaitForPlayWork() found to do, each time round the loop.
  bool write_audio = false;
  bool write_video = false;
  bool end_of_stream = false;
};

EndurancePlayerDriver::EndurancePlayerDriver(
    FakeGraphicsContextProvider* shared_graphics_context_provider) {
  if (shared_graphics_context_provider) {
    graphics_context_provider_ = shared_graphics_context_provider;
  } else {
    owned_graphics_context_provider_ =
        std::make_unique<FakeGraphicsContextProvider>();
    graphics_context_provider_ = owned_graphics_context_provider_.get();
  }
  ConfigureExperimentalFeaturesForCurrentThread({});
}

EndurancePlayerDriver::EndurancePlayerDriver(DeferGraphicsContextProvider) {
  ConfigureExperimentalFeaturesForCurrentThread({});
}

EndurancePlayerDriver::~EndurancePlayerDriver() {
  SB_CHECK(thread_checker_.CalledOnValidThread());
  DestroyPlayer();
}

void EndurancePlayerDriver::SetSharedGraphicsContextProvider(
    FakeGraphicsContextProvider* provider) {
  SB_CHECK(thread_checker_.CalledOnValidThread());
  SB_CHECK(!SbPlayerIsValid(player_));
  SB_CHECK(provider);
  owned_graphics_context_provider_.reset();
  graphics_context_provider_ = provider;
}

void EndurancePlayerDriver::ClearLoadedDmpFiles() {
  SB_CHECK(thread_checker_.CalledOnValidThread());
  SB_CHECK(!SbPlayerIsValid(player_));

  loaded_audio_dmps_.clear();
  loaded_video_dmps_.clear();
  audio_reader_ = nullptr;
  video_reader_ = nullptr;
  active_video_dmp_ = nullptr;
  audio_mime_ = nullptr;
  video_mime_ = nullptr;
  video_timestamps_ = nullptr;
  active_switch_clips_.clear();
  written_video_timestamps_.clear();
}

void EndurancePlayerDriver::CopyCachedCreationSpecsFrom(
    const EndurancePlayerDriver& other) {
  SB_CHECK(thread_checker_.CalledOnValidThread());
  SB_CHECK(!SbPlayerIsValid(player_));

  cached_audio_specs_ = other.cached_audio_specs_;
  cached_video_specs_ = other.cached_video_specs_;
}

Result<void> EndurancePlayerDriver::LoadDmpFiles(std::string_view audio_file,
                                                 std::string_view video_file) {
  SB_CHECK(thread_checker_.CalledOnValidThread());
  SB_CHECK(!SbPlayerIsValid(player_));
  return LoadDmpFilesInternal(audio_file, video_file);
}

Result<EndurancePlayerDriver::LoadedDmp*> EndurancePlayerDriver::LoadAudioDmp(
    std::string_view audio_file) {
  auto it = loaded_audio_dmps_.find(audio_file);
  if (it != loaded_audio_dmps_.end()) {
    return &it->second;
  }
  const std::string name(audio_file);
  if (!TestFileExists(name)) {
    return Error("Cannot find audio DMP file " + name);
  }
  auto reader = std::make_unique<VideoDmpReader>(
      name.c_str(), VideoDmpReader::kDisableReadOnDemand);
  if (reader->number_of_audio_buffers() == 0) {
    return Error("No audio samples in " + name);
  }
  std::string mime = reader->audio_mime_type();
  cached_audio_specs_.insert_or_assign(
      name, CachedAudioSpec{reader->audio_stream_info(), mime});
  it = loaded_audio_dmps_
           .emplace(name, LoadedDmp{std::move(reader), std::move(mime)})
           .first;
  return &it->second;
}

Result<EndurancePlayerDriver::LoadedDmp*> EndurancePlayerDriver::LoadVideoDmp(
    std::string_view video_file) {
  auto it = loaded_video_dmps_.find(video_file);
  if (it != loaded_video_dmps_.end()) {
    return &it->second;
  }
  const std::string name(video_file);
  if (!TestFileExists(name)) {
    return Error("Cannot find video DMP file " + name);
  }
  auto reader = std::make_unique<VideoDmpReader>(
      name.c_str(), VideoDmpReader::kDisableReadOnDemand);
  if (reader->number_of_video_buffers() == 0) {
    return Error("No video samples in " + name);
  }
  std::string mime = reader->video_mime_type();
  cached_video_specs_.insert_or_assign(
      name, CachedVideoSpec{reader->video_stream_info(), mime,
                            reader->video_codec()});
  it = loaded_video_dmps_
           .emplace(name, LoadedDmp{std::move(reader), std::move(mime)})
           .first;
  return &it->second;
}

// static
void EndurancePlayerDriver::IndexVideoSamples(LoadedDmp* dmp) {
  const size_t count = dmp->reader->number_of_video_buffers();
  dmp->video_timestamps.reserve(count);
  std::chrono::microseconds min_raw_from_kf = std::chrono::microseconds::max();
  for (size_t i = 0; i < count; ++i) {
    const SbPlayerSampleInfo sample =
        dmp->reader->GetPlayerSampleInfo(kSbMediaTypeVideo, i);
    const std::chrono::microseconds timestamp(sample.timestamp);
    dmp->video_timestamps.push_back(timestamp);
    if (dmp->first_keyframe_index == std::string::npos &&
        sample.video_sample_info.is_key_frame) {
      dmp->first_keyframe_index = i;
      dmp->frame_width = sample.video_sample_info.stream_info.frame_width;
      dmp->frame_height = sample.video_sample_info.stream_info.frame_height;
    }
    if (dmp->first_keyframe_index != std::string::npos) {
      min_raw_from_kf = std::min(min_raw_from_kf, timestamp);
    }
  }
  if (dmp->first_keyframe_index != std::string::npos) {
    dmp->min_raw_timestamp_from_keyframe = min_raw_from_kf;
  }
  std::sort(dmp->video_timestamps.begin(), dmp->video_timestamps.end());
  dmp->frame_duration =
      ComputeClipFrameDuration(dmp->video_timestamps, dmp->reader->video_fps());
}

Result<void> EndurancePlayerDriver::LoadDmpFilesInternal(
    std::string_view audio_file,
    std::string_view video_file) {
  SB_CHECK(thread_checker_.CalledOnValidThread());

  // Parse DMP files upfront (kDisableReadOnDemand) and cache them by name so
  // lazy file reads, sample allocations, and multi-clip switching never happen
  // inside timed iterations.
  if (audio_file.empty()) {
    audio_reader_ = nullptr;
    audio_mime_ = nullptr;
  } else {
    Result<LoadedDmp*> audio = LoadAudioDmp(audio_file);
    if (!audio) {
      return Unexpected(std::move(audio.error()));
    }
    audio_reader_ = audio.value()->reader.get();
    audio_mime_ = &audio.value()->mime;
  }

  if (video_file.empty()) {
    video_reader_ = nullptr;
    active_video_dmp_ = nullptr;
    video_mime_ = nullptr;
    video_timestamps_ = nullptr;
  } else {
    Result<LoadedDmp*> video = LoadVideoDmp(video_file);
    if (!video) {
      return Unexpected(std::move(video.error()));
    }
    LoadedDmp* dmp = video.value();
    video_reader_ = dmp->reader.get();
    active_video_dmp_ = dmp;
    video_mime_ = &dmp->mime;
    if (dmp->video_timestamps.empty()) {
      IndexVideoSamples(dmp);
    }
    video_timestamps_ = &dmp->video_timestamps;
  }

  return Success();
}

Result<void> EndurancePlayerDriver::SetupVideoSwitchClips(
    std::string_view audio_file,
    std::string_view video_file) {
  SB_CHECK(thread_checker_.CalledOnValidThread());

  if (video_file.empty() || video_switch_config_.video_files.empty() ||
      video_switch_config_.switch_every <= Clock::duration::zero()) {
    return Success();
  }

  const VideoSwitchLadder ladder =
      BuildVideoSwitchLadder(video_file, video_switch_config_.video_files);
  if (ladder.clips.size() < 2) {
    return Error("Video switch ladder has fewer than 2 clips");
  }
  const SbMediaVideoCodec expected_codec = video_reader_->video_codec();
  std::vector<SwitchClip> resolved;
  resolved.reserve(ladder.clips.size());
  for (const std::string& clip_name : ladder.clips) {
    auto it = loaded_video_dmps_.find(clip_name);
    if (it == loaded_video_dmps_.end()) {
      if (Result<void> loaded = LoadDmpFilesInternal(audio_file, clip_name);
          !loaded) {
        return loaded;
      }
      it = loaded_video_dmps_.find(clip_name);
    }
    if (it == loaded_video_dmps_.end() ||
        it->second.first_keyframe_index == std::string::npos ||
        it->second.reader->video_codec() != expected_codec) {
      return Error("Invalid or mismatched-codec switch clip: " + clip_name);
    }
    resolved.push_back({clip_name, &it->second});
  }
  // Restore the initial clip as active.
  if (Result<void> restored = LoadDmpFilesInternal(audio_file, video_file);
      !restored) {
    return restored;
  }
  active_switch_clips_ = std::move(resolved);
  initial_switch_index_ = ladder.start_index;
  active_switch_index_ = ladder.start_index;
  video_switch_every_ = std::chrono::duration_cast<std::chrono::microseconds>(
      video_switch_config_.switch_every);
  video_switch_enabled_ = true;
  return Success();
}

Result<void> EndurancePlayerDriver::EnsureDmpFilesLoadedForActivePlayer(
    std::string_view audio_file,
    std::string_view video_file) {
  SB_CHECK(thread_checker_.CalledOnValidThread());
  SB_CHECK(SbPlayerIsValid(player_));
  SB_CHECK(initial_seek_pending_);

  if (Result<void> loaded = LoadDmpFilesInternal(audio_file, video_file);
      !loaded) {
    return loaded;
  }
  return SetupVideoSwitchClips(audio_file, video_file);
}

void EndurancePlayerDriver::SetVideoSwitchConfig(
    const VideoSwitchConfig& config) {
  SB_CHECK(thread_checker_.CalledOnValidThread());
  SB_CHECK(!SbPlayerIsValid(player_));
  video_switch_config_ = config;
}

Result<void> EndurancePlayerDriver::ValidateVideoSwitchClips(
    std::string_view audio_file,
    const std::vector<std::string>& initial_videos,
    const std::vector<std::string>& switch_videos,
    SbPlayerOutputMode output_mode,
    bool clear_after_validation) {
  SB_CHECK(thread_checker_.CalledOnValidThread());
  SB_CHECK(!SbPlayerIsValid(player_));

  if (initial_videos.empty() || switch_videos.empty()) {
    return Error(
        "Both initial video clips and --endurance_switch_videos must be "
        "non-empty");
  }

  std::vector<std::string> all_videos;
  all_videos.reserve(initial_videos.size() + switch_videos.size());
  all_videos.insert(all_videos.end(), initial_videos.begin(),
                    initial_videos.end());
  all_videos.insert(all_videos.end(), switch_videos.begin(),
                    switch_videos.end());

  SbMediaVideoCodec expected_codec = kSbMediaVideoCodecNone;
  std::string expected_clip_name;
  for (const std::string& clip_name : all_videos) {
    if (Result<void> loaded = LoadDmpFiles(audio_file, clip_name); !loaded) {
      return loaded;
    }
    if (!IsOutputModeSupportedForDmpFiles(output_mode)) {
      return Error("Output mode is not supported for switch clip " + clip_name);
    }
    SB_CHECK(active_video_dmp_);
    if (active_video_dmp_->first_keyframe_index == std::string::npos) {
      return Error("Video clip " + clip_name + " has no keyframe");
    }
    const SbMediaVideoCodec clip_codec = video_reader_->video_codec();
    if (expected_codec == kSbMediaVideoCodecNone) {
      expected_codec = clip_codec;
      expected_clip_name = clip_name;
    } else if (clip_codec != expected_codec) {
      return Error(
          "Mixed video codecs in --endurance_video / --endurance_switch_videos "
          "are not supported (MediaCodecVideoDecoder requires a single codec): "
          "'" +
          expected_clip_name + "' (" + VideoCodecName(expected_codec) +
          ") vs '" + clip_name + "' (" + VideoCodecName(clip_codec) + ")");
    }
    if (clear_after_validation) {
      ClearLoadedDmpFiles();
    }
  }

  for (const std::string& initial_video : initial_videos) {
    if (BuildVideoSwitchLadder(initial_video, switch_videos).clips.size() < 2) {
      return Error(
          "--endurance_switch_videos must contain at least 2 clips (or a clip "
          "different from --endurance_video='" +
          initial_video + "')");
    }
  }
  return Success();
}

bool EndurancePlayerDriver::IsOutputModeSupportedForDmpFiles(
    SbPlayerOutputMode output_mode) {
  SB_CHECK(thread_checker_.CalledOnValidThread());

  return IsOutputModeSupported(GetCreationParamForDmpFiles(output_mode));
}

std::chrono::microseconds EndurancePlayerDriver::GetDuration() const {
  SB_CHECK(thread_checker_.CalledOnValidThread());
  if (audio_reader_ && video_reader_) {
    return std::chrono::microseconds(std::min(audio_reader_->audio_duration(),
                                              video_reader_->video_duration()));
  }
  if (video_reader_) {
    return std::chrono::microseconds(video_reader_->video_duration());
  }
  return std::chrono::microseconds(
      audio_reader_ ? audio_reader_->audio_duration() : 0);
}

std::optional<SbPlayerCreationParam>
EndurancePlayerDriver::GetCreationParamFromCachedSpecs(
    std::string_view audio_file,
    std::string_view video_file,
    SbPlayerOutputMode output_mode) const {
  SbPlayerCreationParam creation_param = {};
  creation_param.drm_system = kSbDrmSystemInvalid;
  creation_param.output_mode = output_mode;

  if (!audio_file.empty()) {
    auto it = cached_audio_specs_.find(audio_file);
    if (it == cached_audio_specs_.end()) {
      return std::nullopt;
    }
    it->second.stream_info.ConvertTo(&creation_param.audio_stream_info);
    creation_param.audio_stream_info.mime = it->second.mime.c_str();
  } else {
    creation_param.audio_stream_info.codec = kSbMediaAudioCodecNone;
  }

  if (!video_file.empty()) {
    auto it = cached_video_specs_.find(video_file);
    if (it == cached_video_specs_.end()) {
      return std::nullopt;
    }
    it->second.stream_info.ConvertTo(&creation_param.video_stream_info);
    creation_param.video_stream_info.color_metadata =
        ApplyColorMetadataOverride(
            creation_param.video_stream_info.color_metadata);
    creation_param.video_stream_info.mime = it->second.mime.c_str();
  } else {
    creation_param.video_stream_info.codec = kSbMediaVideoCodecNone;
  }

  return creation_param;
}

void EndurancePlayerDriver::ResetStateForNewPlayer() {
  initialize_times_ = {};
  {
    std::lock_guard<std::mutex> lock(mutex_);
    error_occurred_ = false;
    stop_playback_requested_ = false;
    player_error_.reset();
    received_player_states_.clear();
    initialized_time_.reset();
    presenting_time_.reset();
    callback_count_ = 0;
    audio_needs_data_ = false;
    video_needs_data_ = false;
    ticket_ = SB_PLAYER_INITIAL_TICKET;
    pending_video_samples_.clear();
    current_seek_time_ = std::chrono::microseconds::zero();
    video_count_phase_ = VideoCountPhase::kNone;
    pass_written_video_frames_ = 0;
    pass_consumed_preroll_video_frames_ = 0;
    pass_consumed_play_video_frames_ = 0;
  }

  active_switch_clips_.clear();
  video_switch_enabled_ = false;
  video_switch_in_playback_ = false;
  video_switch_every_ = std::chrono::microseconds::zero();
  initial_switch_index_ = 0;
  active_switch_index_ = 0;
  video_timestamp_offset_ = std::chrono::microseconds::zero();
  last_seek_time_ = std::chrono::microseconds::zero();
  video_frames_written_since_seek_ = 0;
  segment_frames_written_ = 0;
  segment_max_raw_ts_ = std::chrono::microseconds::min();
  next_switch_media_time_ = std::chrono::microseconds::zero();
  playback_media_time_ = std::chrono::microseconds::zero();
  playback_video_switches_ = 0;
  written_video_timestamps_.clear();

  seek_color_phase_ = 0;
  initial_seek_pending_ = true;
}

EndurancePlayerDriver::PhaseResult EndurancePlayerDriver::CreatePlayerOnly(
    std::string_view audio_file,
    std::string_view video_file,
    SbPlayerOutputMode output_mode,
    bool defer_sample_load) {
  SB_CHECK(thread_checker_.CalledOnValidThread());
  SB_CHECK_EQ(player_, kSbPlayerInvalid);
  SB_CHECK(graphics_context_provider_);

  ResetStateForNewPlayer();

  std::optional<SbPlayerCreationParam> creation_param;
  if (defer_sample_load) {
    creation_param =
        GetCreationParamFromCachedSpecs(audio_file, video_file, output_mode);
  }
  if (!creation_param) {
    if (Result<void> loaded = LoadDmpFilesInternal(audio_file, video_file);
        !loaded) {
      SB_LOG(ERROR) << loaded.error();
      return PhaseResult::kFailed;
    }
    if (Result<void> set_up = SetupVideoSwitchClips(audio_file, video_file);
        !set_up) {
      SB_LOG(ERROR) << set_up.error();
      return PhaseResult::kFailed;
    }
    creation_param = GetCreationParamForDmpFiles(output_mode);
  }
  if (!IsOutputModeSupported(*creation_param)) {
    return PhaseResult::kOutputModeNotSupported;
  }

  output_mode_ = output_mode;

  initialize_times_.create_start = Clock::now();
  SbPlayer player =
      SbPlayerCreate(GetWindow(), &*creation_param, DeallocateSampleCallback,
                     DecoderStatusCallback, PlayerStatusCallback,
                     PlayerErrorCallback, this, GetDecoderTargetProvider());

  if (!SbPlayerIsValid(player)) {
    SB_LOG(ERROR) << "SbPlayerCreate failed";
    output_mode_ = kSbPlayerOutputModeInvalid;
    return PhaseResult::kFailed;
  }

  initialize_times_.created = Clock::now();
  player_ = player;
  return PhaseResult::kOk;
}

EndurancePlayerDriver::PhaseResult
EndurancePlayerDriver::WaitInitializedAndStartZeroSeek(
    Clock::duration timeout,
    std::optional<Clock::time_point> hard_deadline) {
  SB_CHECK(thread_checker_.CalledOnValidThread());
  SB_CHECK(SbPlayerIsValid(player_));

  {
    std::unique_lock<std::mutex> lock(mutex_);
    const Clock::time_point stall_deadline = Clock::now() + timeout;
    const Clock::time_point wait_deadline =
        hard_deadline.has_value() ? std::min(stall_deadline, *hard_deadline)
                                  : stall_deadline;
    condition_variable_.wait_until(lock, wait_deadline, [this] {
      return error_occurred_ ||
             (ticket_ == SB_PLAYER_INITIAL_TICKET &&
              received_player_states_.count(kSbPlayerStateInitialized) > 0);
    });
    if (error_occurred_) {
      lock.unlock();
      SB_LOG(ERROR) << "Player failed to reach kSbPlayerStateInitialized";
      return PhaseResult::kFailed;
    }
    if (ticket_ != SB_PLAYER_INITIAL_TICKET ||
        received_player_states_.count(kSbPlayerStateInitialized) == 0) {
      const auto now = Clock::now();
      if (now >= stall_deadline) {
        lock.unlock();
        SB_LOG(ERROR) << "Player failed to reach kSbPlayerStateInitialized";
        return PhaseResult::kFailed;
      }
      if (hard_deadline.has_value() && now >= *hard_deadline) {
        return PhaseResult::kDeadlineExceeded;
      }
      lock.unlock();
      SB_LOG(ERROR) << "Player failed to reach kSbPlayerStateInitialized";
      return PhaseResult::kFailed;
    }
    initialize_times_.initialized = initialized_time_;
  }

  // Start the playback pipeline at 1.0x so seek benchmarks measure seeking an
  // actively playing player.
  Seek(std::chrono::microseconds::zero());
  SbPlayerSetPlaybackRate(player_, 1.0);

  return PhaseResult::kOk;
}

EndurancePlayerDriver::InitResult EndurancePlayerDriver::InitializePlayer(
    std::string_view audio_file,
    std::string_view video_file,
    SbPlayerOutputMode output_mode) {
  switch (CreatePlayerOnly(audio_file, video_file, output_mode)) {
    case PhaseResult::kOk:
      break;
    case PhaseResult::kOutputModeNotSupported:
      return InitResult::kOutputModeNotSupported;
    case PhaseResult::kFailed:
    case PhaseResult::kDeadlineExceeded:
      return InitResult::kFailed;
  }
  if (WaitInitializedAndStartZeroSeek() != PhaseResult::kOk) {
    return InitResult::kFailed;
  }
  return InitResult::kOk;
}

SbPlayer EndurancePlayerDriver::DetachPlayer() {
  SB_CHECK(thread_checker_.CalledOnValidThread());

  {
    std::lock_guard<std::mutex> lock(mutex_);
    video_count_phase_ = VideoCountPhase::kNone;
  }
  SbPlayer detached = player_;
  player_ = kSbPlayerInvalid;
  output_mode_ = kSbPlayerOutputModeInvalid;
  video_switch_enabled_ = false;
  video_switch_in_playback_ = false;
  active_switch_clips_.clear();
  video_timestamp_offset_ = std::chrono::microseconds::zero();
  written_video_timestamps_.clear();
  return detached;
}

void EndurancePlayerDriver::DestroyPlayer() {
  SB_CHECK(thread_checker_.CalledOnValidThread());

  SbPlayer player_to_destroy = DetachPlayer();
  if (SbPlayerIsValid(player_to_destroy)) {
    SbPlayerDestroy(player_to_destroy);
  }
}

void EndurancePlayerDriver::RequestStopPlayback() {
  std::lock_guard<std::mutex> lock(mutex_);
  stop_playback_requested_ = true;
  condition_variable_.notify_all();
}

bool EndurancePlayerDriver::IsStopPlaybackRequested() {
  std::lock_guard<std::mutex> lock(mutex_);
  return stop_playback_requested_;
}

std::optional<EndurancePlayerDriver::PlayerError>
EndurancePlayerDriver::GetPlayerError() {
  std::lock_guard<std::mutex> lock(mutex_);
  return player_error_;
}

EndurancePlayerDriver::Clock::time_point
EndurancePlayerDriver::GetPresentingTime() {
  std::lock_guard<std::mutex> lock(mutex_);
  SB_CHECK(presenting_time_.has_value());
  return *presenting_time_;
}

// static
bool EndurancePlayerDriver::IsOutputModeSupported(
    const SbPlayerCreationParam& creation_param) {
  return creation_param.output_mode != kSbPlayerOutputModeInvalid &&
         SbPlayerGetPreferredOutputMode(&creation_param) ==
             creation_param.output_mode;
}

SbMediaColorMetadata EndurancePlayerDriver::ApplyColorMetadataOverride(
    const SbMediaColorMetadata& base) const {
  SbMediaColorMetadata out = base;
  ColorMetadataMode effective_mode = color_metadata_mode_;
  if (effective_mode == ColorMetadataMode::kAbrBt709Bt601) {
    if (seek_color_phase_ % 2 == 1) {
      effective_mode = ColorMetadataMode::kBt601;
    } else {
      out.primaries = kSbMediaPrimaryIdBt709;
      out.transfer = kSbMediaTransferIdBt709;
      out.matrix = kSbMediaMatrixIdBt709;
      out.range = kSbMediaRangeIdLimited;
      out.max_cll = 0;
      out.max_fall = 0;
      out.mastering_metadata = {};
      return out;
    }
  }
  switch (effective_mode) {
    case ColorMetadataMode::kDefault:
    case ColorMetadataMode::kAbrBt709Bt601:
      return out;
    case ColorMetadataMode::kHdr10:
      out.primaries = kSbMediaPrimaryIdBt2020;
      out.transfer = kSbMediaTransferIdSmpteSt2084;
      out.matrix = kSbMediaMatrixIdBt2020NonconstantLuminance;
      out.range = kSbMediaRangeIdLimited;
      out.max_cll = 1000;
      out.max_fall = 200;
      return out;
    case ColorMetadataMode::kBt601:
      out.primaries = kSbMediaPrimaryIdSmpte170M;
      out.transfer = kSbMediaTransferIdSmpte170M;
      out.matrix = kSbMediaMatrixIdSmpte170M;
      out.range = kSbMediaRangeIdLimited;
      out.max_cll = 0;
      out.max_fall = 0;
      out.mastering_metadata = {};
      return out;
  }
  return out;
}

SbPlayerCreationParam EndurancePlayerDriver::GetCreationParamForDmpFiles(
    SbPlayerOutputMode output_mode) {
  SbPlayerCreationParam creation_param = {};
  creation_param.drm_system = kSbDrmSystemInvalid;
  creation_param.output_mode = output_mode;

  if (audio_reader_) {
    audio_reader_->audio_stream_info().ConvertTo(
        &creation_param.audio_stream_info);
    creation_param.audio_stream_info.mime = audio_mime_->c_str();
  } else {
    creation_param.audio_stream_info.codec = kSbMediaAudioCodecNone;
  }

  if (video_reader_) {
    video_reader_->video_stream_info().ConvertTo(
        &creation_param.video_stream_info);
    creation_param.video_stream_info.color_metadata =
        ApplyColorMetadataOverride(
            creation_param.video_stream_info.color_metadata);
    creation_param.video_stream_info.mime = video_mime_->c_str();
  } else {
    creation_param.video_stream_info.codec = kSbMediaVideoCodecNone;
  }
  return creation_param;
}

bool EndurancePlayerDriver::FeedUntilPresenting(Clock::duration timeout) {
  return FeedUntilPresentingWithDeadline(timeout, std::nullopt) ==
         FeedResult::kPresenting;
}

EndurancePlayerDriver::WriteDecision EndurancePlayerDriver::DecideWritesLocked(
    Clock::time_point now,
    bool audio_allowed,
    bool video_allowed) const {
  WriteDecision decision;
  if (audio_allowed && audio_reader_ && !audio_eos_written_ &&
      audio_needs_data_) {
    if (now >= NextWriteTime(kSbMediaTypeAudio)) {
      decision.audio = true;
    } else {
      decision.held_until = NextWriteTime(kSbMediaTypeAudio);
    }
  }
  if (video_allowed && video_reader_ && !video_eos_written_ &&
      video_needs_data_) {
    if (now >= NextWriteTime(kSbMediaTypeVideo)) {
      decision.video = true;
    } else {
      decision.held_until =
          std::min(decision.held_until, NextWriteTime(kSbMediaTypeVideo));
    }
  }
  return decision;
}

void EndurancePlayerDriver::WaitForFeedEvent(
    std::unique_lock<std::mutex>* lock,
    Clock::time_point deadline,
    Clock::time_point held_until,
    std::optional<Clock::time_point> hard_deadline,
    std::optional<Clock::time_point> next_decode_target_poll) {
  const Clock::time_point effective_deadline =
      hard_deadline.has_value() ? std::min(deadline, *hard_deadline) : deadline;
  const Clock::time_point effective_held =
      hard_deadline.has_value() ? std::min(held_until, *hard_deadline)
                                : held_until;
  const Clock::time_point wait_deadline =
      std::min(effective_held,
               next_decode_target_poll.has_value()
                   ? std::min(effective_deadline, *next_decode_target_poll)
                   : effective_deadline);
  condition_variable_.wait_until(*lock, wait_deadline);
}

EndurancePlayerDriver::FeedResult
EndurancePlayerDriver::FeedUntilPresentingWithDeadline(
    Clock::duration timeout,
    std::optional<Clock::time_point> hard_deadline) {
  SB_CHECK(thread_checker_.CalledOnValidThread());

  const bool poll_decode_target =
      output_mode_ == kSbPlayerOutputModeDecodeToTexture;
  // The deadline is pushed out whenever samples are written, bounding how long
  // the player may go without making progress rather than total feed time.
  // When |hard_deadline| is set, total feed time is also capped at that point.
  const auto initial_now = Clock::now();
  auto deadline = initial_now + timeout;
  auto next_decode_target_poll = initial_now + kDecodeTargetPollInterval;

  while (true) {
    WriteDecision write;
    bool need_decode_target_poll = false;

    {
      std::unique_lock<std::mutex> lock(mutex_);
      if (error_occurred_) {
        SB_LOG(ERROR) << "Player reported an error while feeding data";
        return FeedResult::kError;
      }
      if (received_player_states_.count(kSbPlayerStatePresenting) > 0) {
        return FeedResult::kPresenting;
      }
      if (stop_playback_requested_) {
        return FeedResult::kDeadlineExceeded;
      }

      const auto now = Clock::now();
      const bool preroll_video_capped =
          video_switch_enabled_ &&
          video_frames_written_since_seek_ >= kMinSwitchPrerollFrames &&
          last_written_video_time_ >=
              last_seek_time_ + ComputeSwitchPrerollRunway(video_switch_every_);
      // A stream that wants data but that the feed model holds back is
      // written once its time has come; that wait is not the player's.
      write = DecideWritesLocked(now, /*audio_allowed=*/true,
                                 /*video_allowed=*/!preroll_video_capped);
      if (write.held_until != Clock::time_point::max()) {
        deadline = std::max(deadline, write.held_until + timeout);
      }

      if (!write.audio && !write.video && now >= deadline) {
        SB_LOG(ERROR) << "Timed out waiting for kSbPlayerStatePresenting"
                      << " (audio_needs_data=" << audio_needs_data_
                      << ", video_needs_data=" << video_needs_data_ << ")";
        return FeedResult::kStalled;
      }
      if (hard_deadline.has_value() && now >= *hard_deadline) {
        return FeedResult::kDeadlineExceeded;
      }
      if (poll_decode_target && now >= next_decode_target_poll) {
        need_decode_target_poll = true;
        next_decode_target_poll = now + kDecodeTargetPollInterval;
      }

      if (!write.audio && !write.video && !need_decode_target_poll) {
        WaitForFeedEvent(&lock, deadline, write.held_until, hard_deadline,
                         poll_decode_target
                             ? std::optional(next_decode_target_poll)
                             : std::nullopt);
      }
    }

    if (write.audio) {
      WriteSamples(kSbMediaTypeAudio);
      deadline = Clock::now() + timeout;
    }
    if (write.video) {
      WriteSamples(kSbMediaTypeVideo);
      deadline = Clock::now() + timeout;
    }
    if (need_decode_target_poll) {
      PumpDecodeTarget();
    }
  }
}

EndurancePlayerDriver::PhaseResult EndurancePlayerDriver::FeedFirstBatchOnly(
    Clock::duration timeout,
    std::optional<Clock::time_point> hard_deadline) {
  SB_CHECK(thread_checker_.CalledOnValidThread());
  SB_CHECK(SbPlayerIsValid(player_));
  if (!video_reader_ && !audio_reader_) {
    return PhaseResult::kOk;
  }

  const bool poll_decode_target =
      output_mode_ == kSbPlayerOutputModeDecodeToTexture;
  const bool primary_is_video = (video_reader_ != nullptr);
  const auto initial_now = Clock::now();
  auto deadline = initial_now + timeout;
  auto next_decode_target_poll = initial_now + kDecodeTargetPollInterval;
  bool wrote_audio = false;
  bool wrote_video = false;

  while (true) {
    WriteDecision write;
    bool need_decode_target_poll = false;

    {
      std::unique_lock<std::mutex> lock(mutex_);
      if (error_occurred_) {
        SB_LOG(ERROR) << "Player reported an error while feeding first batch";
        return PhaseResult::kFailed;
      }
      if ((primary_is_video && wrote_video) ||
          (!primary_is_video && wrote_audio)) {
        return PhaseResult::kOk;
      }

      const auto now = Clock::now();
      write = DecideWritesLocked(now, /*audio_allowed=*/!wrote_audio,
                                 /*video_allowed=*/!wrote_video);
      if (write.held_until != Clock::time_point::max()) {
        deadline = std::max(deadline, write.held_until + timeout);
      }

      if (!write.audio && !write.video && now >= deadline) {
        SB_LOG(ERROR) << "Timed out waiting to feed first sample batch"
                      << " (audio_needs_data=" << audio_needs_data_
                      << ", video_needs_data=" << video_needs_data_ << ")";
        return PhaseResult::kFailed;
      }
      if (hard_deadline.has_value() && now >= *hard_deadline) {
        return PhaseResult::kDeadlineExceeded;
      }
      if (poll_decode_target && now >= next_decode_target_poll) {
        need_decode_target_poll = true;
        next_decode_target_poll = now + kDecodeTargetPollInterval;
      }

      if (!write.audio && !write.video && !need_decode_target_poll) {
        WaitForFeedEvent(&lock, deadline, write.held_until, hard_deadline,
                         poll_decode_target
                             ? std::optional(next_decode_target_poll)
                             : std::nullopt);
      }
    }

    if (write.audio) {
      WriteSamples(kSbMediaTypeAudio);
      wrote_audio = true;
      deadline = Clock::now() + timeout;
    }
    if (write.video) {
      WriteSamples(kSbMediaTypeVideo);
      wrote_video = true;
      deadline = Clock::now() + timeout;
    }
    if (need_decode_target_poll) {
      PumpDecodeTarget();
    }
  }
}

EndurancePlayerDriver::PlaybackResult EndurancePlayerDriver::Play(
    Clock::duration duration,
    const std::function<void()>& on_progress,
    Clock::duration timeout) {
  SB_CHECK(thread_checker_.CalledOnValidThread());
  SB_CHECK(SbPlayerIsValid(player_));

  PlayState state;
  state.poll_decode_target = output_mode_ == kSbPlayerOutputModeDecodeToTexture;
  // In continuous ABR switch mode, video never emits EOS and seamlessly wraps
  // or switches clips with monotonic timestamps, so only audio bounds a loop.
  state.loop_duration =
      video_switch_enabled_
          ? std::chrono::microseconds(
                audio_reader_ ? audio_reader_->audio_duration() : 0)
          : GetDuration();
  state.has_video = (video_reader_ != nullptr);
  state.result.has_video = state.has_video;
  state.pass_active = state.has_video;
  state.start = Clock::now();
  state.end = state.start + duration;
  state.next_decode_target_poll = state.start;

  {
    std::lock_guard<std::mutex> lock(mutex_);
    video_count_phase_ =
        state.has_video ? VideoCountPhase::kPlayback : VideoCountPhase::kNone;
  }
  struct ActivePlaybackGuard {
    EndurancePlayerDriver* helper;
    ~ActivePlaybackGuard() {
      std::lock_guard<std::mutex> lock(helper->mutex_);
      helper->video_count_phase_ = VideoCountPhase::kNone;
    }
  } active_playback_guard{this};

  SbPlayerGetInfo(player_, &state.info);
  state.start_total_video_frames = state.info.total_video_frames;
  state.start_dropped_video_frames = state.info.dropped_video_frames;
  state.loop_start_time =
      std::chrono::microseconds(state.info.current_media_timestamp);
  state.loop_media_time = state.loop_start_time;
  state.loop_highest_time = state.loop_start_time;
  playback_start_time_ = state.start;
  playback_media_time_ = state.loop_media_time;
  playback_video_switches_ = 0;
  if (video_switch_enabled_) {
    video_switch_in_playback_ = true;
    next_switch_media_time_ = state.loop_start_time + video_switch_every_;
  }
  state.last_advance = state.start;
  state.last_activity = state.start;

  while (Clock::now() < state.end) {
    if (!WaitForPlayWork(&state)) {
      break;
    }
    if (state.write_audio) {
      WriteSamples(kSbMediaTypeAudio);
    }
    if (state.write_video) {
      WriteSamples(kSbMediaTypeVideo);
    }
    if (state.poll_decode_target &&
        Clock::now() >= state.next_decode_target_poll) {
      PumpDecodeTarget();
      state.next_decode_target_poll = Clock::now() + kDecodeTargetPollInterval;
    }

    if (!ReadPlayProgress(&state, timeout)) {
      break;
    }
    if (on_progress) {
      on_progress();
    }

    if (state.end_of_stream ||
        (state.loop_duration > std::chrono::microseconds::zero() &&
         state.loop_media_time >= state.loop_duration)) {
      if (Clock::now() >= state.end || IsStopPlaybackRequested()) {
        // The clip and the phase end together: do not start a pass that
        // would not be played.
        break;
      }
      if (!RestartPlayLoop(&state, timeout)) {
        break;
      }
      if (on_progress) {
        on_progress();
      }
    }
  }

  return FinishPlay(&state);
}

bool EndurancePlayerDriver::WaitForPlayWork(PlayState* state) {
  std::unique_lock<std::mutex> lock(mutex_);
  if (error_occurred_) {
    SB_LOG(ERROR) << "Player reported an error during playback";
    state->result.status = PlaybackStatus::kError;
    return false;
  }
  if (stop_playback_requested_) {
    return false;
  }
  state->end_of_stream =
      received_player_states_.count(kSbPlayerStateEndOfStream) > 0;
  const Clock::time_point now = Clock::now();
  const bool video_within_horizon =
      !video_switch_enabled_ ||
      last_written_video_time_ <
          state->loop_media_time + kSwitchWriteTriggerAhead;
  const WriteDecision write = DecideWritesLocked(
      now, /*audio_allowed=*/true, /*video_allowed=*/video_within_horizon);
  state->write_audio = write.audio;
  state->write_video = write.video;
  if (!state->end_of_stream && !write.audio && !write.video) {
    Clock::time_point wait_deadline =
        std::min({state->end, now + kPlayPollInterval, write.held_until});
    if (state->poll_decode_target) {
      wait_deadline = std::min(wait_deadline, state->next_decode_target_poll);
    }
    condition_variable_.wait_until(lock, wait_deadline);
    if (error_occurred_) {
      SB_LOG(ERROR) << "Player reported an error during playback";
      state->result.status = PlaybackStatus::kError;
      return false;
    }
    if (stop_playback_requested_) {
      return false;
    }
  }
  if (callback_count_ != state->last_callback_count) {
    state->last_callback_count = callback_count_;
    state->last_activity = Clock::now();
  }
  return true;
}

bool EndurancePlayerDriver::ReadPlayProgress(PlayState* state,
                                             Clock::duration timeout) {
  PlaybackResult& result = state->result;
  const Clock::time_point before_read = Clock::now();
  SbPlayerGetInfo(player_, &state->info);
  state->loop_media_time =
      std::chrono::microseconds(state->info.current_media_timestamp);
  playback_media_time_ = state->loop_media_time;
  const Clock::time_point now = Clock::now();
  if (!result.early_dropped_video_frames &&
      now - state->start >= kEarlyDropWindow) {
    result.early_dropped_video_frames =
        state->info.dropped_video_frames - state->start_dropped_video_frames;
  }
  const Clock::time_point read_time = before_read + (now - before_read) / 2;
  if (!state->loop_moved_time &&
      state->loop_media_time > state->loop_start_time) {
    state->loop_moved_time = read_time;
  }
  // The start guard counts from when the media time was first seen to
  // move, not from presenting: an audio sink can start late.
  if (state->loop_moved_time && !state->end_of_stream &&
      read_time - *state->loop_moved_time >= kSteadySpanStartGuard &&
      (state->loop_duration <= std::chrono::microseconds::zero() ||
       state->loop_media_time <= state->loop_duration - kSteadySpanEndGuard)) {
    state->steady_spans.AddRead(state->loop_media_time, read_time);
  }
  if (state->loop_media_time > state->loop_highest_time) {
    state->loop_highest_time = state->loop_media_time;
    state->last_advance = now;
  } else if (now - state->last_advance >= timeout) {
    SB_LOG(ERROR) << "Media time stopped advancing at "
                  << state->loop_highest_time.count() << " us during playback";
    result.status = PlaybackStatus::kStalled;
    return false;
  }
  // A player can hold many samples ahead and then ask for nothing for a
  // long time (the Android video decoder takes hundreds of frames), so
  // silence only counts against it while a stream that still has samples
  // to come is written less than |kMinRunway| ahead of the media time: a
  // working player would be asking for more by then.
  const bool audio_short =
      audio_reader_ && !audio_eos_written_ &&
      last_written_audio_time_ - state->loop_media_time < kMinRunway;
  const bool video_short =
      video_reader_ && !video_eos_written_ &&
      last_written_video_time_ - state->loop_media_time < kMinRunway;
  if (!audio_short && !video_short) {
    state->last_activity = now;
  } else if (now - state->last_activity >= timeout) {
    SB_LOG(ERROR) << "Player stopped calling back at media time "
                  << state->loop_media_time.count() << " us during playback";
    result.status = PlaybackStatus::kStalled;
    return false;
  }
  return true;
}

void EndurancePlayerDriver::CommitVideoPass(PlayState* state, int pass_due) {
  if (!state->pass_active) {
    return;
  }
  int pass_written = 0;
  int pass_preroll = 0;
  int pass_play = 0;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    pass_written = pass_written_video_frames_;
    pass_preroll = pass_consumed_preroll_video_frames_;
    pass_play = pass_consumed_play_video_frames_;
    pass_written_video_frames_ = 0;
    pass_consumed_preroll_video_frames_ = 0;
    pass_consumed_play_video_frames_ = 0;
    video_count_phase_ = VideoCountPhase::kNone;
  }
  const int pass_total = pass_preroll + pass_play;
  PlaybackResult& result = state->result;
  result.pass_written_video_frames += pass_written;
  result.consumed_video_frames_preroll += pass_preroll;
  result.consumed_video_frames_play += pass_play;
  result.consumed_video_frames += pass_total;
  result.effective_consumed_video_frames +=
      std::min(std::max(0, pass_due), pass_total);
  state->pass_active = false;
}

bool EndurancePlayerDriver::RestartPlayLoop(PlayState* state,
                                            Clock::duration timeout) {
  PlaybackResult& result = state->result;
  result.media_advanced +=
      std::max(std::chrono::microseconds::zero(),
               state->loop_media_time - state->loop_start_time);
  const int pass_due =
      CountVideoFramesBetween(state->loop_start_time, state->loop_media_time);
  result.total_video_frames += pass_due;
  CommitVideoPass(state, pass_due);
  state->steady_spans.CommitSpan();
  const std::chrono::microseconds prev_loop_media_time = state->loop_media_time;
  Seek(std::chrono::microseconds::zero());
  if (video_switch_enabled_) {
    video_switch_in_playback_ = false;
  }
  const bool presenting = FeedUntilPresenting(timeout);
  // Count the next loop from where the player is once it presents again,
  // which is not necessarily 0.
  SbPlayerGetInfo(player_, &state->info);
  state->loop_start_time =
      std::chrono::microseconds(state->info.current_media_timestamp);
  state->loop_media_time = state->loop_start_time;
  state->loop_highest_time = state->loop_start_time;
  playback_media_time_ = state->loop_media_time;
  if (video_switch_enabled_) {
    video_switch_in_playback_ = true;
    next_switch_media_time_ = ComputeNextSwitchMediaTimeAfterLoop(
        next_switch_media_time_, prev_loop_media_time, video_switch_every_,
        state->loop_start_time);
  }
  if (!presenting) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      video_count_phase_ = VideoCountPhase::kNone;
    }
    if (GetPlayerError()) {
      result.status = PlaybackStatus::kError;
    } else if (!IsStopPlaybackRequested()) {
      result.status = PlaybackStatus::kStalled;
    }
    return false;
  }
  {
    std::lock_guard<std::mutex> lock(mutex_);
    video_count_phase_ =
        state->has_video ? VideoCountPhase::kPlayback : VideoCountPhase::kNone;
  }
  state->pass_active = state->has_video;
  ++result.loops;
  state->last_advance = Clock::now();
  state->last_activity = state->last_advance;
  state->loop_moved_time.reset();
  return true;
}

EndurancePlayerDriver::PlaybackResult EndurancePlayerDriver::FinishPlay(
    PlayState* state) {
  PlaybackResult& result = state->result;
  SbPlayerGetInfo(player_, &state->info);
  if (result.status == PlaybackStatus::kOk) {
    state->loop_media_time =
        std::chrono::microseconds(state->info.current_media_timestamp);
    state->steady_spans.CommitSpan();
  }
  result.media_advanced +=
      std::max(std::chrono::microseconds::zero(),
               state->loop_media_time - state->loop_start_time);
  const int final_pass_due =
      state->pass_active ? CountVideoFramesBetween(state->loop_start_time,
                                                   state->loop_media_time)
                         : 0;
  result.total_video_frames += final_pass_due;
  CommitVideoPass(state, final_pass_due);
  result.written_video_frames =
      state->info.total_video_frames - state->start_total_video_frames;
  result.dropped_video_frames =
      state->info.dropped_video_frames - state->start_dropped_video_frames;
  result.steady_media = state->steady_spans.media_time();
  result.steady_wall = state->steady_spans.wall();
  result.steady_spans = state->steady_spans.count();
  result.steady_max_residual = state->steady_spans.max_residual_time();
  result.steady_rate = state->steady_spans.rate();
  video_switch_in_playback_ = false;
  result.video_switches = playback_video_switches_;
  result.wall = Clock::now() - state->start;
  return result;
}

int EndurancePlayerDriver::CountVideoFramesBetween(
    std::chrono::microseconds start_time,
    std::chrono::microseconds end_time) const {
  if (end_time <= start_time) {
    return 0;
  }
  if (video_switch_enabled_) {
    int count = 0;
    for (std::chrono::microseconds ts : written_video_timestamps_) {
      if (ts >= start_time && ts < end_time) {
        ++count;
      }
    }
    return count;
  }
  if (!video_timestamps_) {
    return 0;
  }
  const auto begin = std::lower_bound(video_timestamps_->begin(),
                                      video_timestamps_->end(), start_time);
  const auto end = std::lower_bound(begin, video_timestamps_->end(), end_time);
  return static_cast<int>(end - begin);
}

int EndurancePlayerDriver::PrepareSeek(std::chrono::microseconds seek_time) {
  SB_CHECK(thread_checker_.CalledOnValidThread());

  if (initial_seek_pending_) {
    initial_seek_pending_ = false;
  } else {
    ++seek_color_phase_;
  }

  const size_t audio_start_index = FindAudioStartIndex(seek_time);
  size_t video_start_index = 0;
  if (video_switch_enabled_ && !active_switch_clips_.empty()) {
    if (!video_switch_in_playback_) {
      active_switch_index_ = initial_switch_index_;
      const SwitchClip& clip = active_switch_clips_[active_switch_index_];
      video_reader_ = clip.dmp->reader.get();
      active_video_dmp_ = clip.dmp;
      video_mime_ = &clip.dmp->mime;
      video_timestamps_ = &clip.dmp->video_timestamps;
      video_timestamp_offset_ = std::chrono::microseconds::zero();
      video_start_index = FindVideoStartIndex(seek_time);
    } else {
      // Loop seek inside Play(): keep the current clip in the ABR ladder and
      // restart from its initial keyframe aligned at |seek_time|.
      const SwitchClip& clip = active_switch_clips_[active_switch_index_];
      video_reader_ = clip.dmp->reader.get();
      active_video_dmp_ = clip.dmp;
      video_mime_ = &clip.dmp->mime;
      video_timestamps_ = &clip.dmp->video_timestamps;
      video_start_index = clip.dmp->first_keyframe_index;
      video_timestamp_offset_ =
          seek_time - clip.dmp->min_raw_timestamp_from_keyframe;
    }
  } else {
    video_timestamp_offset_ = std::chrono::microseconds::zero();
    video_start_index = FindVideoStartIndex(seek_time);
  }

  audio_eos_written_ = false;
  video_eos_written_ = false;
  next_audio_sample_index_ = audio_start_index;
  next_video_sample_index_ = video_start_index;
  last_seek_time_ = seek_time;
  video_frames_written_since_seek_ = 0;
  segment_frames_written_ = 0;
  segment_max_raw_ts_ = std::chrono::microseconds::min();
  written_video_timestamps_.clear();
  last_written_audio_time_ = seek_time;
  last_written_video_time_ = seek_time;
  feed_not_before_ = Clock::now() + feed_model_.first_write_delay;
  next_audio_write_ = Clock::time_point();
  next_video_write_ = Clock::time_point();

  std::lock_guard<std::mutex> lock(mutex_);
  current_seek_time_ = std::max(seek_time, std::chrono::microseconds::zero());
  video_count_phase_ =
      video_reader_ ? VideoCountPhase::kPreroll : VideoCountPhase::kNone;
  pass_written_video_frames_ = 0;
  pass_consumed_preroll_video_frames_ = 0;
  pass_consumed_play_video_frames_ = 0;
  audio_needs_data_ = false;
  video_needs_data_ = false;
  received_player_states_.clear();
  presenting_time_.reset();
  return ++ticket_;
}

bool EndurancePlayerDriver::WaitForPlayerState(SbPlayerState state,
                                               int ticket,
                                               Clock::duration timeout) {
  SB_CHECK(thread_checker_.CalledOnValidThread());

  std::unique_lock<std::mutex> lock(mutex_);
  condition_variable_.wait_for(lock, timeout, [this, state, ticket] {
    return error_occurred_ ||
           (ticket == ticket_ && received_player_states_.count(state) > 0);
  });
  return !error_occurred_ && ticket == ticket_ &&
         received_player_states_.count(state) > 0;
}

// static
void EndurancePlayerDriver::DeallocateSampleCallback(
    SbPlayer player,
    void* context,
    const void* sample_buffer) {
  EndurancePlayerDriver* helper = static_cast<EndurancePlayerDriver*>(context);
  std::lock_guard<std::mutex> lock(helper->mutex_);
  auto it = helper->pending_video_samples_.find(sample_buffer);
  if (it == helper->pending_video_samples_.end() || it->second.empty()) {
    return;
  }
  const PendingVideoSample sample = it->second.front();
  it->second.pop_front();
  if (it->second.empty()) {
    helper->pending_video_samples_.erase(it);
  }
  if (sample.ticket == helper->ticket_ && sample.count_for_pass) {
    if (helper->video_count_phase_ == VideoCountPhase::kPreroll) {
      ++helper->pass_consumed_preroll_video_frames_;
    } else if (helper->video_count_phase_ == VideoCountPhase::kPlayback) {
      ++helper->pass_consumed_play_video_frames_;
    }
  }
}

// static
void EndurancePlayerDriver::DecoderStatusCallback(SbPlayer player,
                                                  void* context,
                                                  SbMediaType type,
                                                  SbPlayerDecoderState state,
                                                  int ticket) {
  EndurancePlayerDriver* helper = static_cast<EndurancePlayerDriver*>(context);
  std::lock_guard<std::mutex> lock(helper->mutex_);
  if (ticket != helper->ticket_) {
    return;
  }

  ++helper->callback_count_;
  if (type == kSbMediaTypeAudio) {
    helper->audio_needs_data_ = (state == kSbPlayerDecoderStateNeedsData);
  } else if (type == kSbMediaTypeVideo) {
    helper->video_needs_data_ = (state == kSbPlayerDecoderStateNeedsData);
  }

  helper->condition_variable_.notify_all();
}

// static
void EndurancePlayerDriver::PlayerStatusCallback(SbPlayer player,
                                                 void* context,
                                                 SbPlayerState state,
                                                 int ticket) {
  EndurancePlayerDriver* helper = static_cast<EndurancePlayerDriver*>(context);
  std::lock_guard<std::mutex> lock(helper->mutex_);
  if (ticket != helper->ticket_) {
    return;
  }

  ++helper->callback_count_;
  helper->received_player_states_.insert(state);
  if (state == kSbPlayerStateInitialized &&
      !helper->initialized_time_.has_value()) {
    helper->initialized_time_ = Clock::now();
  }
  if (state == kSbPlayerStatePresenting &&
      !helper->presenting_time_.has_value()) {
    helper->presenting_time_ = Clock::now();
  }

  helper->condition_variable_.notify_all();
}

// static
void EndurancePlayerDriver::PlayerErrorCallback(SbPlayer player,
                                                void* context,
                                                SbPlayerError error,
                                                const char* message) {
  SB_LOG(ERROR) << "Player error " << error << ": " << (message ? message : "");
  EndurancePlayerDriver* helper = static_cast<EndurancePlayerDriver*>(context);

  // Set the flag under the mutex so that the notification cannot slip in
  // between a waiter's predicate check and its wait.
  std::lock_guard<std::mutex> lock(helper->mutex_);
  helper->error_occurred_ = true;
  if (!helper->player_error_.has_value()) {
    helper->player_error_ = PlayerError{error, message ? message : ""};
  }
  helper->condition_variable_.notify_all();
}

bool EndurancePlayerDriver::SetExperimentalFeatures(
    const std::map<std::string, int64_t>& features) {
  SB_CHECK(thread_checker_.CalledOnValidThread());
  return ConfigureExperimentalFeaturesForCurrentThread(features);
}

bool EndurancePlayerDriver::SetMaxVideoResolution(
    const std::string& max_video_resolution) {
  SB_CHECK(thread_checker_.CalledOnValidThread());
  auto* player_settings =
      static_cast<const StarboardExtensionPlayerSettingsApi*>(
          SbSystemGetExtension(kStarboardExtensionPlayerSettingsName));
  if (!player_settings ||
      strcmp(player_settings->name, kStarboardExtensionPlayerSettingsName) !=
          0 ||
      player_settings->version < 1 ||
      !player_settings->SetMaxVideoResolutionForCurrentThread) {
    return false;
  }
  player_settings->SetMaxVideoResolutionForCurrentThread(
      max_video_resolution.empty() ? nullptr : max_video_resolution.c_str());
  return true;
}

bool EndurancePlayerDriver::ConfigureExperimentalFeaturesForCurrentThread(
    const std::map<std::string, int64_t>& features) const {
  // Android's SbPlayerCreate() unconditionally calls
  // GetExperimentalFeaturesForCurrentThread(), which SB_CHECKs that
  // SetExperimentalFeaturesForCurrentThread() has been called on the current
  // thread (even when all experimental features use their default values). Go
  // through the Starboard extension rather than the internal C++ function so
  // that the benchmarks also link against a shared Starboard library.
  auto* experimental_features_extension = static_cast<
      const StarboardExtensionExperimentalFeaturesConfigurationApi*>(
      SbSystemGetExtension(
          kStarboardExtensionExperimentalFeaturesConfigurationName));
  if (!experimental_features_extension ||
      strcmp(experimental_features_extension->name,
             kStarboardExtensionExperimentalFeaturesConfigurationName) != 0 ||
      experimental_features_extension->version < 1) {
    return false;
  }

  // The entries only need to outlive the call, which copies them.
  std::vector<StarboardExperimentalFeatureEntry> entries;
  entries.reserve(features.size());
  for (const auto& [key, value] : features) {
    // "SbFeature.<Name>" entries are Starboard features (see
    // starboard/extension/feature_config.h), not experimental features. The
    // endurance test applies them process-wide through ScopedFeatureList.
    if (key.rfind("SbFeature.", 0) == 0) {
      continue;
    }
    entries.push_back({key.c_str(), value});
  }
  StarboardExtensionExperimentalFeatures extension_features = {
      entries.empty() ? nullptr : entries.data(), entries.size()};
  experimental_features_extension->SetExperimentalFeaturesForCurrentThread(
      &extension_features);
  return true;
}

void EndurancePlayerDriver::Seek(std::chrono::microseconds seek_time) {
  int ticket = PrepareSeek(seek_time);
  SbPlayerSeek(player_, seek_time.count(), ticket);
}

void EndurancePlayerDriver::WriteSamples(SbMediaType type) {
  SB_CHECK(thread_checker_.CalledOnValidThread());
  if (!SbPlayerIsValid(player_)) {
    return;
  }

  const bool is_audio = type == kSbMediaTypeAudio;
  VideoDmpReader* reader = is_audio ? audio_reader_ : video_reader_;
  if (!reader) {
    return;
  }

  int max_samples = SbPlayerGetMaximumNumberOfSamplesPerWrite(player_, type);
  if (max_samples <= 0) {
    max_samples = 1;
  }
  if (feed_model_.samples_per_write > 0) {
    max_samples = std::min(max_samples, feed_model_.samples_per_write);
  }
  (is_audio ? next_audio_write_ : next_video_write_) =
      Clock::now() + feed_model_.write_interval;

  if (!is_audio && video_switch_enabled_) {
    WriteSwitchedVideoSamples(max_samples);
    return;
  }

  size_t& next_sample_index =
      is_audio ? next_audio_sample_index_ : next_video_sample_index_;
  bool& eos_written = is_audio ? audio_eos_written_ : video_eos_written_;
  const size_t total_samples = is_audio ? reader->number_of_audio_buffers()
                                        : reader->number_of_video_buffers();

  bool write_end_of_stream = false;
  std::vector<SbPlayerSampleInfo> sample_infos;
  if (next_sample_index >= total_samples) {
    if (eos_written) {
      return;
    }
    eos_written = true;
    write_end_of_stream = true;
  } else {
    const size_t samples_to_write = std::min(static_cast<size_t>(max_samples),
                                             total_samples - next_sample_index);
    sample_infos.reserve(samples_to_write);
    for (size_t i = 0; i < samples_to_write; ++i) {
      SbPlayerSampleInfo sample =
          reader->GetPlayerSampleInfo(type, next_sample_index++);
      if (!is_audio) {
        sample.video_sample_info.stream_info.color_metadata =
            ApplyColorMetadataOverride(
                sample.video_sample_info.stream_info.color_metadata);
      }
      std::chrono::microseconds& last_written_time =
          is_audio ? last_written_audio_time_ : last_written_video_time_;
      last_written_time = std::max(last_written_time,
                                   std::chrono::microseconds(sample.timestamp));
      sample_infos.push_back(sample);
    }
  }

  // Clear |needs_data| under |mutex_| before calling into the player, and
  // release |mutex_| before SbPlayerWriteSamples()/SbPlayerWriteEndOfStream()
  // so synchronous callback implementations cannot deadlock.
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (is_audio) {
      audio_needs_data_ = false;
    } else {
      video_needs_data_ = false;
      if (!write_end_of_stream) {
        for (const SbPlayerSampleInfo& sample : sample_infos) {
          const bool count_for_pass =
              (std::chrono::microseconds(sample.timestamp) >=
               current_seek_time_);
          pending_video_samples_[sample.buffer].push_back(
              PendingVideoSample{ticket_, count_for_pass});
          if (count_for_pass && video_count_phase_ != VideoCountPhase::kNone) {
            ++pass_written_video_frames_;
          }
        }
      }
    }
  }

  if (write_end_of_stream) {
    SbPlayerWriteEndOfStream(player_, type);
  } else {
    SbPlayerWriteSamples(player_, type, sample_infos.data(),
                         static_cast<int>(sample_infos.size()));
  }
}

bool EndurancePlayerDriver::IsAtCleanVideoReorderBoundary() const {
  if (!video_reader_) {
    return true;
  }
  const size_t total = video_reader_->number_of_video_buffers();
  if (next_video_sample_index_ >= total) {
    return true;
  }
  const SbPlayerSampleInfo peek = video_reader_->GetPlayerSampleInfo(
      kSbMediaTypeVideo, next_video_sample_index_);
  return IsCleanReorderBoundary(
      /*has_next_sample=*/true, std::chrono::microseconds(peek.timestamp),
      peek.video_sample_info.is_key_frame, segment_max_raw_ts_);
}

void EndurancePlayerDriver::PerformVideoSwitch() {
  SB_CHECK(video_switch_enabled_);
  SB_CHECK_GE(active_switch_clips_.size(), 2u);

  const SwitchClip& prev_clip = active_switch_clips_[active_switch_index_];
  active_switch_index_ =
      (active_switch_index_ + 1) % active_switch_clips_.size();
  const SwitchClip& next_clip = active_switch_clips_[active_switch_index_];

  const MonotonicTimestampOffset next_start = ComputeMonotonicTimestampOffset(
      last_written_video_time_, prev_clip.dmp->frame_duration,
      next_clip.dmp->min_raw_timestamp_from_keyframe);
  video_timestamp_offset_ = next_start.offset;
  const std::chrono::microseconds next_start_pts = next_start.next_start_pts;

  video_reader_ = next_clip.dmp->reader.get();
  active_video_dmp_ = next_clip.dmp;
  video_mime_ = &next_clip.dmp->mime;
  video_timestamps_ = &next_clip.dmp->video_timestamps;
  next_video_sample_index_ = next_clip.dmp->first_keyframe_index;
  segment_frames_written_ = 0;
  segment_max_raw_ts_ = std::chrono::microseconds::min();
  next_switch_media_time_ = next_start_pts + video_switch_every_;
  ++playback_video_switches_;

  const int64_t wall_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                              Clock::now() - playback_start_time_)
                              .count();
  SB_LOG(INFO) << "Endurance video switch #" << playback_video_switches_
               << ": wall_ms=" << wall_ms << ", media_ms="
               << std::chrono::duration_cast<std::chrono::milliseconds>(
                      playback_media_time_)
                      .count()
               << ", stream_pts_ms="
               << std::chrono::duration_cast<std::chrono::milliseconds>(
                      next_start_pts)
                      .count()
               << ", from=" << prev_clip.name << " ("
               << prev_clip.dmp->frame_width << "x"
               << prev_clip.dmp->frame_height << ")"
               << ", to=" << next_clip.name << " ("
               << next_clip.dmp->frame_width << "x"
               << next_clip.dmp->frame_height << ")";
}

void EndurancePlayerDriver::WriteSwitchedVideoSamples(int max_samples) {
  SB_CHECK(thread_checker_.CalledOnValidThread());
  SB_CHECK(video_reader_);
  SB_CHECK(active_video_dmp_);

  if (video_switch_in_playback_ && segment_frames_written_ > 0 &&
      last_written_video_time_ >= next_switch_media_time_ &&
      IsAtCleanVideoReorderBoundary()) {
    PerformVideoSwitch();
  }

  size_t total_samples = video_reader_->number_of_video_buffers();
  if (next_video_sample_index_ >= total_samples) {
    // Seamlessly wrap the current clip at its first keyframe with monotonic
    // timestamps (never write video EOS during continuous ABR switching).
    if (video_frames_written_since_seek_ > 0) {
      video_timestamp_offset_ =
          ComputeMonotonicTimestampOffset(
              last_written_video_time_, active_video_dmp_->frame_duration,
              active_video_dmp_->min_raw_timestamp_from_keyframe)
              .offset;
    } else {
      video_timestamp_offset_ =
          last_seek_time_ - active_video_dmp_->min_raw_timestamp_from_keyframe;
    }
    next_video_sample_index_ = active_video_dmp_->first_keyframe_index;
    segment_max_raw_ts_ = std::chrono::microseconds::min();
  }

  const std::chrono::microseconds video_write_limit =
      video_switch_in_playback_
          ? (playback_media_time_ + kSwitchWriteFillAhead)
          : (last_seek_time_ + ComputeSwitchPrerollRunway(video_switch_every_));

  const size_t max_in_clip = std::min(static_cast<size_t>(max_samples),
                                      total_samples - next_video_sample_index_);
  SB_CHECK_GT(max_in_clip, 0u);
  std::vector<SbPlayerSampleInfo> sample_infos;
  sample_infos.reserve(max_in_clip);
  for (size_t i = 0; i < max_in_clip; ++i) {
    SbPlayerSampleInfo sample = video_reader_->GetPlayerSampleInfo(
        kSbMediaTypeVideo, next_video_sample_index_++);
    const std::chrono::microseconds raw_ts(sample.timestamp);
    const std::chrono::microseconds timestamp =
        raw_ts + video_timestamp_offset_;
    sample.timestamp = timestamp.count();
    sample.video_sample_info.stream_info.color_metadata =
        ApplyColorMetadataOverride(
            sample.video_sample_info.stream_info.color_metadata);
    segment_max_raw_ts_ = std::max(segment_max_raw_ts_, raw_ts);
    last_written_video_time_ = std::max(last_written_video_time_, timestamp);
    ++segment_frames_written_;
    ++video_frames_written_since_seek_;
    written_video_timestamps_.push_back(timestamp);
    sample_infos.push_back(sample);

    // End the batch cleanly right before a switch so the new clip's keyframe
    // arrives as input_buffers.front() on the next SbPlayerWriteSamples() call.
    if (video_switch_in_playback_ &&
        last_written_video_time_ >= next_switch_media_time_ &&
        IsAtCleanVideoReorderBoundary()) {
      break;
    }
    const bool past_horizon =
        video_switch_in_playback_
            ? (last_written_video_time_ >= video_write_limit)
            : (video_frames_written_since_seek_ >= kMinSwitchPrerollFrames &&
               last_written_video_time_ >= video_write_limit);
    if (past_horizon && IsAtCleanVideoReorderBoundary()) {
      break;
    }
  }

  {
    std::lock_guard<std::mutex> lock(mutex_);
    video_needs_data_ = false;
    for (const SbPlayerSampleInfo& sample : sample_infos) {
      const bool count_for_pass =
          (std::chrono::microseconds(sample.timestamp) >= current_seek_time_);
      pending_video_samples_[sample.buffer].push_back(
          PendingVideoSample{ticket_, count_for_pass});
      if (count_for_pass && video_count_phase_ != VideoCountPhase::kNone) {
        ++pass_written_video_frames_;
      }
    }
  }
  SbPlayerWriteSamples(player_, kSbMediaTypeVideo, sample_infos.data(),
                       static_cast<int>(sample_infos.size()));
}

EndurancePlayerDriver::Clock::time_point EndurancePlayerDriver::NextWriteTime(
    SbMediaType type) const {
  return std::max(feed_not_before_, type == kSbMediaTypeAudio
                                        ? next_audio_write_
                                        : next_video_write_);
}

void EndurancePlayerDriver::PumpDecodeTarget() {
  SB_CHECK(thread_checker_.CalledOnValidThread());
  if (output_mode_ != kSbPlayerOutputModeDecodeToTexture ||
      !SbPlayerIsValid(player_)) {
    return;
  }

  SbPlayer player = player_;
  graphics_context_provider_->RunOnGlesContextThread([player]() {
    SbDecodeTarget frame = SbPlayerGetCurrentFrame(player);
    if (SbDecodeTargetIsValid(frame)) {
      SbDecodeTargetRelease(frame);
    }
  });
}

size_t EndurancePlayerDriver::FindAudioStartIndex(
    std::chrono::microseconds target_time) {
  if (!audio_reader_) {
    return 0;
  }

  size_t num_samples = audio_reader_->number_of_audio_buffers();
  for (size_t i = 0; i < num_samples; ++i) {
    if (audio_reader_->GetPlayerSampleInfo(kSbMediaTypeAudio, i).timestamp >=
        target_time.count()) {
      return i;
    }
  }

  return num_samples;
}

size_t EndurancePlayerDriver::FindVideoStartIndex(
    std::chrono::microseconds target_time) {
  if (!video_reader_) {
    return 0;
  }

  // Video access units are stored in decoding order, so only the timestamps of
  // key frames are guaranteed to be monotonic. Pick the last key frame at or
  // before the target time.
  size_t num_samples = video_reader_->number_of_video_buffers();
  size_t best_index = 0;
  for (size_t i = 0; i < num_samples; ++i) {
    auto sample_info = video_reader_->GetPlayerSampleInfo(kSbMediaTypeVideo, i);
    if (!sample_info.video_sample_info.is_key_frame) {
      continue;
    }
    if (sample_info.timestamp > target_time.count()) {
      break;
    }
    best_index = i;
  }

  return best_index;
}

}  // namespace starboard
