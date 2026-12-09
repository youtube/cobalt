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

#include "starboard/benchmark/player/player_benchmark_helper.h"

#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <string>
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
bool TestFileExists(const char* filename) {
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
      const std::string path = directory + sep + filename;
      return stat(path.c_str(), &info) == 0 && S_ISREG(info.st_mode) &&
             access(path.c_str(), R_OK) == 0;
    }
  }
  return false;
}

constexpr size_t kMinSwitchPrerollFrames = 24;
// Keep video writes bounded near real-time during ABR switching so switches
// happen while MediaCodec is actively decoding rather than queuing 512 frames
// (~21 s) ahead, while staying strictly above Play()'s 2 s kMinRunwayUs.
constexpr int64_t kSwitchWriteTriggerAheadUs = 2'500'000;
constexpr int64_t kSwitchWriteFillAheadUs = 3'000'000;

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

SbPlayerBenchmarkHelper::SbPlayerBenchmarkHelper(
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

SbPlayerBenchmarkHelper::SbPlayerBenchmarkHelper(DeferGraphicsContextProvider) {
  ConfigureExperimentalFeaturesForCurrentThread({});
}

SbPlayerBenchmarkHelper::~SbPlayerBenchmarkHelper() {
  SB_DCHECK(thread_checker_.CalledOnValidThread());
  DestroyPlayer();
}

void SbPlayerBenchmarkHelper::SetSharedGraphicsContextProvider(
    FakeGraphicsContextProvider* provider) {
  SB_DCHECK(thread_checker_.CalledOnValidThread());
  SB_DCHECK(!SbPlayerIsValid(player_));
  SB_CHECK(provider);
  owned_graphics_context_provider_.reset();
  graphics_context_provider_ = provider;
}

void SbPlayerBenchmarkHelper::ClearLoadedDmpFiles() {
  SB_DCHECK(thread_checker_.CalledOnValidThread());
  SB_DCHECK(!SbPlayerIsValid(player_));

  loaded_audio_dmps_.clear();
  loaded_video_dmps_.clear();
  audio_reader_ = nullptr;
  video_reader_ = nullptr;
  active_video_dmp_ = nullptr;
  audio_mime_ = nullptr;
  video_mime_ = nullptr;
  video_timestamps_us_ = nullptr;
  active_switch_clips_.clear();
  written_video_timestamps_us_.clear();
}

void SbPlayerBenchmarkHelper::CopyCachedCreationSpecsFrom(
    const SbPlayerBenchmarkHelper& other) {
  SB_DCHECK(thread_checker_.CalledOnValidThread());
  SB_DCHECK(!SbPlayerIsValid(player_));

  cached_audio_specs_ = other.cached_audio_specs_;
  cached_video_specs_ = other.cached_video_specs_;
}

bool SbPlayerBenchmarkHelper::LoadDmpFiles(const char* audio_file,
                                           const char* video_file,
                                           std::string* out_error) {
  SB_DCHECK(thread_checker_.CalledOnValidThread());
  SB_DCHECK(out_error);
  SB_DCHECK(!SbPlayerIsValid(player_));
  return LoadDmpFilesInternal(audio_file, video_file, out_error);
}

bool SbPlayerBenchmarkHelper::LoadDmpFilesInternal(const char* audio_file,
                                                   const char* video_file,
                                                   std::string* out_error) {
  SB_DCHECK(thread_checker_.CalledOnValidThread());
  SB_DCHECK(out_error);

  // Parse DMP files upfront (kDisableReadOnDemand) and cache them by name so
  // lazy file reads, sample allocations, and multi-clip switching never happen
  // inside timed iterations.
  if (!audio_file) {
    audio_reader_ = nullptr;
    audio_mime_ = nullptr;
  } else {
    auto it = loaded_audio_dmps_.find(audio_file);
    if (it == loaded_audio_dmps_.end()) {
      if (!TestFileExists(audio_file)) {
        *out_error = std::string("Cannot find audio DMP file ") + audio_file;
        return false;
      }
      auto reader = std::make_unique<VideoDmpReader>(
          audio_file, VideoDmpReader::kDisableReadOnDemand);
      if (reader->number_of_audio_buffers() == 0) {
        *out_error = std::string("No audio samples in ") + audio_file;
        return false;
      }
      std::string mime = reader->audio_mime_type();
      cached_audio_specs_[audio_file] =
          CachedAudioSpec{reader->audio_stream_info(), mime};
      it = loaded_audio_dmps_
               .emplace(audio_file,
                        LoadedDmp{std::move(reader), std::move(mime)})
               .first;
    }
    audio_reader_ = it->second.reader.get();
    audio_mime_ = &it->second.mime;
  }

  if (!video_file) {
    video_reader_ = nullptr;
    active_video_dmp_ = nullptr;
    video_mime_ = nullptr;
    video_timestamps_us_ = nullptr;
  } else {
    auto it = loaded_video_dmps_.find(video_file);
    if (it == loaded_video_dmps_.end()) {
      if (!TestFileExists(video_file)) {
        *out_error = std::string("Cannot find video DMP file ") + video_file;
        return false;
      }
      auto reader = std::make_unique<VideoDmpReader>(
          video_file, VideoDmpReader::kDisableReadOnDemand);
      if (reader->number_of_video_buffers() == 0) {
        *out_error = std::string("No video samples in ") + video_file;
        return false;
      }
      std::string mime = reader->video_mime_type();
      cached_video_specs_[video_file] = CachedVideoSpec{
          reader->video_stream_info(), mime, reader->video_codec()};
      it = loaded_video_dmps_
               .emplace(video_file,
                        LoadedDmp{std::move(reader), std::move(mime)})
               .first;
    }
    video_reader_ = it->second.reader.get();
    active_video_dmp_ = &it->second;
    video_mime_ = &it->second.mime;
    if (it->second.video_timestamps_us.empty()) {
      const size_t count = video_reader_->number_of_video_buffers();
      it->second.video_timestamps_us.reserve(count);
      int64_t min_raw_from_kf = std::numeric_limits<int64_t>::max();
      for (size_t i = 0; i < count; ++i) {
        const SbPlayerSampleInfo sample =
            video_reader_->GetPlayerSampleInfo(kSbMediaTypeVideo, i);
        it->second.video_timestamps_us.push_back(sample.timestamp);
        if (it->second.first_keyframe_index == std::string::npos &&
            sample.video_sample_info.is_key_frame) {
          it->second.first_keyframe_index = i;
          it->second.frame_width =
              sample.video_sample_info.stream_info.frame_width;
          it->second.frame_height =
              sample.video_sample_info.stream_info.frame_height;
        }
        if (it->second.first_keyframe_index != std::string::npos) {
          min_raw_from_kf = std::min(min_raw_from_kf, sample.timestamp);
        }
      }
      if (it->second.first_keyframe_index != std::string::npos) {
        it->second.min_raw_timestamp_from_keyframe_us = min_raw_from_kf;
      }
      std::sort(it->second.video_timestamps_us.begin(),
                it->second.video_timestamps_us.end());
      it->second.frame_duration_us = ComputeClipFrameDurationUs(
          it->second.video_timestamps_us, video_reader_->video_fps());
    }
    video_timestamps_us_ = &it->second.video_timestamps_us;
  }

  return true;
}

bool SbPlayerBenchmarkHelper::SetupVideoSwitchClips(const char* audio_file,
                                                    const char* video_file,
                                                    std::string* out_error) {
  SB_DCHECK(thread_checker_.CalledOnValidThread());
  SB_DCHECK(out_error);

  if (!video_file || video_switch_config_.video_files.empty() ||
      video_switch_config_.switch_every <= Clock::duration::zero()) {
    return true;
  }

  size_t start_index = 0;
  const std::vector<std::string> ladder = BuildVideoSwitchLadder(
      video_file, video_switch_config_.video_files, &start_index);
  if (ladder.size() < 2) {
    *out_error = "Video switch ladder has fewer than 2 clips";
    return false;
  }
  const SbMediaVideoCodec expected_codec = video_reader_->video_codec();
  std::vector<SwitchClip> resolved;
  resolved.reserve(ladder.size());
  for (const std::string& clip_name : ladder) {
    auto it = loaded_video_dmps_.find(clip_name);
    if (it == loaded_video_dmps_.end()) {
      if (!LoadDmpFilesInternal(audio_file, clip_name.c_str(), out_error)) {
        return false;
      }
      it = loaded_video_dmps_.find(clip_name);
    }
    if (it == loaded_video_dmps_.end() ||
        it->second.first_keyframe_index == std::string::npos ||
        it->second.reader->video_codec() != expected_codec) {
      *out_error = "Invalid or mismatched-codec switch clip: " + clip_name;
      return false;
    }
    resolved.push_back({clip_name, &it->second});
  }
  // Restore the initial clip as active.
  if (!LoadDmpFilesInternal(audio_file, video_file, out_error)) {
    return false;
  }
  active_switch_clips_ = std::move(resolved);
  initial_switch_index_ = start_index;
  active_switch_index_ = start_index;
  video_switch_every_us_ =
      std::chrono::duration_cast<std::chrono::microseconds>(
          video_switch_config_.switch_every)
          .count();
  video_switch_enabled_ = true;
  return true;
}

bool SbPlayerBenchmarkHelper::EnsureDmpFilesLoadedForActivePlayer(
    const char* audio_file,
    const char* video_file,
    std::string* out_error) {
  SB_DCHECK(thread_checker_.CalledOnValidThread());
  SB_DCHECK(out_error);
  SB_DCHECK(SbPlayerIsValid(player_));
  SB_DCHECK(initial_seek_pending_);

  if (!LoadDmpFilesInternal(audio_file, video_file, out_error)) {
    return false;
  }
  if (!SetupVideoSwitchClips(audio_file, video_file, out_error)) {
    return false;
  }
  return true;
}

void SbPlayerBenchmarkHelper::SetVideoSwitchConfig(
    const VideoSwitchConfig& config) {
  SB_DCHECK(thread_checker_.CalledOnValidThread());
  SB_DCHECK(!SbPlayerIsValid(player_));
  video_switch_config_ = config;
}

bool SbPlayerBenchmarkHelper::ValidateVideoSwitchClips(
    const char* audio_file,
    const std::vector<std::string>& initial_videos,
    const std::vector<std::string>& switch_videos,
    SbPlayerOutputMode output_mode,
    std::string* out_error,
    bool clear_after_validation) {
  SB_DCHECK(thread_checker_.CalledOnValidThread());
  SB_DCHECK(out_error);
  SB_DCHECK(!SbPlayerIsValid(player_));

  if (initial_videos.empty() || switch_videos.empty()) {
    *out_error =
        "Both initial video clips and --endurance_switch_videos must be "
        "non-empty";
    return false;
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
    if (!LoadDmpFiles(audio_file, clip_name.c_str(), out_error)) {
      return false;
    }
    if (!IsOutputModeSupportedForDmpFiles(output_mode)) {
      *out_error = "Output mode is not supported for switch clip " + clip_name;
      return false;
    }
    SB_DCHECK(active_video_dmp_);
    if (active_video_dmp_->first_keyframe_index == std::string::npos) {
      *out_error = "Video clip " + clip_name + " has no keyframe";
      return false;
    }
    const SbMediaVideoCodec clip_codec = video_reader_->video_codec();
    if (expected_codec == kSbMediaVideoCodecNone) {
      expected_codec = clip_codec;
      expected_clip_name = clip_name;
    } else if (clip_codec != expected_codec) {
      *out_error =
          "Mixed video codecs in --endurance_video / --endurance_switch_videos "
          "are not supported (MediaCodecVideoDecoder requires a single codec): "
          "'" +
          expected_clip_name + "' (" + VideoCodecName(expected_codec) +
          ") vs '" + clip_name + "' (" + VideoCodecName(clip_codec) + ")";
      return false;
    }
    if (clear_after_validation) {
      ClearLoadedDmpFiles();
    }
  }

  for (const std::string& initial_video : initial_videos) {
    const std::vector<std::string> ladder =
        BuildVideoSwitchLadder(initial_video, switch_videos, nullptr);
    if (ladder.size() < 2) {
      *out_error =
          "--endurance_switch_videos must contain at least 2 clips (or a clip "
          "different from --endurance_video='" +
          initial_video + "')";
      return false;
    }
  }
  return true;
}

bool SbPlayerBenchmarkHelper::IsOutputModeSupportedForDmpFiles(
    SbPlayerOutputMode output_mode) {
  SB_DCHECK(thread_checker_.CalledOnValidThread());

  SbPlayerCreationParam creation_param;
  GetCreationParamForDmpFiles(output_mode, &creation_param);
  return IsOutputModeSupported(creation_param);
}

int64_t SbPlayerBenchmarkHelper::GetDurationUs() const {
  SB_DCHECK(thread_checker_.CalledOnValidThread());
  if (audio_reader_ && video_reader_) {
    return std::min(audio_reader_->audio_duration(),
                    video_reader_->video_duration());
  }
  if (video_reader_) {
    return video_reader_->video_duration();
  }
  return audio_reader_ ? audio_reader_->audio_duration() : 0;
}

bool SbPlayerBenchmarkHelper::GetCreationParamFromCachedSpecs(
    const char* audio_file,
    const char* video_file,
    SbPlayerOutputMode output_mode,
    SbPlayerCreationParam* out_creation_param) const {
  *out_creation_param = {};
  out_creation_param->drm_system = kSbDrmSystemInvalid;
  out_creation_param->output_mode = output_mode;

  if (audio_file) {
    auto it = cached_audio_specs_.find(audio_file);
    if (it == cached_audio_specs_.end()) {
      return false;
    }
    it->second.stream_info.ConvertTo(&out_creation_param->audio_stream_info);
    out_creation_param->audio_stream_info.mime = it->second.mime.c_str();
  } else {
    out_creation_param->audio_stream_info.codec = kSbMediaAudioCodecNone;
  }

  if (video_file) {
    auto it = cached_video_specs_.find(video_file);
    if (it == cached_video_specs_.end()) {
      return false;
    }
    it->second.stream_info.ConvertTo(&out_creation_param->video_stream_info);
    out_creation_param->video_stream_info.color_metadata =
        ApplyColorMetadataOverride(
            out_creation_param->video_stream_info.color_metadata);
    out_creation_param->video_stream_info.mime = it->second.mime.c_str();
  } else {
    out_creation_param->video_stream_info.codec = kSbMediaVideoCodecNone;
  }

  return true;
}

SbPlayerBenchmarkHelper::PhaseResult SbPlayerBenchmarkHelper::CreatePlayerOnly(
    const char* audio_file,
    const char* video_file,
    SbPlayerOutputMode output_mode,
    InitializeTimes* out_times,
    bool defer_sample_load) {
  SB_DCHECK(thread_checker_.CalledOnValidThread());
  SB_DCHECK_EQ(player_, kSbPlayerInvalid);
  SB_CHECK(graphics_context_provider_);

  InitializeTimes local_times;
  InitializeTimes& times = out_times ? *out_times : local_times;
  times = {};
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
    current_seek_time_us_ = 0;
    video_count_phase_ = VideoCountPhase::kNone;
    pass_written_video_frames_ = 0;
    pass_consumed_preroll_video_frames_ = 0;
    pass_consumed_play_video_frames_ = 0;
  }

  active_switch_clips_.clear();
  video_switch_enabled_ = false;
  video_switch_in_playback_ = false;
  video_switch_every_us_ = 0;
  initial_switch_index_ = 0;
  active_switch_index_ = 0;
  video_timestamp_offset_us_ = 0;
  last_seek_time_us_ = 0;
  video_frames_written_since_seek_ = 0;
  segment_frames_written_ = 0;
  segment_max_raw_ts_us_ = std::numeric_limits<int64_t>::min();
  next_switch_media_us_ = 0;
  playback_media_us_ = 0;
  playback_video_switches_ = 0;
  written_video_timestamps_us_.clear();

  seek_color_phase_ = 0;
  initial_seek_pending_ = true;

  SbPlayerCreationParam creation_param;
  bool used_cached_spec = false;
  if (defer_sample_load) {
    used_cached_spec = GetCreationParamFromCachedSpecs(
        audio_file, video_file, output_mode, &creation_param);
  }
  if (!used_cached_spec) {
    std::string error;
    if (!LoadDmpFilesInternal(audio_file, video_file, &error)) {
      SB_LOG(ERROR) << error;
      return PhaseResult::kFailed;
    }
    if (!SetupVideoSwitchClips(audio_file, video_file, &error)) {
      SB_LOG(ERROR) << error;
      return PhaseResult::kFailed;
    }
    GetCreationParamForDmpFiles(output_mode, &creation_param);
  }
  if (!IsOutputModeSupported(creation_param)) {
    return PhaseResult::kOutputModeNotSupported;
  }

  output_mode_ = output_mode;

  times.create_start = Clock::now();
  SbPlayer player =
      SbPlayerCreate(GetWindow(), &creation_param, DeallocateSampleCallback,
                     DecoderStatusCallback, PlayerStatusCallback,
                     PlayerErrorCallback, this, GetDecoderTargetProvider());

  if (!SbPlayerIsValid(player)) {
    SB_LOG(ERROR) << "SbPlayerCreate failed";
    output_mode_ = kSbPlayerOutputModeInvalid;
    return PhaseResult::kFailed;
  }

  times.created = Clock::now();
  player_ = player;
  return PhaseResult::kOk;
}

