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
#include "base/strings/string_number_conversions.h"
#include "base/time/time.h"
#include "cobalt/wasm/gen/host/drm_host.h"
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

// Base for heap-allocated, non-movable queued/in-flight samples; Starboard
// holds pointers into this struct and `buffer` until OnSbDeallocateSample().
struct PlayerSample {
  PlayerSample(scoped_refptr<BufferStore::Buffer> buffer, int64_t timestamp)
      : buffer(std::move(buffer)), timestamp(timestamp) {
    DCHECK(this->buffer);
  }
  PlayerSample(const PlayerSample&) = delete;
  PlayerSample& operator=(const PlayerSample&) = delete;

  const scoped_refptr<BufferStore::Buffer> buffer;
  const int64_t timestamp;
  bool is_encrypted = false;
  // Points into `subsample_mapping` when `is_encrypted` is true.
  SbDrmSampleInfo sb_drm_info = {};
  std::vector<SbDrmSubSampleMapping> subsample_mapping;
};

struct AudioSampleInfo : PlayerSample {
  AudioSampleInfo(const guest::CobaltPlayerAudioSample& from,
                  scoped_refptr<BufferStore::Buffer> buffer)
      : PlayerSample(std::move(buffer), from.timestamp),
        discarded_duration_from_front(from.discarded_duration_from_front),
        discarded_duration_from_back(from.discarded_duration_from_back) {}

  const int64_t discarded_duration_from_front;
  const int64_t discarded_duration_from_back;
};

struct VideoSampleInfo : PlayerSample {
  VideoSampleInfo(const guest::CobaltPlayerVideoSample& from,
                  scoped_refptr<BufferStore::Buffer> buffer)
      : PlayerSample(std::move(buffer), from.timestamp),
        is_key_frame(from.is_key_frame) {
    if (const guest::CobaltPlayerSampleSideData* from_side_data =
            from.side_data.get()) {
      const base::span<const uint8_t> data = from_side_data->data.get();
      side_data.assign(data.begin(), data.end());
      sb_side_data = {kMatroskaBlockAdditional, side_data.data(),
                      side_data.size()};
    }
  }

  const bool is_key_frame;
  std::vector<uint8_t> side_data;
  // Points into `side_data` when non-empty.
  SbPlayerSampleSideData sb_side_data = {};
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

bool SetDrmInfo(const guest::CobaltDrmSampleInfo* drm_info,
                PlayerSample* sample) {
  if (!drm_info) {
    return true;
  }
  if (!ToSbDrmSampleInfo(*drm_info, sample->buffer->size(),
                         &sample->sb_drm_info, &sample->subsample_mapping)) {
    return false;
  }
  sample->is_encrypted = true;
  return true;
}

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

void ToSbPlayerSampleInfo(SbMediaType type,
                          const PlayerSample& from,
                          SbPlayerSampleInfo* to) {
  *to = {};
  to->type = type;
  to->buffer = from.buffer->data();
  to->buffer_size = static_cast<int>(from.buffer->size());
  to->timestamp = from.timestamp;
  to->drm_info = from.is_encrypted ? &from.sb_drm_info : nullptr;
}

void ToSbPlayerSampleInfo(const AudioSampleInfo& from,
                          const AudioStreamInfo& stream_info,
                          SbPlayerSampleInfo* to) {
  ToSbPlayerSampleInfo(kSbMediaTypeAudio, from, to);
  ToSbMediaAudioStreamInfo(stream_info, &to->audio_sample_info.stream_info);
  to->audio_sample_info.discarded_duration_from_front =
      from.discarded_duration_from_front;
  to->audio_sample_info.discarded_duration_from_back =
      from.discarded_duration_from_back;
}

void ToSbPlayerSampleInfo(const VideoSampleInfo& from,
                          const VideoStreamInfo& stream_info,
                          SbPlayerSampleInfo* to) {
  ToSbPlayerSampleInfo(kSbMediaTypeVideo, from, to);
  ToSbMediaVideoStreamInfo(stream_info, &to->video_sample_info.stream_info);
  to->video_sample_info.is_key_frame = from.is_key_frame;
  if (!from.side_data.empty()) {
    // Starboard's C struct takes a non-const pointer but does not mutate it.
    to->side_data = const_cast<SbPlayerSampleSideData*>(&from.sb_side_data);
    to->side_data_count = 1;
  }
}

}  // namespace

