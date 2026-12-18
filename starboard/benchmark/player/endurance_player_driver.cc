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
#include <cstring>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "starboard/common/check_op.h"
#include "starboard/common/log.h"
#include "starboard/configuration_constants.h"
#include "starboard/decode_target.h"
#include "starboard/extension/experimental/experimental_features.h"
#include "starboard/system.h"

namespace starboard {
namespace {

// In decode-to-texture mode, platforms without an internal video renderer
// sink (such as Linux) only release decoded frames when
// SbPlayerGetCurrentFrame() is polled. Poll at about 60 Hz while feeding, so
// that the decoder keeps asking for samples.
constexpr auto kDecodeTargetPollInterval = std::chrono::milliseconds(16);

// The bit depth of a video clip that does not state one.
constexpr int kDefaultBitsPerChannel = 8;

const char* MediaTypeName(SbMediaType type) {
  return type == kSbMediaTypeAudio ? "audio" : "video";
}

// Returns true if |filename| can be read from the directory that
// ResolveTestFileName() in
// starboard/shared/starboard/player/file_cache_reader.cc picks for it. Keep
// the two in sync. VideoDmpReader SB_CHECKs that the file exists, so checking
// first turns a missing file into an error instead of a crash.
bool TestFileExists(const std::string& filename) {
  std::vector<char> content_path(kSbFileMaxPath + 1);
  if (!SbSystemGetPath(kSbSystemPathContentDirectory, content_path.data(),
                       content_path.size())) {
    return false;
  }
  const std::string sep(1, kSbFileSepChar);
  const std::string path_inside_content = sep + "test" + sep + "starboard" +
                                          sep + "shared" + sep + "starboard" +
                                          sep + "player" + sep + "testdata";
  const std::string candidates[] = {
      std::string(content_path.data()) + path_inside_content,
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

// The Android SbPlayerCreate() SB_CHECKs that the experimental features were
// set on the calling thread, even when all of them keep their default values.
// This sets them to their defaults. It goes through the Starboard extension
// rather than the internal C++ function so that the test also links against a
// shared Starboard library. Platforms without the extension need no call.
void UseDefaultExperimentalFeaturesOnCurrentThread() {
  auto* extension = static_cast<
      const StarboardExtensionExperimentalFeaturesConfigurationApi*>(
      SbSystemGetExtension(
          kStarboardExtensionExperimentalFeaturesConfigurationName));
  if (!extension ||
      strcmp(extension->name,
             kStarboardExtensionExperimentalFeaturesConfigurationName) != 0 ||
      extension->version < 1) {
    return;
  }
  StarboardExtensionExperimentalFeatures no_features = {nullptr, 0};
  extension->SetExperimentalFeaturesForCurrentThread(&no_features);
}

bool IsOutputModeSupported(const SbPlayerCreationParam& creation_param) {
  return creation_param.output_mode != kSbPlayerOutputModeInvalid &&
         SbPlayerGetPreferredOutputMode(&creation_param) ==
             creation_param.output_mode;
}

}  // namespace

EndurancePlayerDriver::EndurancePlayerDriver() {
  UseDefaultExperimentalFeaturesOnCurrentThread();
}

EndurancePlayerDriver::~EndurancePlayerDriver() {
  SB_CHECK(thread_checker_.CalledOnValidThread());
  DestroyPlayer();
}

Result<void> EndurancePlayerDriver::LoadDmpFiles(std::string_view audio_file,
                                                 std::string_view video_file) {
  SB_CHECK(thread_checker_.CalledOnValidThread());

  if (!audio_file.empty()) {
    if (auto audio = LoadDmp(audio_file, kSbMediaTypeAudio); !audio) {
      return Unexpected(std::move(audio.error()));
    }
  }
  if (!video_file.empty()) {
    if (auto video = LoadDmp(video_file, kSbMediaTypeVideo); !video) {
      return Unexpected(std::move(video.error()));
    }
  }
  return Success();
}

Result<EndurancePlayerDriver::LoadedDmp*> EndurancePlayerDriver::LoadDmp(
    std::string_view file,
    SbMediaType type) {
  const bool is_audio = type == kSbMediaTypeAudio;
  auto& loaded_dmps = is_audio ? loaded_audio_dmps_ : loaded_video_dmps_;
  if (auto it = loaded_dmps.find(file); it != loaded_dmps.end()) {
    return &it->second;
  }

  const std::string name(file);
  if (!TestFileExists(name)) {
    return Failure(std::string("Cannot find ") + MediaTypeName(type) +
                   " DMP file " + name);
  }
  // Reading the whole file now keeps file reads out of the timed steps.
  auto reader = std::make_unique<VideoDmpReader>(
      name.c_str(), VideoDmpReader::kDisableReadOnDemand);
  const size_t sample_count = is_audio ? reader->number_of_audio_buffers()
                                       : reader->number_of_video_buffers();
  if (sample_count == 0) {
    return Failure(std::string("No ") + MediaTypeName(type) + " samples in " +
                   name);
  }
  std::string mime =
      is_audio ? reader->audio_mime_type() : reader->video_mime_type();
  auto it =
      loaded_dmps.emplace(name, LoadedDmp{std::move(reader), std::move(mime)})
          .first;
  return &it->second;
}

SbPlayerCreationParam EndurancePlayerDriver::GetCreationParam(
    SbPlayerOutputMode output_mode) {
  SbPlayerCreationParam creation_param = {};
  creation_param.drm_system = kSbDrmSystemInvalid;
  creation_param.output_mode = output_mode;

  if (audio_dmp_) {
    audio_dmp_->reader->audio_stream_info().ConvertTo(
        &creation_param.audio_stream_info);
    creation_param.audio_stream_info.mime = audio_dmp_->mime.c_str();
  } else {
    creation_param.audio_stream_info.codec = kSbMediaAudioCodecNone;
  }

  if (video_dmp_) {
    video_dmp_->reader->video_stream_info().ConvertTo(
        &creation_param.video_stream_info);
    creation_param.video_stream_info.mime = video_dmp_->mime.c_str();
    // Some test clips carry no bit depth, which starboard/media.h allows: 0
    // means unspecified. The Android SbPlayerGetPreferredOutputMode()
    // nevertheless SB_CHECKs that it is 8, 10 or 12, so take such a clip to
    // be 8-bit, as the other player tests do for every clip.
    // TODO(b/598690991): Pass 0 on once Android handles it.
    SbMediaColorMetadata& color_metadata =
        creation_param.video_stream_info.color_metadata;
    if (color_metadata.bits_per_channel == 0) {
      color_metadata.bits_per_channel = kDefaultBitsPerChannel;
    }
  } else {
    creation_param.video_stream_info.codec = kSbMediaVideoCodecNone;
  }
  return creation_param;
}

void EndurancePlayerDriver::ResetStateForNewPlayer() {
  create_start_time_.reset();
  created_time_.reset();
  audio_dmp_ = nullptr;
  video_dmp_ = nullptr;
  next_audio_sample_index_ = 0;
  next_video_sample_index_ = 0;
  audio_end_of_stream_written_ = false;
  video_end_of_stream_written_ = false;

  std::lock_guard<std::mutex> lock(mutex_);
  ticket_ = SB_PLAYER_INITIAL_TICKET;
  initialized_time_.reset();
  presenting_time_.reset();
  player_error_.reset();
  audio_needs_data_ = false;
  video_needs_data_ = false;
}

EndurancePlayerDriver::CreateResult EndurancePlayerDriver::CreatePlayer(
    std::string_view audio_file,
    std::string_view video_file,
    SbPlayerOutputMode output_mode) {
  SB_CHECK(thread_checker_.CalledOnValidThread());
  SB_CHECK(!SbPlayerIsValid(player_));

  ResetStateForNewPlayer();

  if (!audio_file.empty()) {
    auto it = loaded_audio_dmps_.find(audio_file);
    SB_CHECK(it != loaded_audio_dmps_.end()) << audio_file << " is not loaded";
    audio_dmp_ = &it->second;
  }
  if (!video_file.empty()) {
    auto it = loaded_video_dmps_.find(video_file);
    SB_CHECK(it != loaded_video_dmps_.end()) << video_file << " is not loaded";
    video_dmp_ = &it->second;
  }

  const SbPlayerCreationParam creation_param = GetCreationParam(output_mode);
  if (!IsOutputModeSupported(creation_param)) {
    return CreateResult::kOutputModeNotSupported;
  }

  create_start_time_ = Clock::now();
  SbPlayer player =
      SbPlayerCreate(graphics_context_provider_.window(), &creation_param,
                     DeallocateSampleCallback, DecoderStatusCallback,
                     PlayerStatusCallback, PlayerErrorCallback, this,
                     graphics_context_provider_.decoder_target_provider());
  if (!SbPlayerIsValid(player)) {
    SB_LOG(ERROR) << "SbPlayerCreate failed";
    return CreateResult::kCreateFailed;
  }
  created_time_ = Clock::now();

  player_ = player;
  output_mode_ = output_mode;
  return CreateResult::kOk;
}

bool EndurancePlayerDriver::WaitUntilInitializedAndSeekToStart(
    Clock::duration timeout) {
  SB_CHECK(thread_checker_.CalledOnValidThread());
  SB_CHECK(SbPlayerIsValid(player_));

  {
    std::unique_lock<std::mutex> lock(mutex_);
    condition_variable_.wait_for(lock, timeout, [this] {
      return player_error_.has_value() || initialized_time_.has_value();
    });
    if (player_error_.has_value() || !initialized_time_.has_value()) {
      lock.unlock();
      SB_LOG(ERROR) << "Player failed to reach kSbPlayerStateInitialized";
      return false;
    }
  }

  SeekToStart();
  if (!SbPlayerSetPlaybackRate(player_, 1.0)) {
    SB_LOG(ERROR) << "SbPlayerSetPlaybackRate failed";
    return false;
  }
  return true;
}

void EndurancePlayerDriver::SeekToStart() {
  next_audio_sample_index_ = 0;
  next_video_sample_index_ = 0;
  audio_end_of_stream_written_ = false;
  video_end_of_stream_written_ = false;

  int ticket;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    audio_needs_data_ = false;
    video_needs_data_ = false;
    presenting_time_.reset();
    ticket = ++ticket_;
  }
  SbPlayerSeek(player_, 0, ticket);
}

EndurancePlayerDriver::FeedResult EndurancePlayerDriver::FeedUntilPresenting(
    Clock::duration timeout) {
  SB_CHECK(thread_checker_.CalledOnValidThread());
  SB_CHECK(SbPlayerIsValid(player_));

  const bool poll_decode_target =
      output_mode_ == kSbPlayerOutputModeDecodeToTexture;
  // The deadline is pushed out whenever samples are written, so it bounds how
  // long the player may go without making progress, not the whole call.
  Clock::time_point deadline = Clock::now() + timeout;
  Clock::time_point next_decode_target_poll =
      Clock::now() + kDecodeTargetPollInterval;

  while (true) {
    bool write_audio = false;
    bool write_video = false;
    bool pump_decode_target = false;
    {
      std::unique_lock<std::mutex> lock(mutex_);
      if (player_error_.has_value()) {
        return FeedResult::kError;
      }
      if (presenting_time_.has_value()) {
        return FeedResult::kPresenting;
      }

      write_audio =
          audio_dmp_ && !audio_end_of_stream_written_ && audio_needs_data_;
      write_video =
          video_dmp_ && !video_end_of_stream_written_ && video_needs_data_;
      const Clock::time_point now = Clock::now();
      if (!write_audio && !write_video && now >= deadline) {
        const bool audio_needs_data = audio_needs_data_;
        const bool video_needs_data = video_needs_data_;
        lock.unlock();
        SB_LOG(ERROR) << "Timed out waiting for kSbPlayerStatePresenting"
                      << " (audio_needs_data=" << audio_needs_data
                      << ", video_needs_data=" << video_needs_data << ")";
        return FeedResult::kStalled;
      }
      if (poll_decode_target && now >= next_decode_target_poll) {
        pump_decode_target = true;
        next_decode_target_poll = now + kDecodeTargetPollInterval;
      }
      if (!write_audio && !write_video && !pump_decode_target) {
        condition_variable_.wait_until(
            lock, poll_decode_target
                      ? std::min(deadline, next_decode_target_poll)
                      : deadline);
        continue;
      }
    }

    if (write_audio) {
      WriteSamples(kSbMediaTypeAudio);
    }
    if (write_video) {
      WriteSamples(kSbMediaTypeVideo);
    }
    if (write_audio || write_video) {
      deadline = Clock::now() + timeout;
    }
    if (pump_decode_target) {
      PumpDecodeTarget();
    }
  }
}

void EndurancePlayerDriver::WriteSamples(SbMediaType type) {
  const bool is_audio = type == kSbMediaTypeAudio;
  VideoDmpReader* reader = (is_audio ? audio_dmp_ : video_dmp_)->reader.get();
  size_t& next_sample_index =
      is_audio ? next_audio_sample_index_ : next_video_sample_index_;
  const size_t total_samples = is_audio ? reader->number_of_audio_buffers()
                                        : reader->number_of_video_buffers();

  std::vector<SbPlayerSampleInfo> sample_infos;
  if (next_sample_index < total_samples) {
    const int max_samples =
        std::max(1, SbPlayerGetMaximumNumberOfSamplesPerWrite(player_, type));
    const size_t samples_to_write = std::min(static_cast<size_t>(max_samples),
                                             total_samples - next_sample_index);
    sample_infos.reserve(samples_to_write);
    for (size_t i = 0; i < samples_to_write; ++i) {
      sample_infos.push_back(
          reader->GetPlayerSampleInfo(type, next_sample_index++));
    }
  }

  // Clear the flag before calling into the player, and release |mutex_|
  // before the call, so that a player that calls back synchronously neither
  // has its new request overwritten nor deadlocks.
  {
    std::lock_guard<std::mutex> lock(mutex_);
    (is_audio ? audio_needs_data_ : video_needs_data_) = false;
  }

  if (sample_infos.empty()) {
    (is_audio ? audio_end_of_stream_written_ : video_end_of_stream_written_) =
        true;
    SbPlayerWriteEndOfStream(player_, type);
  } else {
    SbPlayerWriteSamples(player_, type, sample_infos.data(),
                         static_cast<int>(sample_infos.size()));
  }
}

void EndurancePlayerDriver::PumpDecodeTarget() {
  SbPlayer player = player_;
  graphics_context_provider_.RunOnGlesContextThread([player]() {
    SbDecodeTarget frame = SbPlayerGetCurrentFrame(player);
    if (SbDecodeTargetIsValid(frame)) {
      SbDecodeTargetRelease(frame);
    }
  });
}

void EndurancePlayerDriver::DestroyPlayer() {
  SB_CHECK(thread_checker_.CalledOnValidThread());

  if (!SbPlayerIsValid(player_)) {
    return;
  }
  // The player makes no callback after SbPlayerDestroy() returns.
  SbPlayerDestroy(player_);
  player_ = kSbPlayerInvalid;
  output_mode_ = kSbPlayerOutputModeInvalid;
}

EndurancePlayerDriver::StartupTimes EndurancePlayerDriver::GetStartupTimes() {
  SB_CHECK(thread_checker_.CalledOnValidThread());

  StartupTimes times;
  times.create_start = create_start_time_;
  times.created = created_time_;
  std::lock_guard<std::mutex> lock(mutex_);
  times.initialized = initialized_time_;
  times.presenting = presenting_time_;
  return times;
}

std::optional<EndurancePlayerDriver::PlayerError>
EndurancePlayerDriver::GetPlayerError() {
  SB_CHECK(thread_checker_.CalledOnValidThread());

  std::lock_guard<std::mutex> lock(mutex_);
  return player_error_;
}

// static
void EndurancePlayerDriver::DeallocateSampleCallback(
    SbPlayer player,
    void* context,
    const void* sample_buffer) {
  // The samples belong to the loaded .dmp files, which outlive the player.
}

// static
void EndurancePlayerDriver::DecoderStatusCallback(SbPlayer player,
                                                  void* context,
                                                  SbMediaType type,
                                                  SbPlayerDecoderState state,
                                                  int ticket) {
  EndurancePlayerDriver* driver = static_cast<EndurancePlayerDriver*>(context);
  std::lock_guard<std::mutex> lock(driver->mutex_);
  if (ticket != driver->ticket_) {
    return;
  }
  if (state == kSbPlayerDecoderStateNeedsData) {
    (type == kSbMediaTypeAudio ? driver->audio_needs_data_
                               : driver->video_needs_data_) = true;
  }
  driver->condition_variable_.notify_all();
}

// static
void EndurancePlayerDriver::PlayerStatusCallback(SbPlayer player,
                                                 void* context,
                                                 SbPlayerState state,
                                                 int ticket) {
  EndurancePlayerDriver* driver = static_cast<EndurancePlayerDriver*>(context);
  std::lock_guard<std::mutex> lock(driver->mutex_);
  if (ticket != driver->ticket_) {
    return;
  }
  const Clock::time_point now = Clock::now();
  if (state == kSbPlayerStateInitialized &&
      !driver->initialized_time_.has_value()) {
    driver->initialized_time_ = now;
  }
  if (state == kSbPlayerStatePresenting &&
      !driver->presenting_time_.has_value()) {
    driver->presenting_time_ = now;
  }
  driver->condition_variable_.notify_all();
}

// static
void EndurancePlayerDriver::PlayerErrorCallback(SbPlayer player,
                                                void* context,
                                                SbPlayerError error,
                                                const char* message) {
  SB_LOG(ERROR) << "Player error " << error << ": " << (message ? message : "");
  EndurancePlayerDriver* driver = static_cast<EndurancePlayerDriver*>(context);
  // Set under the mutex so that the notification cannot slip in between a
  // waiter's check and its wait.
  std::lock_guard<std::mutex> lock(driver->mutex_);
  if (!driver->player_error_.has_value()) {
    driver->player_error_ = PlayerError{error, message ? message : ""};
  }
  driver->condition_variable_.notify_all();
}

}  // namespace starboard