SbPlayerBenchmarkHelper::PhaseResult
SbPlayerBenchmarkHelper::WaitInitializedAndStartZeroSeek(
    InitializeTimes* out_times,
    Clock::duration timeout,
    std::optional<Clock::time_point> hard_deadline) {
  SB_DCHECK(thread_checker_.CalledOnValidThread());
  SB_DCHECK(SbPlayerIsValid(player_));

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
    if (out_times) {
      out_times->initialized = initialized_time_;
    }
  }

  // Start the playback pipeline at 1.0x so seek benchmarks measure seeking an
  // actively playing player.
  Seek(0);
  SbPlayerSetPlaybackRate(player_, 1.0);

  return PhaseResult::kOk;
}

SbPlayerBenchmarkHelper::InitResult SbPlayerBenchmarkHelper::InitializePlayer(
    const char* audio_file,
    const char* video_file,
    SbPlayerOutputMode output_mode,
    InitializeTimes* out_times) {
  InitializeTimes local_times;
  InitializeTimes* times_ptr = out_times ? out_times : &local_times;
  switch (CreatePlayerOnly(audio_file, video_file, output_mode, times_ptr)) {
    case PhaseResult::kOk:
      break;
    case PhaseResult::kOutputModeNotSupported:
      return InitResult::kOutputModeNotSupported;
    case PhaseResult::kFailed:
    case PhaseResult::kDeadlineExceeded:
      return InitResult::kFailed;
  }
  if (WaitInitializedAndStartZeroSeek(times_ptr) != PhaseResult::kOk) {
    return InitResult::kFailed;
  }
  return InitResult::kOk;
}