template <typename StreamInfo, typename SampleInfo>
PlayerStream<StreamInfo, SampleInfo>::PlayerStream(StreamInfo stream_info) {
  runs_.push_back({std::move(stream_info), {}});
}

template <typename StreamInfo, typename SampleInfo>
PlayerStream<StreamInfo, SampleInfo>::~PlayerStream() = default;

template <typename StreamInfo, typename SampleInfo>
void PlayerStream<StreamInfo, SampleInfo>::UpdateStreamInfo(
    StreamInfo stream_info) {
  if (runs_.back().samples.empty()) {
    runs_.back().stream_info = std::move(stream_info);
  } else {
    // Keep queued samples paired with their original stream info.
    runs_.push_back({std::move(stream_info), {}});
  }
}

template <typename StreamInfo, typename SampleInfo>
void PlayerStream<StreamInfo, SampleInfo>::AddSample(
    std::unique_ptr<SampleInfo> sample) {
  runs_.back().samples.push_back(std::move(sample));
}

template <typename StreamInfo, typename SampleInfo>
void PlayerStream<StreamInfo, SampleInfo>::ReachEndOfStream() {
  has_eos_ = true;
}

template <typename StreamInfo, typename SampleInfo>
void PlayerStream<StreamInfo, SampleInfo>::Reset() {
  StreamInfo stream_info = std::move(runs_.back().stream_info);
  runs_.clear();
  runs_.push_back({std::move(stream_info), {}});
  has_eos_ = false;
}

template <typename StreamInfo, typename SampleInfo>
void PlayerStream<StreamInfo, SampleInfo>::TakeSamples(
    size_t max_count,
    std::vector<SbPlayerSampleInfo>* infos) {
  while (runs_.size() > 1 && runs_.front().samples.empty()) {
    runs_.pop_front();
  }
  // Drain from one run so all samples in a single Starboard write share one
  // stream info.
  Run& run = runs_.front();
  for (size_t count = 0; count < max_count && !run.samples.empty(); ++count) {
    std::unique_ptr<SampleInfo> sample = std::move(run.samples.front());
    run.samples.pop_front();
    infos->emplace_back();
    ToSbPlayerSampleInfo(*sample, run.stream_info, &infos->back());
    const void* const sample_buffer = sample->buffer->data();
    written_samples_[sample_buffer].samples.push_back(std::move(sample));
  }
}

