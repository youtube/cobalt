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

#include "cobalt/wasm/host/media/player.h"

#include <stddef.h>
#include <string.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "base/check.h"
#include "base/containers/span.h"
#include "base/containers/to_vector.h"
#include "base/functional/bind.h"
#include "base/location.h"
#include "base/logging.h"
#include "base/no_destructor.h"
#include "base/numerics/safe_conversions.h"
#include "base/strings/stringprintf.h"
#include "base/time/time.h"
#include "cobalt/wasm/gen/host/drm_host.h"
#include "cobalt/wasm/host/common/error_message.h"
#include "cobalt/wasm/host/common/starboard_conversions.h"
#include "starboard/extension/experimental/experimental_features.h"
#include "starboard/system.h"
#include "starboard/window.h"

namespace cobalt::wasm {

// Owned host copy of a guest audio stream configuration.
struct AudioStreamInfo {
  explicit AudioStreamInfo(const guest::CobaltMediaAudioStreamInfo& from)
      : codec(ToSbMediaAudioCodec(from.codec)),
        mime(ToCString(from.mime)),
        number_of_channels(
            base::saturated_cast<uint16_t>(from.number_of_channels)),
        samples_per_second(from.samples_per_second),
        bits_per_sample(base::saturated_cast<uint16_t>(from.bits_per_sample)),
        audio_specific_config(
            base::ToVector(from.audio_specific_config.get())) {}

  SbMediaAudioCodec codec;
  std::string mime;
  uint16_t number_of_channels;
  uint32_t samples_per_second;
  uint16_t bits_per_sample;
  std::vector<uint8_t> audio_specific_config;
};

// Owned host copy of a guest video stream configuration.
struct VideoStreamInfo {
  explicit VideoStreamInfo(const guest::CobaltMediaVideoStreamInfo& from)
      : codec(ToSbMediaVideoCodec(from.codec)),
        mime(ToCString(from.mime)),
        max_video_capabilities(ToCString(from.max_video_capabilities)),
        frame_width(from.frame_width),
        frame_height(from.frame_height) {
    ToSbMediaColorMetadata(from.color_metadata, &color_metadata);
  }