SbPlayer SbPlayerBenchmarkHelper::DetachPlayer() {
  SB_DCHECK(thread_checker_.CalledOnValidThread());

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
  video_timestamp_offset_us_ = 0;
  written_video_timestamps_us_.clear();
  return detached;
}

void SbPlayerBenchmarkHelper::DestroyPlayer() {
  SB_DCHECK(thread_checker_.CalledOnValidThread());

  SbPlayer player_to_destroy = DetachPlayer();
  if (SbPlayerIsValid(player_to_destroy)) {
    SbPlayerDestroy(player_to_destroy);
  }
}

void SbPlayerBenchmarkHelper::RequestStopPlayback() {
  std::lock_guard<std::mutex> lock(mutex_);
  stop_playback_requested_ = true;
  condition_variable_.notify_all();
}

bool SbPlayerBenchmarkHelper::IsStopPlaybackRequested() {
  std::lock_guard<std::mutex> lock(mutex_);
  return stop_playback_requested_;
}

std::optional<SbPlayerBenchmarkHelper::PlayerError>
SbPlayerBenchmarkHelper::GetPlayerError() {
  std::lock_guard<std::mutex> lock(mutex_);
  return player_error_;
}

// static
void SbPlayerBenchmarkHelper::GetCreationParam(
    SbPlayerCreationParam* out_creation_param,
    SbPlayerOutputMode output_mode) {
  SB_DCHECK(out_creation_param);

  *out_creation_param = {};
  out_creation_param->drm_system = kSbDrmSystemInvalid;
  out_creation_param->output_mode = output_mode;

  // 2-byte ISO/IEC 14496-3 AudioSpecificConfig for AAC-LC, 44.1 kHz, stereo.
  static constexpr uint8_t kAacAudioSpecificConfig[] = {0x12, 0x10};
  out_creation_param->audio_stream_info.codec = kSbMediaAudioCodecAac;
  out_creation_param->audio_stream_info.mime =
      "audio/mp4; codecs=\"mp4a.40.2\"; channels=2";
  out_creation_param->audio_stream_info.number_of_channels = 2;
  out_creation_param->audio_stream_info.samples_per_second = 44100;
  out_creation_param->audio_stream_info.bits_per_sample = 16;
  out_creation_param->audio_stream_info.audio_specific_config =
      kAacAudioSpecificConfig;
  out_creation_param->audio_stream_info.audio_specific_config_size =
      sizeof(kAacAudioSpecificConfig);

  out_creation_param->video_stream_info.codec = kSbMediaVideoCodecH264;
  out_creation_param->video_stream_info.mime =
      "video/mp4; codecs=\"avc1.4d402a\"; width=1920; height=1080; "
      "framerate=30";
  out_creation_param->video_stream_info.max_video_capabilities = "";
  out_creation_param->video_stream_info.color_metadata.bits_per_channel = 8;
  out_creation_param->video_stream_info.color_metadata.primaries =
      kSbMediaPrimaryIdBt709;
  out_creation_param->video_stream_info.color_metadata.transfer =
      kSbMediaTransferIdBt709;
  out_creation_param->video_stream_info.color_metadata.matrix =
      kSbMediaMatrixIdBt709;
  out_creation_param->video_stream_info.color_metadata.range =
      kSbMediaRangeIdLimited;
  out_creation_param->video_stream_info.frame_width = 1920;
  out_creation_param->video_stream_info.frame_height = 1080;
}