template <typename StreamInfo, typename SampleInfo>
bool PlayerStream<StreamInfo, SampleInfo>::DeallocateSample(
    const void* sample_buffer) {
  const auto it = written_samples_.find(sample_buffer);
  if (it == written_samples_.end()) {
    return false;
  }
  WrittenSamples& written = it->second;
  if (++written.returned_count == written.samples.size()) {
    written_samples_.erase(it);
  }
  return true;
}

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
               CobaltPlayerErrorCallback error_callback)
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
    LOG(ERROR) << "player: the media has no audio and no video.";
    return;
  }
  if (has_video && video_surface_id == 0) {
    LOG(ERROR) << "player: the media has video, so the video surface id "
                  "can't be 0.";
    return;
  }

  AudioStreamInfo audio_info(audio_stream_info);
  VideoStreamInfo video_info(video_stream_info);
  if ((has_audio && audio_info.codec == kSbMediaAudioCodecNone) ||
      (has_video && video_info.codec == kSbMediaVideoCodecNone)) {
    LOG(ERROR) << "player: the stream info is not valid.";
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
    LOG(ERROR) << "player: the instance is dead.";
    return;
  }
  // Punch-out mode requires neither a window nor a graphics context provider.
  sb_player_ = sb_player_interface_->Create(
      kSbWindowInvalid, &param, &Player::OnSbDeallocateSample,
      &Player::OnSbDecoderStatus, &Player::OnSbPlayerStatus,
      &Player::OnSbPlayerError, this, nullptr);
  if (!SbPlayerIsValid(sb_player_)) {
    LOG(ERROR) << "player: the platform can't make the player.";
    return;
  }
  if (has_audio) {
    audio_stream_.emplace(std::move(audio_info));
    audio_max_samples_per_write_ = static_cast<size_t>(
        std::max(1, sb_player_interface_->GetMaximumNumberOfSamplesPerWrite(
                        sb_player_, kSbMediaTypeAudio)));
  }
  if (has_video) {
    video_width_ = video_info.frame_width;
    video_height_ = video_info.frame_height;
    video_stream_.emplace(std::move(video_info));
    video_max_samples_per_write_ = static_cast<size_t>(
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
  state.has_audio = audio_stream_.has_value();
  state.has_video = video_stream_.has_value();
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
  audio_stream_.reset();
  video_stream_.reset();
}

void Player::WritePendingSamples() {
  if (is_valid() && audio_stream_ && audio_needs_data_) {
    std::vector<SbPlayerSampleInfo> infos;
    audio_stream_->TakeSamples(audio_max_samples_per_write_, &infos);
    if (!infos.empty()) {
      sb_player_interface_->WriteSamples(sb_player_, kSbMediaTypeAudio,
                                         infos.data(),
                                         static_cast<int>(infos.size()));
      audio_needs_data_ = false;
    } else if (audio_stream_->has_eos()) {
      sb_player_interface_->WriteEndOfStream(sb_player_, kSbMediaTypeAudio);
      audio_needs_data_ = false;
    }
  }
  if (is_valid() && video_stream_ && video_needs_data_) {
    std::vector<SbPlayerSampleInfo> infos;
    video_stream_->TakeSamples(video_max_samples_per_write_, &infos);
    if (!infos.empty()) {
      sb_player_interface_->WriteSamples(sb_player_, kSbMediaTypeVideo,
                                         infos.data(),
                                         static_cast<int>(infos.size()));
      video_needs_data_ = false;
    } else if (video_stream_->has_eos()) {
      sb_player_interface_->WriteEndOfStream(sb_player_, kSbMediaTypeVideo);
      video_needs_data_ = false;
    }
  }
}

void Player::Seek(int64_t seek_to_timestamp) {
  if (!is_valid()) {
    return;
  }
  if (audio_stream_) {
    audio_stream_->Reset();
  }
  if (video_stream_) {
    video_stream_->Reset();
  }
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
  if (!audio_stream_ || info.codec == kSbMediaAudioCodecNone) {
    LOG(ERROR) << "player: the player can't take the audio stream info: it "
                  "keeps the one that it has.";
    return;
  }
  audio_stream_->UpdateStreamInfo(std::move(info));
}

void Player::UpdateVideoStreamInfo(
    const guest::CobaltMediaVideoStreamInfo& stream_info) {
  if (!is_valid()) {
    return;
  }
  VideoStreamInfo info(stream_info);
  if (!video_stream_ || info.codec == kSbMediaVideoCodecNone) {
    LOG(ERROR) << "player: the player can't take the video stream info: it "
                  "keeps the one that it has.";
    return;
  }
  video_width_ = info.frame_width;
  video_height_ = info.frame_height;
  video_stream_->UpdateStreamInfo(std::move(info));
  PublishPlayerState();
}

void Player::WriteAudioSamples(
    base::span<const guest::CobaltPlayerAudioSample> samples) {
  if (!is_valid()) {
    return;
  }
  if (!store_) {
    ReportError("the buffer store of the player is destroyed.");
    return;
  }
  for (const guest::CobaltPlayerAudioSample& sample : samples) {
    if (!audio_stream_ || audio_stream_->has_eos()) {
      ReportError(
          "an audio sample is written to a player that has no "
          "audio stream, or after the end of the audio stream.");
      return;
    }
    scoped_refptr<BufferStore::Buffer> buffer =
        store_->GetBuffer(sample.buffer);
    if (!buffer) {
      ReportError(base::NumberToString(sample.buffer) +
                  " is not the id of a buffer of the buffer store.");
      return;
    }
    auto written = std::make_unique<AudioSampleInfo>(sample, std::move(buffer));
    if (!SetDrmInfo(sample.drm_info.get(), written.get())) {
      ReportError("the DRM info of an audio sample is not valid.");
      return;
    }
    // Drop the sample if reading it faulted the env: a faulted `drm_info`
    // reads as absent, and the sample would be queued as clear.
    if (!WasmEnv::Current()) {
      return;
    }
    audio_stream_->AddSample(std::move(written));
  }
  WritePendingSamples();
}

void Player::WriteVideoSamples(
    base::span<const guest::CobaltPlayerVideoSample> samples) {
  if (!is_valid()) {
    return;
  }
  if (!store_) {
    ReportError("the buffer store of the player is destroyed.");
    return;
  }
  for (const guest::CobaltPlayerVideoSample& sample : samples) {
    if (!video_stream_ || video_stream_->has_eos()) {
      ReportError(
          "a video sample is written to a player that has no "
          "video stream, or after the end of the video stream.");
      return;
    }
    scoped_refptr<BufferStore::Buffer> buffer =
        store_->GetBuffer(sample.buffer);
    if (!buffer) {
      ReportError(base::NumberToString(sample.buffer) +
                  " is not the id of a buffer of the buffer store.");
      return;
    }
    const guest::CobaltPlayerSampleSideData* side_data = sample.side_data.get();
    if (side_data &&
        side_data->side_data_type !=
            COBALT_PLAYER_SAMPLE_SIDE_DATA_TYPE_MATROSKA_BLOCK_ADDITIONAL) {
      ReportError("the side data of a video sample is not valid.");
      return;
    }
    auto written = std::make_unique<VideoSampleInfo>(sample, std::move(buffer));
    if (!SetDrmInfo(sample.drm_info.get(), written.get())) {
      ReportError("the DRM info of a video sample is not valid.");
      return;
    }
    // Drop the sample if reading it faulted the env: a faulted `drm_info` or
    // `side_data` reads as absent.
    if (!WasmEnv::Current()) {
      return;
    }
    video_stream_->AddSample(std::move(written));
  }
  WritePendingSamples();
}

void Player::WriteEndOfStream(CobaltMediaType media_type) {
  if (!is_valid()) {
    return;
  }
  if (media_type == COBALT_MEDIA_TYPE_AUDIO && audio_stream_) {
    audio_stream_->ReachEndOfStream();
  } else if (media_type == COBALT_MEDIA_TYPE_VIDEO && video_stream_) {
    video_stream_->ReachEndOfStream();
  }
  WritePendingSamples();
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
      FROM_HERE, base::BindOnce(&Player::HandleDecoderStatus, self->weak_this_,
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

void Player::HandleDecoderStatus(SbMediaType type, int ticket) {
  if (!is_valid() || ticket != ticket_) {
    return;
  }
  if (type == kSbMediaTypeAudio) {
    audio_needs_data_ = true;
  } else if (type == kSbMediaTypeVideo) {
    video_needs_data_ = true;
  }
  WritePendingSamples();
}

void Player::HandleDeallocateSample(const void* sample_buffer) {
  // Starboard does not report which track owns `sample_buffer`; try both.
  if (audio_stream_ && audio_stream_->DeallocateSample(sample_buffer)) {
    return;
  }
  if (video_stream_) {
    video_stream_->DeallocateSample(sample_buffer);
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

void Player::ReportError(const std::string& message) {
  LOG(ERROR) << "player: " << message;
  if (has_error_.exchange(true)) {
    return;
  }
  // Use kSbPlayerErrorDecode for host-detected sample errors (no dedicated
  // Starboard error code exists).
  task_runner_->PostTask(FROM_HERE,
                         base::BindOnce(&Player::RunError, weak_this_,
                                        kSbPlayerErrorDecode, message));
}

}  // namespace cobalt::wasm