  SbMediaVideoCodec codec;
  std::string mime;
  std::string max_video_capabilities;
  int frame_width;
  int frame_height;
  SbMediaColorMetadata color_metadata;
};

namespace {

// Returns the test override if set, otherwise a stateless process-wide default.
::media::SbPlayerInterface* GetSbPlayerInterface() {
  if (auto* testing_interface = ::media::GetSbPlayerInterfaceForTesting()) {
    return testing_interface;
  }
  static base::NoDestructor<::media::DefaultSbPlayerInterface>
      default_interface;
  return default_interface.get();
}

// Applies guest-supplied experimental features to the current thread before
// SbPlayerCreate(). Called even when `features` is empty because Starboard on
// Android requires features to be set on the creating thread.
void SetExperimentalFeaturesForCurrentThread(
    base::span<const guest::CobaltPlayerExperimentalFeature> features) {
  const auto* api = static_cast<
      const StarboardExtensionExperimentalFeaturesConfigurationApi*>(
      SbSystemGetExtension(
          kStarboardExtensionExperimentalFeaturesConfigurationName));
  if (!api ||
      strcmp(api->name,
             kStarboardExtensionExperimentalFeaturesConfigurationName) != 0 ||
      api->version < 1) {
    return;
  }
  // Reserve upfront so `keys` does not reallocate and invalidate `c_str()`.
  std::vector<std::string> keys;
  keys.reserve(features.size());
  std::vector<StarboardExperimentalFeatureEntry> entries;
  entries.reserve(features.size());
  for (const guest::CobaltPlayerExperimentalFeature& feature : features) {
    keys.push_back(ToCString(feature.key));
    entries.push_back({keys.back().c_str(), feature.value});
  }
  const StarboardExtensionExperimentalFeatures sb_features = {entries.data(),
                                                              entries.size()};
  api->SetExperimentalFeaturesForCurrentThread(&sb_features);
}

// What the SbPlayerSampleInfo of one sample points at during a write.
// Starboard copies the DRM info before WriteSamples() returns. It reads
// `buffer` and `side_data` until it deallocates the sample, so the player
// keeps those two (Player::WrittenSample).
struct SampleScratch {
  scoped_refptr<BufferStore::Buffer> buffer;
  SbDrmSampleInfo drm_info = {};
  // `drm_info` points into it.
  std::vector<SbDrmSubSampleMapping> subsample_mapping;
  // Video only. `sb_side_data` points into `side_data`.
  std::vector<uint8_t> side_data;
  SbPlayerSampleSideData sb_side_data = {};
};

// Populates `to` with pointers borrowing from `from`.
void ToSbMediaAudioStreamInfo(const AudioStreamInfo& from,
                              SbMediaAudioStreamInfo* to) {
  *to = {};
  to->codec = from.codec;
  to->mime = from.mime.c_str();
  to->number_of_channels = from.number_of_channels;
  to->samples_per_second = from.samples_per_second;
  to->bits_per_sample = from.bits_per_sample;
  to->audio_specific_config_size =
      base::saturated_cast<uint16_t>(from.audio_specific_config.size());
  to->audio_specific_config = from.audio_specific_config.data();
}

void ToSbMediaVideoStreamInfo(const VideoStreamInfo& from,
                              SbMediaVideoStreamInfo* to) {
  *to = {};
  to->codec = from.codec;
  to->mime = from.mime.c_str();
  to->max_video_capabilities = from.max_video_capabilities.c_str();
  to->frame_width = from.frame_width;
  to->frame_height = from.frame_height;
  to->color_metadata = from.color_metadata;
}

// Fills what audio and video samples share. `to` borrows from `scratch`,
// which has the buffer of the sample. Returns false if `drm_info` is not
// valid.
bool ToSbPlayerSampleInfo(SbMediaType type,
                          int64_t timestamp,
                          const guest::CobaltDrmSampleInfo* drm_info,
                          SampleScratch* scratch,
                          SbPlayerSampleInfo* to) {
  *to = {};
  to->type = type;
  to->buffer = scratch->buffer->data();
  to->buffer_size = static_cast<int>(scratch->buffer->size());
  to->timestamp = timestamp;
  if (drm_info) {
    if (!ToSbDrmSampleInfo(*drm_info, scratch->buffer->size(),
                           &scratch->drm_info, &scratch->subsample_mapping)) {
      return false;
    }
    to->drm_info = &scratch->drm_info;
  }
  return true;
}

}  // namespace

// static
CobaltPlayerOutputMode Player::GetPreferredOutputMode(
    SbDrmSystem sb_drm_system,
    const guest::CobaltMediaAudioStreamInfo& audio_stream_info,
    const guest::CobaltMediaVideoStreamInfo& video_stream_info,
    CobaltPlayerOutputMode output_mode) {
  const bool has_audio =
      audio_stream_info.codec != COBALT_MEDIA_AUDIO_CODEC_NONE;
  const bool has_video =
      video_stream_info.codec != COBALT_MEDIA_VIDEO_CODEC_NONE;
  if (!has_audio && !has_video) {
    LOG(ERROR) << "player: the media has no audio and no video.";
    return COBALT_PLAYER_OUTPUT_MODE_INVALID;
  }

  const AudioStreamInfo audio_info(audio_stream_info);
  const VideoStreamInfo video_info(video_stream_info);
  if ((has_audio && audio_info.codec == kSbMediaAudioCodecNone) ||
      (has_video && video_info.codec == kSbMediaVideoCodecNone)) {
    LOG(ERROR) << "player: the stream info is not valid.";
    return COBALT_PLAYER_OUTPUT_MODE_INVALID;
  }
  SbPlayerCreationParam param = {};
  param.drm_system = sb_drm_system;
  ToSbMediaAudioStreamInfo(audio_info, &param.audio_stream_info);
  ToSbMediaVideoStreamInfo(video_info, &param.video_stream_info);
  param.output_mode = static_cast<SbPlayerOutputMode>(output_mode);
  return static_cast<CobaltPlayerOutputMode>(
      GetSbPlayerInterface()->GetPreferredOutputMode(&param));
}

Player::Player(const WasmEnvPtr& env,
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
               CobaltRuntimeErrorMessage* error_message)
    : WasmResource(kType),
      HostPlayerClient(video_surface_id),
      task_runner_(env->task_runner()),
      store_(std::move(store)),
      decoder_status_callback_(std::move(decoder_status_callback)),
      status_callback_(std::move(status_callback)),
      error_callback_(std::move(error_callback)),
      sb_player_interface_(GetSbPlayerInterface()) {
  weak_this_ = weak_factory_.GetWeakPtr();

  const bool has_audio =
      audio_stream_info.codec != COBALT_MEDIA_AUDIO_CODEC_NONE;
  const bool has_video =
      video_stream_info.codec != COBALT_MEDIA_VIDEO_CODEC_NONE;
  if (!has_audio && !has_video) {
    WriteErrorMessage("At least one audio or video track is required",
                      error_message);
    return;
  }
  if (has_video && video_surface_id == 0) {
    WriteErrorMessage("Video track requires a non-zero video_surface_id",
                      error_message);
    return;
  }

  AudioStreamInfo audio_info(audio_stream_info);
  VideoStreamInfo video_info(video_stream_info);
  // The conversion gives no codec for a value that the IDL does not declare.
  if (has_audio && audio_info.codec == kSbMediaAudioCodecNone) {
    WriteErrorMessage(
        base::StringPrintf("Invalid audio codec: %u",
                           static_cast<uint32_t>(audio_stream_info.codec)),
        error_message);
    return;
  }
  if (has_video && video_info.codec == kSbMediaVideoCodecNone) {
    WriteErrorMessage(
        base::StringPrintf("Invalid video codec: %u",
                           static_cast<uint32_t>(video_stream_info.codec)),
        error_message);
    return;
  }

  SbPlayerCreationParam param = {};
  param.drm_system = sb_drm_system;
  ToSbMediaAudioStreamInfo(audio_info, &param.audio_stream_info);
  ToSbMediaVideoStreamInfo(video_info, &param.video_stream_info);
  param.output_mode = static_cast<SbPlayerOutputMode>(output_mode);
  SetExperimentalFeaturesForCurrentThread(experimental_features);
  // Abort if reading guest stream infos or experimental features faulted `env`.
  if (!env) {
    WriteErrorMessage("Wasm instance faulted while reading player config",
                      error_message);
    return;
  }
  // Punch-out mode requires neither a window nor a graphics context provider.
  sb_player_ = sb_player_interface_->Create(
      kSbWindowInvalid, &param, &Player::OnSbDeallocateSample,
      &Player::OnSbDecoderStatus, &Player::OnSbPlayerStatus,
      &Player::OnSbPlayerError, this, nullptr);
  if (!SbPlayerIsValid(sb_player_)) {
    // What SbPlayerCreate() said, as it is.
    WriteErrorMessage(creation_error_message_.empty() ? "SbPlayerCreate failed"
                                                      : creation_error_message_,
                      error_message);
    return;
  }
  if (has_audio) {
    audio_stream_info_ =
        std::make_unique<AudioStreamInfo>(std::move(audio_info));
    audio_max_samples_per_write_ = static_cast<uint32_t>(
        std::max(1, sb_player_interface_->GetMaximumNumberOfSamplesPerWrite(
                        sb_player_, kSbMediaTypeAudio)));
  }
  if (has_video) {
    video_width_ = video_info.frame_width;
    video_height_ = video_info.frame_height;
    video_stream_info_ =
        std::make_unique<VideoStreamInfo>(std::move(video_info));
    video_max_samples_per_write_ = static_cast<uint32_t>(
        std::max(1, sb_player_interface_->GetMaximumNumberOfSamplesPerWrite(
                        sb_player_, kSbMediaTypeVideo)));
  }
  Register();
  PublishPlayerState();
}

Player::~Player() {
  DestroySbPlayer();
}

void Player::OnWasmEnvShutdown() {
  DestroySbPlayer();
}

void Player::OnWebPlayerBoundsChanged(const WasmPlayerBounds& bounds) {
  if (!task_runner_->RunsTasksInCurrentSequence()) {
    // Called on the web player thread while PlayerRegistry holds its lock;
    // only touch thread-safe members (`task_runner_` and `weak_this_`).
    task_runner_->PostTask(
        FROM_HERE,
        base::BindOnce(&Player::OnWebPlayerBoundsChanged, weak_this_, bounds));
    return;
  }
  is_placed_by_web_player_ = true;
  if (!is_valid()) {
    return;
  }
  sb_player_interface_->SetBounds(sb_player_, bounds.z_index, bounds.x,
                                  bounds.y, bounds.width, bounds.height);
}

void Player::PublishPlayerState() {
  // Check SbPlayerIsValid() rather than is_valid(): an errored player still
  // publishes its state (as not playing).
  if (!SbPlayerIsValid(sb_player_)) {
    return;
  }
  WasmPlayerState state;
  state.has_audio = audio_stream_info_ != nullptr;
  state.has_video = video_stream_info_ != nullptr;
  state.video_width = video_width_;
  state.video_height = video_height_;
  state.playing = !has_error_ && has_presented_ && playback_rate_ > 0.0;
  state.audible = state.has_audio && volume_ > 0.0;
  UpdateHostPlayerState(state);
}

void Player::DestroySbPlayer() {
  // Unregister first to stop cross-thread PlayerRegistry callbacks before
  // tearing down player state.
  Unregister();
  // Check SbPlayerIsValid() directly: an errored player still owns an SbPlayer.
  if (SbPlayerIsValid(sb_player_)) {
    sb_player_interface_->Destroy(sb_player_);
    sb_player_ = kSbPlayerInvalid;
  }
  audio_written_samples_.clear();
  video_written_samples_.clear();
}

void Player::Seek(int64_t seek_to_timestamp) {
  if (!is_valid()) {
    return;
  }
  // The seek flushes the decoders: what was written before it, and what the
  // decoders asked for before it, no longer counts.
  audio_has_eos_ = false;
  video_has_eos_ = false;
  audio_needs_data_ = false;
  video_needs_data_ = false;
  seek_to_timestamp = std::max<int64_t>(seek_to_timestamp, 0);
  ticket_ = ticket_ == std::numeric_limits<int>::max() ? 1 : ticket_ + 1;
  sb_player_interface_->Seek(sb_player_, base::Microseconds(seek_to_timestamp),
                             ticket_);
}

void Player::UpdateAudioStreamInfo(
    const guest::CobaltMediaAudioStreamInfo& stream_info) {
  if (!is_valid()) {
    return;
  }
  // Tracks are fixed at creation; codec compatibility is checked by the guest
  // via `can_change_type`.
  AudioStreamInfo info(stream_info);
  if (!audio_stream_info_ || info.codec == kSbMediaAudioCodecNone) {
    LOG(ERROR) << "player: the player can't take the audio stream info: it "
                  "keeps the one that it has.";
    return;
  }
  *audio_stream_info_ = std::move(info);
}

void Player::UpdateVideoStreamInfo(
    const guest::CobaltMediaVideoStreamInfo& stream_info) {
  if (!is_valid()) {
    return;
  }
  VideoStreamInfo info(stream_info);
  if (!video_stream_info_ || info.codec == kSbMediaVideoCodecNone) {
    LOG(ERROR) << "player: the player can't take the video stream info: it "
                  "keeps the one that it has.";
    return;
  }
  video_width_ = info.frame_width;
  video_height_ = info.frame_height;
  *video_stream_info_ = std::move(info);
  PublishPlayerState();
}

CobaltPlayerWriteResult Player::WriteAudioSamples(
    base::span<const guest::CobaltPlayerAudioSample> samples) {
  if (!is_valid()) {
    return COBALT_PLAYER_WRITE_RESULT_PLAYER_ERROR;
  }
  if (!audio_stream_info_) {
    return COBALT_PLAYER_WRITE_RESULT_NO_STREAM;
  }
  if (audio_has_eos_) {
    return COBALT_PLAYER_WRITE_RESULT_END_OF_STREAM_WRITTEN;
  }
  if (!audio_needs_data_) {
    return COBALT_PLAYER_WRITE_RESULT_NOT_READY;
  }
  if (samples.empty() || samples.size() > audio_max_samples_per_write_) {
    LOG(ERROR) << "player: a write of " << samples.size()
               << " audio samples: the player takes 1 to "
               << audio_max_samples_per_write_ << ".";
    return COBALT_PLAYER_WRITE_RESULT_INVALID_SAMPLE_COUNT;
  }
  if (!store_) {
    LOG(ERROR) << "player: the buffer store of the player is destroyed.";
    return COBALT_PLAYER_WRITE_RESULT_INVALID_SAMPLE;
  }
  // Both are sized up front: `infos` points into `scratch`.
  std::vector<SbPlayerSampleInfo> infos(samples.size());
  std::vector<SampleScratch> scratch(samples.size());
  for (size_t i = 0; i < samples.size(); ++i) {
    const guest::CobaltPlayerAudioSample& sample = samples[i];
    scratch[i].buffer = store_->GetBuffer(sample.buffer);
    if (!scratch[i].buffer) {
      LOG(ERROR) << "player: " << sample.buffer
                 << " is not the id of a buffer of the buffer store.";
      return COBALT_PLAYER_WRITE_RESULT_INVALID_SAMPLE;
    }
    if (!ToSbPlayerSampleInfo(kSbMediaTypeAudio, sample.timestamp,
                              sample.drm_info.get(), &scratch[i], &infos[i])) {
      LOG(ERROR) << "player: the DRM info of an audio sample is not valid.";
      return COBALT_PLAYER_WRITE_RESULT_INVALID_SAMPLE;
    }
    SbMediaAudioSampleInfo& audio_info = infos[i].audio_sample_info;
    ToSbMediaAudioStreamInfo(*audio_stream_info_, &audio_info.stream_info);
    audio_info.discarded_duration_from_front =
        sample.discarded_duration_from_front;
    audio_info.discarded_duration_from_back =
        sample.discarded_duration_from_back;
  }
  // Write nothing if reading the samples faulted the env: a faulted `drm_info`
  // reads as absent, and its sample would be written as clear.
  if (!WasmEnv::Current()) {
    return COBALT_PLAYER_WRITE_RESULT_PLAYER_ERROR;
  }
  // Starboard reads the buffers until it deallocates the samples.
  for (SampleScratch& written : scratch) {
    audio_written_samples_.push_back({std::move(written.buffer), {}});
  }
  audio_needs_data_ = false;
  sb_player_interface_->WriteSamples(sb_player_, kSbMediaTypeAudio,
                                     infos.data(),
                                     static_cast<int>(infos.size()));
  return COBALT_PLAYER_WRITE_RESULT_WRITTEN;
}

CobaltPlayerWriteResult Player::WriteVideoSamples(
    base::span<const guest::CobaltPlayerVideoSample> samples) {
  if (!is_valid()) {
    return COBALT_PLAYER_WRITE_RESULT_PLAYER_ERROR;
  }
  if (!video_stream_info_) {
    return COBALT_PLAYER_WRITE_RESULT_NO_STREAM;
  }
  if (video_has_eos_) {
    return COBALT_PLAYER_WRITE_RESULT_END_OF_STREAM_WRITTEN;
  }
  if (!video_needs_data_) {
    return COBALT_PLAYER_WRITE_RESULT_NOT_READY;
  }
  if (samples.empty() || samples.size() > video_max_samples_per_write_) {
    LOG(ERROR) << "player: a write of " << samples.size()
               << " video samples: the player takes 1 to "
               << video_max_samples_per_write_ << ".";
    return COBALT_PLAYER_WRITE_RESULT_INVALID_SAMPLE_COUNT;
  }
  if (!store_) {
    LOG(ERROR) << "player: the buffer store of the player is destroyed.";
    return COBALT_PLAYER_WRITE_RESULT_INVALID_SAMPLE;
  }
  // Both are sized up front: `infos` points into `scratch`.
  std::vector<SbPlayerSampleInfo> infos(samples.size());
  std::vector<SampleScratch> scratch(samples.size());
  for (size_t i = 0; i < samples.size(); ++i) {
    const guest::CobaltPlayerVideoSample& sample = samples[i];
    SampleScratch& written = scratch[i];
    written.buffer = store_->GetBuffer(sample.buffer);
    if (!written.buffer) {
      LOG(ERROR) << "player: " << sample.buffer
                 << " is not the id of a buffer of the buffer store.";
      return COBALT_PLAYER_WRITE_RESULT_INVALID_SAMPLE;
    }
    const guest::CobaltPlayerSampleSideData* side_data = sample.side_data.get();
    if (side_data &&
        side_data->side_data_type !=
            COBALT_PLAYER_SAMPLE_SIDE_DATA_TYPE_MATROSKA_BLOCK_ADDITIONAL) {
      LOG(ERROR) << "player: the side data of a video sample is not valid.";
      return COBALT_PLAYER_WRITE_RESULT_INVALID_SAMPLE;
    }
    if (!ToSbPlayerSampleInfo(kSbMediaTypeVideo, sample.timestamp,
                              sample.drm_info.get(), &written, &infos[i])) {
      LOG(ERROR) << "player: the DRM info of a video sample is not valid.";
      return COBALT_PLAYER_WRITE_RESULT_INVALID_SAMPLE;
    }
    SbMediaVideoSampleInfo& video_info = infos[i].video_sample_info;
    ToSbMediaVideoStreamInfo(*video_stream_info_, &video_info.stream_info);
    video_info.is_key_frame = sample.is_key_frame;
    if (side_data) {
      // Starboard reads the side data until it deallocates the sample, so it
      // gets a host copy and not the bytes in the guest's memory.
      const base::span<const uint8_t> data = side_data->data.get();
      written.side_data.assign(data.begin(), data.end());
    }
    // Side data with no bytes is left out: Starboard takes no null `data`.
    if (!written.side_data.empty()) {
      written.sb_side_data = {kMatroskaBlockAdditional,
                              written.side_data.data(),
                              written.side_data.size()};
      infos[i].side_data = &written.sb_side_data;
      infos[i].side_data_count = 1;
    }
  }
  // Write nothing if reading the samples faulted the env: a faulted `drm_info`
  // or `side_data` reads as absent.
  if (!WasmEnv::Current()) {
    return COBALT_PLAYER_WRITE_RESULT_PLAYER_ERROR;
  }
  // Starboard reads the buffers and the side data until it deallocates the
  // samples. Moving `side_data` keeps its bytes where `sb_side_data` points.
  for (SampleScratch& written : scratch) {
    video_written_samples_.push_back(
        {std::move(written.buffer), std::move(written.side_data)});
  }
  video_needs_data_ = false;
  sb_player_interface_->WriteSamples(sb_player_, kSbMediaTypeVideo,
                                     infos.data(),
                                     static_cast<int>(infos.size()));
  return COBALT_PLAYER_WRITE_RESULT_WRITTEN;
}

CobaltPlayerWriteResult Player::WriteEndOfStream(CobaltMediaType media_type) {
  DCHECK(media_type == COBALT_MEDIA_TYPE_AUDIO ||
         media_type == COBALT_MEDIA_TYPE_VIDEO);
  if (!is_valid()) {
    return COBALT_PLAYER_WRITE_RESULT_PLAYER_ERROR;
  }
  const bool is_audio = media_type == COBALT_MEDIA_TYPE_AUDIO;
  const bool has_stream =
      is_audio ? audio_stream_info_ != nullptr : video_stream_info_ != nullptr;
  bool& has_eos = is_audio ? audio_has_eos_ : video_has_eos_;
  bool& needs_data = is_audio ? audio_needs_data_ : video_needs_data_;
  if (!has_stream) {
    return COBALT_PLAYER_WRITE_RESULT_NO_STREAM;
  }
  if (has_eos) {
    return COBALT_PLAYER_WRITE_RESULT_END_OF_STREAM_WRITTEN;
  }
  if (!needs_data) {
    return COBALT_PLAYER_WRITE_RESULT_NOT_READY;
  }
  has_eos = true;
  needs_data = false;
  sb_player_interface_->WriteEndOfStream(
      sb_player_, is_audio ? kSbMediaTypeAudio : kSbMediaTypeVideo);
  return COBALT_PLAYER_WRITE_RESULT_WRITTEN;
}

uint32_t Player::GetMaximumNumberOfSamplesPerWrite(
    CobaltMediaType media_type) const {
  return media_type == COBALT_MEDIA_TYPE_AUDIO ? audio_max_samples_per_write_
                                               : video_max_samples_per_write_;
}

void Player::SetBounds(int32_t z_index,
                       int32_t x,
                       int32_t y,
                       int32_t width,
                       int32_t height) {
  if (!is_valid() || is_placed_by_web_player_ || width < 0 || height < 0) {
    return;
  }
  sb_player_interface_->SetBounds(sb_player_, z_index, x, y, width, height);
}

bool Player::SetPlaybackRate(double playback_rate) {
  constexpr double kMinPlaybackRate = 0.0;
  constexpr double kMaxPlaybackRate = 16.0;
  // Reject NaN explicitly because std::clamp() propagates it.
  if (!is_valid() || std::isnan(playback_rate)) {
    return false;
  }
  playback_rate = std::clamp(playback_rate, kMinPlaybackRate, kMaxPlaybackRate);
  if (!sb_player_interface_->SetPlaybackRate(sb_player_, playback_rate)) {
    return false;
  }
  playback_rate_ = playback_rate;
  PublishPlayerState();
  return true;
}

void Player::SetVolume(double volume) {
  constexpr double kMinVolume = 0.0;
  constexpr double kMaxVolume = 1.0;
  if (!is_valid() || std::isnan(volume)) {
    return;
  }
  volume_ = std::clamp(volume, kMinVolume, kMaxVolume);
  sb_player_interface_->SetVolume(sb_player_, volume_);
  PublishPlayerState();
}

void Player::GetInfo(CobaltPlayerInfo* info) {
  SbPlayerInfo sb_info = {};
  if (is_valid()) {
    sb_player_interface_->GetInfo(sb_player_, &sb_info);
  }
  FromSbPlayerInfo(sb_info, info);
}

// static
void Player::OnSbDecoderStatus(SbPlayer sb_player,
                               void* context,
                               SbMediaType type,
                               SbPlayerDecoderState state,
                               int ticket) {
  Player* self = static_cast<Player*>(context);
  self->task_runner_->PostTask(
      FROM_HERE, base::BindOnce(&Player::RunDecoderStatus, self->weak_this_,
                                type, ticket));
}

// static
void Player::OnSbPlayerStatus(SbPlayer sb_player,
                              void* context,
                              SbPlayerState state,
                              int ticket) {
  Player* self = static_cast<Player*>(context);
  self->task_runner_->PostTask(
      FROM_HERE,
      base::BindOnce(&Player::RunStatus, self->weak_this_, state, ticket));
}

// static
void Player::OnSbPlayerError(SbPlayer sb_player,
                             void* context,
                             SbPlayerError error,
                             const char* message) {
  Player* self = static_cast<Player*>(context);
  if (!SbPlayerIsValid(sb_player) &&
      self->task_runner_->RunsTasksInCurrentSequence()) {
    // SbPlayerCreate() reports why it makes no player before it returns, on
    // the thread that called it. The constructor is still running, and reads
    // the message next. No task is posted: there will be no player.
    self->creation_error_message_ = FromSbString(message);
    return;
  }
  if (self->has_error_.exchange(true)) {
    return;
  }
  self->task_runner_->PostTask(
      FROM_HERE, base::BindOnce(&Player::RunError, self->weak_this_, error,
                                FromSbString(message)));
}

// static
void Player::OnSbDeallocateSample(SbPlayer sb_player,
                                  void* context,
                                  const void* sample_buffer) {
  Player* self = static_cast<Player*>(context);
  self->task_runner_->PostTask(FROM_HERE,
                               base::BindOnce(&Player::HandleDeallocateSample,
                                              self->weak_this_, sample_buffer));
}

void Player::RunDecoderStatus(SbMediaType type, int ticket) {
  // A request from before the last Seek() is dropped: Starboard asks again.
  if (!is_valid() || ticket != ticket_) {
    return;
  }
  CobaltMediaType media_type;
  if (type == kSbMediaTypeAudio && audio_stream_info_) {
    audio_needs_data_ = true;
    media_type = COBALT_MEDIA_TYPE_AUDIO;
  } else if (type == kSbMediaTypeVideo && video_stream_info_) {
    video_needs_data_ = true;
    media_type = COBALT_MEDIA_TYPE_VIDEO;
  } else {
    return;
  }
  decoder_status_callback_.Run(handle(), media_type,
                               COBALT_PLAYER_DECODER_STATE_NEEDS_DATA);
}

void Player::HandleDeallocateSample(const void* sample_buffer) {
  // Starboard gives the address of the buffer, and not the track. It
  // deallocates the samples of a track mostly in the order of the writes, so
  // the sample is nearly always the oldest one of its track: look at the
  // oldest sample of each track first, then at the second oldest, and so on.
  const size_t count =
      std::max(audio_written_samples_.size(), video_written_samples_.size());
  for (size_t i = 0; i < count; ++i) {
    if (i < audio_written_samples_.size() &&
        audio_written_samples_[i].buffer->data() == sample_buffer) {
      audio_written_samples_.erase(audio_written_samples_.begin() + i);
      return;
    }
    if (i < video_written_samples_.size() &&
        video_written_samples_[i].buffer->data() == sample_buffer) {
      video_written_samples_.erase(video_written_samples_.begin() + i);
      return;
    }
  }
}

void Player::RunStatus(SbPlayerState state, int ticket) {
  // Always deliver kSbPlayerStateInitialized even if Seek() advanced `ticket_`.
  if (!is_valid() ||
      (ticket != ticket_ && state != kSbPlayerStateInitialized)) {
    return;
  }
  if (state == kSbPlayerStatePresenting && !has_presented_) {
    has_presented_ = true;
    PublishPlayerState();
  } else if (state == kSbPlayerStateEndOfStream && has_presented_) {
    has_presented_ = false;
    PublishPlayerState();
  }
  status_callback_.Run(handle(), static_cast<CobaltPlayerState>(state));
}

void Player::RunError(SbPlayerError error, const std::string& message) {
  // Check SbPlayerIsValid() rather than is_valid() since `has_error_` is
  // already true.
  if (!SbPlayerIsValid(sb_player_)) {
    return;
  }
  PublishPlayerState();
  error_callback_.Run(handle(), static_cast<CobaltPlayerError>(error), message);
}

}  // namespace cobalt::wasm