// static
bool SbPlayerBenchmarkHelper::IsOutputModeSupported(
    const SbPlayerCreationParam& creation_param) {
  return creation_param.output_mode != kSbPlayerOutputModeInvalid &&
         SbPlayerGetPreferredOutputMode(&creation_param) ==
             creation_param.output_mode;
}

SbMediaColorMetadata SbPlayerBenchmarkHelper::ApplyColorMetadataOverride(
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

void SbPlayerBenchmarkHelper::GetCreationParamForDmpFiles(
    SbPlayerOutputMode output_mode,
    SbPlayerCreationParam* out_creation_param) {
  *out_creation_param = {};
  out_creation_param->drm_system = kSbDrmSystemInvalid;
  out_creation_param->output_mode = output_mode;

  if (audio_reader_) {
    audio_reader_->audio_stream_info().ConvertTo(
        &out_creation_param->audio_stream_info);
    out_creation_param->audio_stream_info.mime = audio_mime_->c_str();
  } else {
    out_creation_param->audio_stream_info.codec = kSbMediaAudioCodecNone;
  }

  if (video_reader_) {
    video_reader_->video_stream_info().ConvertTo(
        &out_creation_param->video_stream_info);
    out_creation_param->video_stream_info.color_metadata =
        ApplyColorMetadataOverride(
            out_creation_param->video_stream_info.color_metadata);
    out_creation_param->video_stream_info.mime = video_mime_->c_str();
  } else {
    out_creation_param->video_stream_info.codec = kSbMediaVideoCodecNone;
  }
}

bool SbPlayerBenchmarkHelper::FeedUntilPresenting(
    Clock::time_point* out_presenting_time,
    Clock::duration timeout) {
  return FeedUntilPresentingWithDeadline(out_presenting_time, timeout,
                                         std::nullopt) ==
         FeedResult::kPresenting;
}

SbPlayerBenchmarkHelper::FeedResult
SbPlayerBenchmarkHelper::FeedUntilPresentingWithDeadline(
    Clock::time_point* out_presenting_time,
    Clock::duration timeout,
    std::optional<Clock::time_point> hard_deadline) {
  SB_DCHECK(thread_checker_.CalledOnValidThread());

  // In decode-to-texture mode, platforms without an internal video renderer
  // sink (such as Linux) only advance VideoRendererImpl and release cached
  // frames when SbPlayerGetCurrentFrame() is polled. Poll at ~60 Hz while
  // feeding/waiting so decoder buffers can drain.
  constexpr auto kDecodeTargetPollInterval = std::chrono::milliseconds(16);
  const bool poll_decode_target =
      output_mode_ == kSbPlayerOutputModeDecodeToTexture;
  // The deadline is pushed out whenever samples are written, bounding how long
  // the player may go without making progress rather than total feed time.
  // When |hard_deadline| is set, total feed time is also capped at that point.
  const auto initial_now = Clock::now();
  auto deadline = initial_now + timeout;
  auto next_decode_target_poll = initial_now + kDecodeTargetPollInterval;

  while (true) {
    bool write_audio = false;
    bool write_video = false;
    bool need_decode_target_poll = false;

    {
      std::unique_lock<std::mutex> lock(mutex_);
      if (error_occurred_) {
        SB_LOG(ERROR) << "Player reported an error while feeding data";
        return FeedResult::kError;
      }
      if (received_player_states_.count(kSbPlayerStatePresenting) > 0) {
        if (out_presenting_time) {
          SB_DCHECK(presenting_time_.has_value());
          *out_presenting_time = *presenting_time_;
        }
        return FeedResult::kPresenting;
      }
      if (stop_playback_requested_) {
        return FeedResult::kDeadlineExceeded;
      }

      const auto now = Clock::now();
      // A stream that wants data but that the feed model holds back is
      // written once its time has come; that wait is not the player's.
      Clock::time_point held_until = Clock::time_point::max();
      if (audio_reader_ && !audio_eos_written_ && audio_needs_data_) {
        if (now >= NextWriteTime(kSbMediaTypeAudio)) {
          write_audio = true;
        } else {
          held_until = NextWriteTime(kSbMediaTypeAudio);
        }
      }
      const bool preroll_video_capped =
          video_switch_enabled_ &&
          video_frames_written_since_seek_ >= kMinSwitchPrerollFrames &&
          last_written_video_us_ >=
              last_seek_time_us_ +
                  ComputeSwitchPrerollRunwayUs(video_switch_every_us_);
      if (video_reader_ && !video_eos_written_ && video_needs_data_ &&
          !preroll_video_capped) {
        if (now >= NextWriteTime(kSbMediaTypeVideo)) {
          write_video = true;
        } else {
          held_until = std::min(held_until, NextWriteTime(kSbMediaTypeVideo));
        }
      }
      const bool held = held_until != Clock::time_point::max();
      if (held) {
        deadline = std::max(deadline, held_until + timeout);
      }

      if (!write_audio && !write_video && now >= deadline) {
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

      if (!write_audio && !write_video && !need_decode_target_poll) {
        const Clock::time_point effective_deadline =
            hard_deadline.has_value() ? std::min(deadline, *hard_deadline)
                                      : deadline;
        const Clock::time_point effective_held =
            hard_deadline.has_value() ? std::min(held_until, *hard_deadline)
                                      : held_until;
        const Clock::time_point wait_deadline =
            std::min(effective_held,
                     poll_decode_target
                         ? std::min(effective_deadline, next_decode_target_poll)
                         : effective_deadline);
        condition_variable_.wait_until(lock, wait_deadline);
      }
    }

    if (write_audio) {
      WriteSamples(kSbMediaTypeAudio);
      deadline = Clock::now() + timeout;
    }
    if (write_video) {
      WriteSamples(kSbMediaTypeVideo);
      deadline = Clock::now() + timeout;
    }
    if (need_decode_target_poll) {
      PumpDecodeTarget();
    }
  }
}

SbPlayerBenchmarkHelper::PhaseResult
SbPlayerBenchmarkHelper::FeedFirstBatchOnly(
    Clock::duration timeout,
    std::optional<Clock::time_point> hard_deadline) {
  SB_DCHECK(thread_checker_.CalledOnValidThread());
  SB_DCHECK(SbPlayerIsValid(player_));
  if (!video_reader_ && !audio_reader_) {
    return PhaseResult::kOk;
  }

  constexpr auto kDecodeTargetPollInterval = std::chrono::milliseconds(16);
  const bool poll_decode_target =
      output_mode_ == kSbPlayerOutputModeDecodeToTexture;
  const bool primary_is_video = (video_reader_ != nullptr);
  const auto initial_now = Clock::now();
  auto deadline = initial_now + timeout;
  auto next_decode_target_poll = initial_now + kDecodeTargetPollInterval;
  bool wrote_audio = false;
  bool wrote_video = false;

  while (true) {
    bool write_audio = false;
    bool write_video = false;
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
      Clock::time_point held_until = Clock::time_point::max();
      if (audio_reader_ && !wrote_audio && !audio_eos_written_ &&
          audio_needs_data_) {
        if (now >= NextWriteTime(kSbMediaTypeAudio)) {
          write_audio = true;
        } else {
          held_until = NextWriteTime(kSbMediaTypeAudio);
        }
      }
      if (video_reader_ && !wrote_video && !video_eos_written_ &&
          video_needs_data_) {
        if (now >= NextWriteTime(kSbMediaTypeVideo)) {
          write_video = true;
        } else {
          held_until = std::min(held_until, NextWriteTime(kSbMediaTypeVideo));
        }
      }
      const bool held = held_until != Clock::time_point::max();
      if (held) {
        deadline = std::max(deadline, held_until + timeout);
      }

      if (!write_audio && !write_video && now >= deadline) {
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

      if (!write_audio && !write_video && !need_decode_target_poll) {
        const Clock::time_point effective_deadline =
            hard_deadline.has_value() ? std::min(deadline, *hard_deadline)
                                      : deadline;
        const Clock::time_point effective_held =
            hard_deadline.has_value() ? std::min(held_until, *hard_deadline)
                                      : held_until;
        const Clock::time_point wait_deadline =
            std::min(effective_held,
                     poll_decode_target
                         ? std::min(effective_deadline, next_decode_target_poll)
                         : effective_deadline);
        condition_variable_.wait_until(lock, wait_deadline);
      }
    }

    if (write_audio) {
      WriteSamples(kSbMediaTypeAudio);
      wrote_audio = true;
      deadline = Clock::now() + timeout;
    }
    if (write_video) {
      WriteSamples(kSbMediaTypeVideo);
      wrote_video = true;
      deadline = Clock::now() + timeout;
    }
    if (need_decode_target_poll) {
      PumpDecodeTarget();
    }
  }
}

SbPlayerBenchmarkHelper::PlaybackResult SbPlayerBenchmarkHelper::Play(
    Clock::duration duration,
    const std::function<void()>& on_progress,
    Clock::duration timeout) {
  SB_DCHECK(thread_checker_.CalledOnValidThread());
  SB_DCHECK(SbPlayerIsValid(player_));

  // Upper bound on how long the loop sleeps, so that the media time is sampled
  // and |on_progress| is called regularly even when no samples are requested.
  constexpr auto kPollInterval = std::chrono::milliseconds(50);
  // See FeedUntilPresenting().
  constexpr auto kDecodeTargetPollInterval = std::chrono::milliseconds(16);
  // See the use below.
  constexpr int64_t kMinRunwayUs = 2'000'000;
  const bool poll_decode_target =
      output_mode_ == kSbPlayerOutputModeDecodeToTexture;
  // In continuous ABR switch mode, video never emits EOS and seamlessly wraps
  // or switches clips with monotonic timestamps, so only audio bounds a loop.
  const int64_t duration_us =
      video_switch_enabled_
          ? (audio_reader_ ? audio_reader_->audio_duration() : 0)
          : GetDurationUs();

  PlaybackResult result;
  const bool has_video = (video_reader_ != nullptr);
  result.has_video = has_video;
  bool pass_active = has_video;
  const Clock::time_point start = Clock::now();
  const Clock::time_point end = start + duration;
  auto next_decode_target_poll = start;

  {
    std::lock_guard<std::mutex> lock(mutex_);
    video_count_phase_ =
        has_video ? VideoCountPhase::kPlayback : VideoCountPhase::kNone;
  }
  struct ActivePlaybackGuard {
    SbPlayerBenchmarkHelper* helper;
    ~ActivePlaybackGuard() {
      std::lock_guard<std::mutex> lock(helper->mutex_);
      helper->video_count_phase_ = VideoCountPhase::kNone;
    }
  } active_playback_guard{this};

  const auto commit_pass = [&](int pass_due) {
    if (!pass_active) {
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
    result.pass_written_video_frames += pass_written;
    result.consumed_video_frames_preroll += pass_preroll;
    result.consumed_video_frames_play += pass_play;
    result.consumed_video_frames += pass_total;
    result.effective_consumed_video_frames +=
        std::min(std::max(0, pass_due), pass_total);
    pass_active = false;
  };

  SbPlayerInfo info = {};
  SbPlayerGetInfo(player_, &info);
  const int start_total_video_frames = info.total_video_frames;
  const int start_dropped_video_frames = info.dropped_video_frames;
  // The media time at which the current loop started, the last one read, and
  // the highest one read in this loop. The player extrapolates the media time
  // between its periodic updates and can report a lower one after an update,
  // so the time played is taken from the last one read, not from the highest.
  int64_t loop_start_us = info.current_media_timestamp;
  int64_t loop_media_us = loop_start_us;
  int64_t loop_highest_us = loop_start_us;
  playback_start_time_ = start;
  playback_media_us_ = loop_media_us;
  playback_video_switches_ = 0;
  if (video_switch_enabled_) {
    video_switch_in_playback_ = true;
    next_switch_media_us_ = loop_start_us + video_switch_every_us_;
  }
  Clock::time_point last_advance = start;
  // The extrapolated media time advances even if the player has stopped
  // working, so also require that the player keeps calling back for as long
  // as it still has input to ask for.
  int64_t last_callback_count = -1;
  Clock::time_point last_activity = start;
  // The reads of the steady span of the current loop; see PlaybackResult.
  struct MediaTimeSample {
    int64_t media_us;
    Clock::time_point time;
  };
  // When the media time of the current loop was first seen to move.
  std::optional<Clock::time_point> loop_moved_time;
  std::vector<MediaTimeSample> span;
  double steady_rate_times_wall = 0.0;
  const auto commit_steady_span = [&] {
    if (span.size() >= 2 &&
        span.back().time - span.front().time >= kMinSteadySpan) {
      const Clock::duration wall = span.back().time - span.front().time;
      result.steady_media_us += span.back().media_us - span.front().media_us;
      result.steady_wall += wall;
      ++result.steady_spans;
      // Least-squares line of media time over wall time, in seconds from the
      // first read: its slope is the rate, and the largest distance of a
      // read from it tells a stall (a kink) from a clock that is slow
      // throughout (a straight line).
      double sum_t = 0, sum_m = 0, sum_tt = 0, sum_tm = 0;
      for (const MediaTimeSample& sample : span) {
        const double t =
            std::chrono::duration<double>(sample.time - span.front().time)
                .count();
        const double m = (sample.media_us - span.front().media_us) / 1e6;
        sum_t += t;
        sum_m += m;
        sum_tt += t * t;
        sum_tm += t * m;
      }
      const double n = static_cast<double>(span.size());
      const double denominator = n * sum_tt - sum_t * sum_t;
      if (denominator > 0) {
        const double slope = (n * sum_tm - sum_t * sum_m) / denominator;
        const double intercept = (sum_m - slope * sum_t) / n;
        double max_residual = 0;
        for (const MediaTimeSample& sample : span) {
          const double t =
              std::chrono::duration<double>(sample.time - span.front().time)
                  .count();
          const double m = (sample.media_us - span.front().media_us) / 1e6;
          max_residual =
              std::max(max_residual, std::abs(m - (intercept + slope * t)));
        }
        steady_rate_times_wall +=
            slope * std::chrono::duration<double>(wall).count();
        result.steady_max_residual_us =
            std::max(result.steady_max_residual_us,
                     static_cast<int64_t>(max_residual * 1e6));
      }
    }
    span.clear();
  };

  while (Clock::now() < end) {
    bool write_audio = false;
    bool write_video = false;
    bool end_of_stream = false;
    {
      std::unique_lock<std::mutex> lock(mutex_);
      if (error_occurred_) {
        SB_LOG(ERROR) << "Player reported an error during playback";
        result.status = PlaybackStatus::kError;
        break;
      }
      if (stop_playback_requested_) {
        break;
      }
      end_of_stream =
          received_player_states_.count(kSbPlayerStateEndOfStream) > 0;
      const Clock::time_point lock_now = Clock::now();
      Clock::time_point held_until = Clock::time_point::max();
      if (audio_reader_ && !audio_eos_written_ && audio_needs_data_) {
        write_audio = lock_now >= NextWriteTime(kSbMediaTypeAudio);
        if (!write_audio) {
          held_until = NextWriteTime(kSbMediaTypeAudio);
        }
      }
      const bool video_within_horizon =
          !video_switch_enabled_ ||
          last_written_video_us_ < loop_media_us + kSwitchWriteTriggerAheadUs;
      if (video_reader_ && !video_eos_written_ && video_needs_data_ &&
          video_within_horizon) {
        write_video = lock_now >= NextWriteTime(kSbMediaTypeVideo);
        if (!write_video) {
          held_until = std::min(held_until, NextWriteTime(kSbMediaTypeVideo));
        }
      }
      if (!end_of_stream && !write_audio && !write_video) {
        Clock::time_point wait_deadline =
            std::min({end, lock_now + kPollInterval, held_until});
        if (poll_decode_target) {
          wait_deadline = std::min(wait_deadline, next_decode_target_poll);
        }
        condition_variable_.wait_until(lock, wait_deadline);
        if (error_occurred_) {
          SB_LOG(ERROR) << "Player reported an error during playback";
          result.status = PlaybackStatus::kError;
          break;
        }
        if (stop_playback_requested_) {
          break;
        }
      }
      if (callback_count_ != last_callback_count) {
        last_callback_count = callback_count_;
        last_activity = Clock::now();
      }
    }

    if (write_audio) {
      WriteSamples(kSbMediaTypeAudio);
    }
    if (write_video) {
      WriteSamples(kSbMediaTypeVideo);
    }
    if (poll_decode_target && Clock::now() >= next_decode_target_poll) {
      PumpDecodeTarget();
      next_decode_target_poll = Clock::now() + kDecodeTargetPollInterval;
    }

    const Clock::time_point before_read = Clock::now();
    SbPlayerGetInfo(player_, &info);
    loop_media_us = info.current_media_timestamp;
    playback_media_us_ = loop_media_us;
    const Clock::time_point now = Clock::now();
    if (!result.early_dropped_video_frames && now - start >= kEarlyDropWindow) {
      result.early_dropped_video_frames =
          info.dropped_video_frames - start_dropped_video_frames;
    }
    const Clock::time_point read_time = before_read + (now - before_read) / 2;
    if (!loop_moved_time && loop_media_us > loop_start_us) {
      loop_moved_time = read_time;
    }
    // The start guard counts from when the media time was first seen to
    // move, not from presenting: an audio sink can start late.
    if (loop_moved_time && !end_of_stream &&
        read_time - *loop_moved_time >= kSteadySpanStartGuard &&
        (duration_us <= 0 ||
         loop_media_us <= duration_us - kSteadySpanEndGuardUs)) {
      span.push_back({loop_media_us, read_time});
    }
    if (loop_media_us > loop_highest_us) {
      loop_highest_us = loop_media_us;
      last_advance = now;
    } else if (now - last_advance >= timeout) {
      SB_LOG(ERROR) << "Media time stopped advancing at " << loop_highest_us
                    << " us during playback";
      result.status = PlaybackStatus::kStalled;
      break;
    }
    // A player can hold many samples ahead and then ask for nothing for a
    // long time (the Android video decoder takes hundreds of frames), so
    // silence only counts against it while a stream that still has samples
    // to come is written less than |kMinRunwayUs| ahead of the media time: a
    // working player would be asking for more by then.
    const bool audio_short =
        audio_reader_ && !audio_eos_written_ &&
        last_written_audio_us_ - loop_media_us < kMinRunwayUs;
    const bool video_short =
        video_reader_ && !video_eos_written_ &&
        last_written_video_us_ - loop_media_us < kMinRunwayUs;
    if (!audio_short && !video_short) {
      last_activity = now;
    } else if (now - last_activity >= timeout) {
      SB_LOG(ERROR) << "Player stopped calling back at media time "
                    << loop_media_us << " us during playback";
      result.status = PlaybackStatus::kStalled;
      break;
    }
    if (on_progress) {
      on_progress();
    }

    if (end_of_stream || (duration_us > 0 && loop_media_us >= duration_us)) {
      if (Clock::now() >= end || IsStopPlaybackRequested()) {
        // The clip and the phase end together: do not start a pass that
        // would not be played.
        break;
      }
      result.media_advanced_us +=
          std::max<int64_t>(0, loop_media_us - loop_start_us);
      const int pass_due =
          CountVideoFramesBetween(loop_start_us, loop_media_us);
      result.total_video_frames += pass_due;
      commit_pass(pass_due);
      commit_steady_span();
      const int64_t prev_loop_media_us = loop_media_us;
      Seek(0);
      if (video_switch_enabled_) {
        video_switch_in_playback_ = false;
      }
      const bool presenting = FeedUntilPresenting(nullptr, timeout);
      // Count the next loop from where the player is once it presents again,
      // which is not necessarily 0.
      SbPlayerGetInfo(player_, &info);
      loop_start_us = info.current_media_timestamp;
      loop_media_us = loop_start_us;
      loop_highest_us = loop_start_us;
      playback_media_us_ = loop_media_us;
      if (video_switch_enabled_) {
        video_switch_in_playback_ = true;
        next_switch_media_us_ = ComputeNextSwitchMediaUsAfterLoop(
            next_switch_media_us_, prev_loop_media_us, video_switch_every_us_,
            loop_start_us);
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
        break;
      }
      {
        std::lock_guard<std::mutex> lock(mutex_);
        video_count_phase_ =
            has_video ? VideoCountPhase::kPlayback : VideoCountPhase::kNone;
      }
      pass_active = has_video;
      ++result.loops;
      last_advance = Clock::now();
      last_activity = last_advance;
      loop_moved_time.reset();
      if (on_progress) {
        on_progress();
      }
    }
  }

  SbPlayerGetInfo(player_, &info);
  if (result.status == PlaybackStatus::kOk) {
    loop_media_us = info.current_media_timestamp;
    commit_steady_span();
  }
  result.media_advanced_us +=
      std::max<int64_t>(0, loop_media_us - loop_start_us);
  const int final_pass_due =
      pass_active ? CountVideoFramesBetween(loop_start_us, loop_media_us) : 0;
  result.total_video_frames += final_pass_due;
  commit_pass(final_pass_due);
  result.written_video_frames =
      info.total_video_frames - start_total_video_frames;
  result.dropped_video_frames =
      info.dropped_video_frames - start_dropped_video_frames;
  if (result.steady_wall > Clock::duration::zero()) {
    result.steady_rate =
        steady_rate_times_wall /
        std::chrono::duration<double>(result.steady_wall).count();
  }
  video_switch_in_playback_ = false;
  result.video_switches = playback_video_switches_;
  result.wall = Clock::now() - start;
  return result;
}

int SbPlayerBenchmarkHelper::CountVideoFramesBetween(int64_t start_us,
                                                     int64_t end_us) const {
  if (end_us <= start_us) {
    return 0;
  }
  if (video_switch_enabled_) {
    int count = 0;
    for (int64_t ts : written_video_timestamps_us_) {
      if (ts >= start_us && ts < end_us) {
        ++count;
      }
    }
    return count;
  }
  if (!video_timestamps_us_) {
    return 0;
  }
  const auto begin = std::lower_bound(video_timestamps_us_->begin(),
                                      video_timestamps_us_->end(), start_us);
  const auto end = std::lower_bound(begin, video_timestamps_us_->end(), end_us);
  return static_cast<int>(end - begin);
}

int SbPlayerBenchmarkHelper::PrepareSeek(int64_t seek_time_us) {
  SB_DCHECK(thread_checker_.CalledOnValidThread());

  if (initial_seek_pending_) {
    initial_seek_pending_ = false;
  } else {
    ++seek_color_phase_;
  }

  const size_t audio_start_index = FindAudioStartIndex(seek_time_us);
  size_t video_start_index = 0;
  if (video_switch_enabled_ && !active_switch_clips_.empty()) {
    if (!video_switch_in_playback_) {
      active_switch_index_ = initial_switch_index_;
      const SwitchClip& clip = active_switch_clips_[active_switch_index_];
      video_reader_ = clip.dmp->reader.get();
      active_video_dmp_ = clip.dmp;
      video_mime_ = &clip.dmp->mime;
      video_timestamps_us_ = &clip.dmp->video_timestamps_us;
      video_timestamp_offset_us_ = 0;
      video_start_index = FindVideoStartIndex(seek_time_us);
    } else {
      // Loop seek inside Play(): keep the current clip in the ABR ladder and
      // restart from its initial keyframe aligned at |seek_time_us|.
      const SwitchClip& clip = active_switch_clips_[active_switch_index_];
      video_reader_ = clip.dmp->reader.get();
      active_video_dmp_ = clip.dmp;
      video_mime_ = &clip.dmp->mime;
      video_timestamps_us_ = &clip.dmp->video_timestamps_us;
      video_start_index = clip.dmp->first_keyframe_index;
      video_timestamp_offset_us_ =
          seek_time_us - clip.dmp->min_raw_timestamp_from_keyframe_us;
    }
  } else {
    video_timestamp_offset_us_ = 0;
    video_start_index = FindVideoStartIndex(seek_time_us);
  }

  audio_eos_written_ = false;
  video_eos_written_ = false;
  next_audio_sample_index_ = audio_start_index;
  next_video_sample_index_ = video_start_index;
  last_seek_time_us_ = seek_time_us;
  video_frames_written_since_seek_ = 0;
  segment_frames_written_ = 0;
  segment_max_raw_ts_us_ = std::numeric_limits<int64_t>::min();
  written_video_timestamps_us_.clear();
  last_written_audio_us_ = seek_time_us;
  last_written_video_us_ = seek_time_us;
  feed_not_before_ = Clock::now() + feed_model_.first_write_delay;
  next_audio_write_ = Clock::time_point();
  next_video_write_ = Clock::time_point();

  std::lock_guard<std::mutex> lock(mutex_);
  current_seek_time_us_ = std::max<int64_t>(seek_time_us, 0);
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

bool SbPlayerBenchmarkHelper::WaitForPlayerState(SbPlayerState state,
                                                 int ticket,
                                                 Clock::duration timeout) {
  SB_DCHECK(thread_checker_.CalledOnValidThread());

  std::unique_lock<std::mutex> lock(mutex_);
  condition_variable_.wait_for(lock, timeout, [this, state, ticket] {
    return error_occurred_ ||
           (ticket == ticket_ && received_player_states_.count(state) > 0);
  });
  return !error_occurred_ && ticket == ticket_ &&
         received_player_states_.count(state) > 0;
}

// static
void SbPlayerBenchmarkHelper::DummyDeallocateSampleFunc(
    SbPlayer player,
    void* context,
    const void* sample_buffer) {}

// static
void SbPlayerBenchmarkHelper::DeallocateSampleCallback(
    SbPlayer player,
    void* context,
    const void* sample_buffer) {
  SbPlayerBenchmarkHelper* helper =
      static_cast<SbPlayerBenchmarkHelper*>(context);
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
void SbPlayerBenchmarkHelper::DecoderStatusCallback(SbPlayer player,
                                                    void* context,
                                                    SbMediaType type,
                                                    SbPlayerDecoderState state,
                                                    int ticket) {
  SbPlayerBenchmarkHelper* helper =
      static_cast<SbPlayerBenchmarkHelper*>(context);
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
void SbPlayerBenchmarkHelper::PlayerStatusCallback(SbPlayer player,
                                                   void* context,
                                                   SbPlayerState state,
                                                   int ticket) {
  SbPlayerBenchmarkHelper* helper =
      static_cast<SbPlayerBenchmarkHelper*>(context);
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
void SbPlayerBenchmarkHelper::PlayerErrorCallback(SbPlayer player,
                                                  void* context,
                                                  SbPlayerError error,
                                                  const char* message) {
  SB_LOG(ERROR) << "Player error " << error << ": " << (message ? message : "");
  SbPlayerBenchmarkHelper* helper =
      static_cast<SbPlayerBenchmarkHelper*>(context);

  // Set the flag under the mutex so that the notification cannot slip in
  // between a waiter's predicate check and its wait.
  std::lock_guard<std::mutex> lock(helper->mutex_);
  helper->error_occurred_ = true;
  if (!helper->player_error_.has_value()) {
    helper->player_error_ = PlayerError{error, message ? message : ""};
  }
  helper->condition_variable_.notify_all();
}

bool SbPlayerBenchmarkHelper::SetExperimentalFeatures(
    const std::map<std::string, int64_t>& features) {
  SB_DCHECK(thread_checker_.CalledOnValidThread());
  return ConfigureExperimentalFeaturesForCurrentThread(features);
}

bool SbPlayerBenchmarkHelper::SetMaxVideoResolution(
    const std::string& max_video_resolution) {
  SB_DCHECK(thread_checker_.CalledOnValidThread());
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

bool SbPlayerBenchmarkHelper::ConfigureExperimentalFeaturesForCurrentThread(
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

void SbPlayerBenchmarkHelper::Seek(int64_t seek_time_us) {
  int ticket = PrepareSeek(seek_time_us);
  SbPlayerSeek(player_, seek_time_us, ticket);
}

void SbPlayerBenchmarkHelper::WriteSamples(SbMediaType type) {
  SB_DCHECK(thread_checker_.CalledOnValidThread());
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
      int64_t& last_written_us =
          is_audio ? last_written_audio_us_ : last_written_video_us_;
      last_written_us = std::max(last_written_us, sample.timestamp);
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
              (sample.timestamp >= current_seek_time_us_);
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

bool SbPlayerBenchmarkHelper::IsAtCleanVideoReorderBoundary() const {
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
      /*has_next_sample=*/true, peek.timestamp,
      peek.video_sample_info.is_key_frame, segment_max_raw_ts_us_);
}

void SbPlayerBenchmarkHelper::PerformVideoSwitch() {
  SB_DCHECK(video_switch_enabled_);
  SB_DCHECK_GE(active_switch_clips_.size(), 2u);

  const SwitchClip& prev_clip = active_switch_clips_[active_switch_index_];
  active_switch_index_ =
      (active_switch_index_ + 1) % active_switch_clips_.size();
  const SwitchClip& next_clip = active_switch_clips_[active_switch_index_];

  int64_t next_start_pts_us = 0;
  video_timestamp_offset_us_ = ComputeMonotonicTimestampOffsetUs(
      last_written_video_us_, prev_clip.dmp->frame_duration_us,
      next_clip.dmp->min_raw_timestamp_from_keyframe_us, &next_start_pts_us);

  video_reader_ = next_clip.dmp->reader.get();
  active_video_dmp_ = next_clip.dmp;
  video_mime_ = &next_clip.dmp->mime;
  video_timestamps_us_ = &next_clip.dmp->video_timestamps_us;
  next_video_sample_index_ = next_clip.dmp->first_keyframe_index;
  segment_frames_written_ = 0;
  segment_max_raw_ts_us_ = std::numeric_limits<int64_t>::min();
  next_switch_media_us_ = next_start_pts_us + video_switch_every_us_;
  ++playback_video_switches_;

  const int64_t wall_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                              Clock::now() - playback_start_time_)
                              .count();
  SB_LOG(INFO) << "Endurance video switch #" << playback_video_switches_
               << ": wall_ms=" << wall_ms
               << ", media_ms=" << (playback_media_us_ / 1'000)
               << ", stream_pts_ms=" << (next_start_pts_us / 1'000)
               << ", from=" << prev_clip.name << " ("
               << prev_clip.dmp->frame_width << "x"
               << prev_clip.dmp->frame_height << ")"
               << ", to=" << next_clip.name << " ("
               << next_clip.dmp->frame_width << "x"
               << next_clip.dmp->frame_height << ")";
}

void SbPlayerBenchmarkHelper::WriteSwitchedVideoSamples(int max_samples) {
  SB_DCHECK(thread_checker_.CalledOnValidThread());
  SB_DCHECK(video_reader_);
  SB_DCHECK(active_video_dmp_);

  if (video_switch_in_playback_ && segment_frames_written_ > 0 &&
      last_written_video_us_ >= next_switch_media_us_ &&
      IsAtCleanVideoReorderBoundary()) {
    PerformVideoSwitch();
  }

  size_t total_samples = video_reader_->number_of_video_buffers();
  if (next_video_sample_index_ >= total_samples) {
    // Seamlessly wrap the current clip at its first keyframe with monotonic
    // timestamps (never write video EOS during continuous ABR switching).
    if (video_frames_written_since_seek_ > 0) {
      video_timestamp_offset_us_ = ComputeMonotonicTimestampOffsetUs(
          last_written_video_us_, active_video_dmp_->frame_duration_us,
          active_video_dmp_->min_raw_timestamp_from_keyframe_us);
    } else {
      video_timestamp_offset_us_ =
          last_seek_time_us_ -
          active_video_dmp_->min_raw_timestamp_from_keyframe_us;
    }
    next_video_sample_index_ = active_video_dmp_->first_keyframe_index;
    segment_max_raw_ts_us_ = std::numeric_limits<int64_t>::min();
  }

  const int64_t video_write_limit_us =
      video_switch_in_playback_
          ? (playback_media_us_ + kSwitchWriteFillAheadUs)
          : (last_seek_time_us_ +
             ComputeSwitchPrerollRunwayUs(video_switch_every_us_));

  const size_t max_in_clip = std::min(static_cast<size_t>(max_samples),
                                      total_samples - next_video_sample_index_);
  SB_DCHECK_GT(max_in_clip, 0u);
  std::vector<SbPlayerSampleInfo> sample_infos;
  sample_infos.reserve(max_in_clip);
  for (size_t i = 0; i < max_in_clip; ++i) {
    SbPlayerSampleInfo sample = video_reader_->GetPlayerSampleInfo(
        kSbMediaTypeVideo, next_video_sample_index_++);
    const int64_t raw_ts = sample.timestamp;
    sample.timestamp = raw_ts + video_timestamp_offset_us_;
    sample.video_sample_info.stream_info.color_metadata =
        ApplyColorMetadataOverride(
            sample.video_sample_info.stream_info.color_metadata);
    segment_max_raw_ts_us_ = std::max(segment_max_raw_ts_us_, raw_ts);
    last_written_video_us_ = std::max(last_written_video_us_, sample.timestamp);
    ++segment_frames_written_;
    ++video_frames_written_since_seek_;
    written_video_timestamps_us_.push_back(sample.timestamp);
    sample_infos.push_back(sample);

    // End the batch cleanly right before a switch so the new clip's keyframe
    // arrives as input_buffers.front() on the next SbPlayerWriteSamples() call.
    if (video_switch_in_playback_ &&
        last_written_video_us_ >= next_switch_media_us_ &&
        IsAtCleanVideoReorderBoundary()) {
      break;
    }
    const bool past_horizon =
        video_switch_in_playback_
            ? (last_written_video_us_ >= video_write_limit_us)
            : (video_frames_written_since_seek_ >= kMinSwitchPrerollFrames &&
               last_written_video_us_ >= video_write_limit_us);
    if (past_horizon && IsAtCleanVideoReorderBoundary()) {
      break;
    }
  }

  {
    std::lock_guard<std::mutex> lock(mutex_);
    video_needs_data_ = false;
    for (const SbPlayerSampleInfo& sample : sample_infos) {
      const bool count_for_pass = (sample.timestamp >= current_seek_time_us_);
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

SbPlayerBenchmarkHelper::Clock::time_point
SbPlayerBenchmarkHelper::NextWriteTime(SbMediaType type) const {
  return std::max(feed_not_before_, type == kSbMediaTypeAudio
                                        ? next_audio_write_
                                        : next_video_write_);
}

void SbPlayerBenchmarkHelper::PumpDecodeTarget() {
  SB_DCHECK(thread_checker_.CalledOnValidThread());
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

size_t SbPlayerBenchmarkHelper::FindAudioStartIndex(int64_t target_time_us) {
  if (!audio_reader_) {
    return 0;
  }

  size_t num_samples = audio_reader_->number_of_audio_buffers();
  for (size_t i = 0; i < num_samples; ++i) {
    if (audio_reader_->GetPlayerSampleInfo(kSbMediaTypeAudio, i).timestamp >=
        target_time_us) {
      return i;
    }
  }

  return num_samples;
}

size_t SbPlayerBenchmarkHelper::FindVideoStartIndex(int64_t target_time_us) {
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
    if (sample_info.timestamp > target_time_us) {
      break;
    }
    best_index = i;
  }

  return best_index;
}

// static
void PlayerInitializationWaiter::PlayerStatusFunc(SbPlayer player,
                                                  void* context,
                                                  SbPlayerState state,
                                                  int ticket) {
  if (state != kSbPlayerStateInitialized) {
    return;
  }

  PlayerInitializationWaiter* waiter =
      static_cast<PlayerInitializationWaiter*>(context);
  std::lock_guard<std::mutex> lock(waiter->mutex_);
  waiter->initialized_ = true;
  waiter->condition_variable_.notify_all();
}

// static
void PlayerInitializationWaiter::PlayerErrorFunc(SbPlayer player,
                                                 void* context,
                                                 SbPlayerError error,
                                                 const char* message) {
  SB_LOG(ERROR) << "Player error " << error
                << " during initialization: " << (message ? message : "");
  PlayerInitializationWaiter* waiter =
      static_cast<PlayerInitializationWaiter*>(context);
  std::lock_guard<std::mutex> lock(waiter->mutex_);
  waiter->error_occurred_ = true;
  waiter->condition_variable_.notify_all();
}

bool PlayerInitializationWaiter::WaitForInitialization(
    SbPlayerBenchmarkHelper::Clock::duration timeout) {
  std::unique_lock<std::mutex> lock(mutex_);
  condition_variable_.wait_for(
      lock, timeout, [this] { return initialized_ || error_occurred_; });
  return initialized_ && !error_occurred_;
}

bool PlayerInitializationWaiter::HasError() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return error_occurred_;
}

}  // namespace starboard
