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

// A copy of the audio stream info of the guest, with its strings, as
// Starboard takes it. A codec that is not of the enum becomes NONE, which
// says that the media has no audio. Starboard has the channels and the bits
// of a sample in 16 bits: a larger number becomes the largest that it has.
// The other values are those of the guest.
struct AudioStreamInfo {
  explicit AudioStreamInfo(const guest::CobaltMediaAudioStreamInfo& from)
      : codec(static_cast<SbMediaAudioCodec>(from.codec)),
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

// The same for video.
struct VideoStreamInfo {
  explicit VideoStreamInfo(const guest::CobaltMediaVideoStreamInfo& from)
      : codec(static_cast<SbMediaVideoCodec>(from.codec)),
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

// What an audio and a video sample that the guest has written both have: the
// bytes, which are a buffer of the store, the timestamp, and what decrypts
// the sample. AudioSampleInfo and VideoSampleInfo derive from it. It is what
// Starboard needs to know of a sample, but for its stream info, which is the
// stream's.
//
// A sample is made on the heap, and is not copied or moved: Starboard is
// given pointers into it. Its stream has it from when the guest writes it
// until Starboard gives it back.
struct PlayerSample {
  // `buffer` is the buffer of the store that the guest named: it is not
  // null.
  PlayerSample(scoped_refptr<BufferStore::Buffer> buffer, int64_t timestamp)
      : buffer(std::move(buffer)), timestamp(timestamp) {
    DCHECK(this->buffer);
  }
  PlayerSample(const PlayerSample&) = delete;
  PlayerSample& operator=(const PlayerSample&) = delete;

  const scoped_refptr<BufferStore::Buffer> buffer;
  const int64_t timestamp;
  // What decrypts the sample, if it is encrypted. `sb_drm_info` points to
  // `subsample_mapping`.
  bool is_encrypted = false;
  SbDrmSampleInfo sb_drm_info = {};
  std::vector<SbDrmSubSampleMapping> subsample_mapping;
};

// An audio sample: a PlayerSample, and the durations that are discarded.
// `buffer` is the buffer that the sample of the guest names.
struct AudioSampleInfo : PlayerSample {
  AudioSampleInfo(const guest::CobaltPlayerAudioSample& from,
                  scoped_refptr<BufferStore::Buffer> buffer)
      : PlayerSample(std::move(buffer), from.timestamp),
        discarded_duration_from_front(from.discarded_duration_from_front),
        discarded_duration_from_back(from.discarded_duration_from_back) {}

  const int64_t discarded_duration_from_front;
  const int64_t discarded_duration_from_back;
};

// A video sample: a PlayerSample, whether it is a key frame, and its side
// data. The sample of the guest has at most one side data, of the one type
// that there is.
struct VideoSampleInfo : PlayerSample {
  VideoSampleInfo(const guest::CobaltPlayerVideoSample& from,
                  scoped_refptr<BufferStore::Buffer> buffer)
      : PlayerSample(std::move(buffer), from.timestamp),
        is_key_frame(from.is_key_frame) {
    const base::span<const guest::CobaltPlayerSampleSideData> all_side_data =
        from.side_data.get();
    if (!all_side_data.empty()) {
      const base::span<const uint8_t> data = all_side_data[0].data.get();
      side_data.assign(data.begin(), data.end());
      sb_side_data = {kMatroskaBlockAdditional, side_data.data(),
                      side_data.size()};
    }
  }

  const bool is_key_frame;
  // Empty if the sample has none. Starboard is given its address, and can
  // read it until it gives the sample back.
  std::vector<uint8_t> side_data;
  // Points to `side_data`.
  SbPlayerSampleSideData sb_side_data = {};
};

namespace {

// Starboard's player functions: the interface that a test has set, or else
// one object for the whole process. That object has no state, so the players
// of all instances can call it, each on its own thread.
::media::SbPlayerInterface* GetSbPlayerInterface() {
  if (auto* testing_interface = ::media::GetSbPlayerInterfaceForTesting()) {
    return testing_interface;
  }
  static base::NoDestructor<::media::DefaultSbPlayerInterface>
      default_interface;
  return default_interface.get();
}

// Gives Starboard the experimental features of the players that the current
// thread makes from now on: Starboard reads them when it makes a player, from
// the thread that makes it. A feature that is not in `features` has its
// default. On Android SbPlayerCreate() is a fatal error on a thread that has
// set none, so they are set also when `features` is empty. The features that
// Cobalt has, the settings of h5vcc.settings, are not added. Does nothing on
// a platform without the extension.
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
  // Starboard takes keys that end with a 0, and copies them. `keys` has its
  // full size reserved, so that a key stays where its entry points.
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

// Gives `sample` the DRM info of the sample of the guest: `drm_info` has one
// element if the sample is encrypted, and none if it is not. False if
// Starboard can't be given it.
bool SetDrmInfo(base::span<const guest::CobaltDrmSampleInfo> drm_info,
                PlayerSample* sample) {
  if (drm_info.empty()) {
    return true;
  }
  // The subsamples are, together, the bytes of the buffer.
  if (!ToSbDrmSampleInfo(drm_info[0], sample->buffer->size(),
                         &sample->sb_drm_info, &sample->subsample_mapping)) {
    return false;
  }
  sample->is_encrypted = true;
  return true;
}

// `from` for Starboard, in `to`. The pointers of `to` are to `from`:
// Starboard copies what it needs in the call that it is given to.
void ToSbMediaAudioStreamInfo(const AudioStreamInfo& from,
                              SbMediaAudioStreamInfo* to) {
  *to = {};
  to->codec = from.codec;
  to->mime = from.mime.c_str();
  to->number_of_channels = from.number_of_channels;
  to->samples_per_second = from.samples_per_second;
  to->bits_per_sample = from.bits_per_sample;
  // Starboard has the size in 16 bits: it sees no more of a larger config.
  to->audio_specific_config_size =
      base::saturated_cast<uint16_t>(from.audio_specific_config.size());
  to->audio_specific_config = from.audio_specific_config.data();
}

// The same for video.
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

// What an audio and a video sample both have, for Starboard: `to` is made
// empty, and then gets `type` and what `from` has. The pointers of `to` are
// to `from`, and to its buffer.
void ToSbPlayerSampleInfo(SbMediaType type,
                          const PlayerSample& from,
                          SbPlayerSampleInfo* to) {
  *to = {};
  to->type = type;
  // Starboard gives this address back when it has done with the sample.
  to->buffer = from.buffer->data();
  // At most the maximum size of a store, which is an int32_t.
  to->buffer_size = static_cast<int>(from.buffer->size());
  to->timestamp = from.timestamp;
  to->drm_info = from.is_encrypted ? &from.sb_drm_info : nullptr;
}

// The sample `from` for Starboard, in `to`, with the stream info that the
// player had when the guest wrote the sample. The pointers of `to` are to
// `from` and to `stream_info`.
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

// The same for video.
void ToSbPlayerSampleInfo(const VideoSampleInfo& from,
                          const VideoStreamInfo& stream_info,
                          SbPlayerSampleInfo* to) {
  ToSbPlayerSampleInfo(kSbMediaTypeVideo, from, to);
  ToSbMediaVideoStreamInfo(stream_info, &to->video_sample_info.stream_info);
  to->video_sample_info.is_key_frame = from.is_key_frame;
  // Starboard is given no side data that is empty.
  if (!from.side_data.empty()) {
    // Starboard's struct has a pointer that is not const: it does not write
    // through it.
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
    // No sample waits with the stream info that the player had.
    runs_.back().stream_info = std::move(stream_info);
  } else {
    // The samples that wait keep the stream info that they were written
    // with: the samples that are written from now on are a new run.
    runs_.push_back({std::move(stream_info), {}});
  }
}

template <typename StreamInfo, typename SampleInfo>
void PlayerStream<StreamInfo, SampleInfo>::AddSample(
    std::unique_ptr<SampleInfo> sample) {
  // It is of the stream info that the player has now, which is that of the
  // last run. Starboard gets the two together later.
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
  // A run that is not the last, and whose samples are all given, is done.
  while (runs_.size() > 1 && runs_.front().samples.empty()) {
    runs_.pop_front();
  }
  // The samples of one run, so of one stream info.
  Run& run = runs_.front();
  for (size_t count = 0; count < max_count && !run.samples.empty(); ++count) {
    std::unique_ptr<SampleInfo> sample = std::move(run.samples.front());
    run.samples.pop_front();
    // What is the sample's own, and the stream info, which is the stream's:
    // the two come together here, as in SbPlayerBridge. The stream info
    // points to the run, which stays until the next call.
    infos->emplace_back();
    ToSbPlayerSampleInfo(*sample, run.stream_info, &infos->back());
    // The sample is on the heap, and stays where it is: it is the stream's
    // until Starboard gives it back.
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
  // Starboard has done with one sample of the buffer. When it has done with
  // them all, they go: the memory of the buffer is free if the store has it
  // no more either.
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
  // A playback has audio or video.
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

  // A playback has audio or video.
  const bool has_audio =
      audio_stream_info.codec != COBALT_MEDIA_AUDIO_CODEC_NONE;
  const bool has_video =
      video_stream_info.codec != COBALT_MEDIA_VIDEO_CODEC_NONE;
  if (!has_audio && !has_video) {
    LOG(ERROR) << "player: the media has no audio and no video.";
    return;
  }
  // 0 is no surface, and video has to be shown on one.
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

  // The stream infos point to `audio_info` and `video_info`: Starboard
  // copies what it needs when it makes the player.
  SbPlayerCreationParam param = {};
  param.drm_system = sb_drm_system;
  ToSbMediaAudioStreamInfo(audio_info, &param.audio_stream_info);
  ToSbMediaVideoStreamInfo(video_info, &param.video_stream_info);
  param.output_mode = static_cast<SbPlayerOutputMode>(output_mode);
  SetExperimentalFeaturesForCurrentThread(experimental_features);
  // What the guest gave is read by now: the strings and the arrays of the
  // stream infos, and the keys of the features. If one of them is not inside
  // the guest's memory, that read has reported a fault: the instance is dead,
  // `env` is null, and Starboard is not asked for a player. The caller then
  // does not give the object to the env, which it could not reach.
  if (!env) {
    LOG(ERROR) << "player: the instance is dead.";
    return;
  }
  // No window, and no graphics context provider: only decode-to-texture
  // needs one. Starboard can call back before this returns: a callback only
  // posts a task, which runs after the constructor.
  sb_player_ = sb_player_interface_->Create(
      kSbWindowInvalid, &param, &Player::OnSbDeallocateSample,
      &Player::OnSbDecoderStatus, &Player::OnSbPlayerStatus,
      &Player::OnSbPlayerError, this, nullptr);
  if (!SbPlayerIsValid(sb_player_)) {
    LOG(ERROR) << "player: the platform can't make the player.";
    return;
  }
  // The player has a stream for a stream info that has a codec, and that
  // stream info is the first that the stream has. Starboard is asked once
  // how many samples it takes in a write: the number stays the same.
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
  // The player is made, and can be called by the registry from here on. A
  // web player that came first says where the video is, and learns that it
  // has a host player.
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
    // The thread of the web player, with the lock of the registry held:
    // nothing of the player is used here but what a thread of Starboard
    // uses too.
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
  if (!is_valid()) {
    return;
  }
  WasmPlayerState state;
  state.has_audio = audio_stream_.has_value();
  state.has_video = video_stream_.has_value();
  state.video_width = video_width_;
  state.video_height = video_height_;
  state.playing = has_presented_ && playback_rate_ > 0.0;
  state.audible = state.has_audio && volume_ > 0.0;
  UpdateHostPlayerState(state);
}

void Player::DestroySbPlayer() {
  // The registry calls the player no more, and the web player learns that
  // this host player is gone. It comes first: the registry can call the
  // player on another thread until it has returned.
  Unregister();
  // Not is_valid(): a player that has had an error has its SbPlayer still.
  if (SbPlayerIsValid(sb_player_)) {
    // No callback of Starboard comes after this, as SbPlayerBridge has it.
    // The tasks that they have posted do nothing: the player is not valid.
    sb_player_interface_->Destroy(sb_player_);
    sb_player_ = kSbPlayerInvalid;
  }
  // The player has no stream any more. Each lets go of its samples, also of
  // those that Starboard had: it has done with them.
  audio_stream_.reset();
  video_stream_.reset();
}

void Player::WritePendingSamples() {
  // Starboard asks when it can take more, for audio as for video: the player
  // does not hold audio back, which starboard/player.h allows. The guest is
  // not asked: the samples wait in the streams, or come with its next write.
  // If no sample waits, and the stream has not ended, Starboard waits.
  if (is_valid() && audio_stream_ && audio_needs_data_) {
    // The stream keeps the samples until Starboard gives them back:
    // HandleDeallocateSample(). Starboard copies the infos in the write.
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
  // What was written is of the old position. The samples that Starboard has
  // stay until it gives them back.
  if (audio_stream_) {
    audio_stream_->Reset();
  }
  if (video_stream_) {
    video_stream_->Reset();
  }
  audio_needs_data_ = false;
  video_needs_data_ = false;
  // No media has a position before 0.
  seek_to_timestamp = std::max<int64_t>(seek_to_timestamp, 0);
  ticket_ = ticket_ == std::numeric_limits<int>::max() ? 1 : ticket_ + 1;
  sb_player_interface_->Seek(sb_player_, base::Microseconds(seek_to_timestamp),
                             ticket_);
  // Starboard asks for samples with the new ticket: HandleDecoderStatus().
}

void Player::UpdateAudioStreamInfo(
    const guest::CobaltMediaAudioStreamInfo& stream_info) {
  // A stream that the player was made with stays, and no stream comes later:
  // the new stream info has a codec, and the player has the stream. A player
  // that is destroyed has no stream. The platform is not asked whether it
  // allows the change: the guest asks, with can_change_type() of media.widl.
  AudioStreamInfo info(stream_info);
  if (!audio_stream_ || info.codec == kSbMediaAudioCodecNone) {
    LOG(ERROR) << "player: the player can't take the audio stream info: it "
                  "keeps the one that it has.";
    return;
  }
  audio_stream_->UpdateStreamInfo(std::move(info));
}

// As UpdateAudioStreamInfo().
void Player::UpdateVideoStreamInfo(
    const guest::CobaltMediaVideoStreamInfo& stream_info) {
  VideoStreamInfo info(stream_info);
  if (!video_stream_ || info.codec == kSbMediaVideoCodecNone) {
    LOG(ERROR) << "player: the player can't take the video stream info: it "
                  "keeps the one that it has.";
    return;
  }
  // The web player is told the new size now, though the samples that were
  // written before are still to be played.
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
  // A sample that can't be written is an error of the player: it takes no
  // more, and gives Starboard nothing more, also not the samples before that
  // one.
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
    // Starboard takes at most one DRM info.
    if (sample.drm_info.size() > 1) {
      ReportError("an audio sample has more than one DRM info.");
      return;
    }
    auto written = std::make_unique<AudioSampleInfo>(sample, std::move(buffer));
    if (!SetDrmInfo(sample.drm_info.get(), written.get())) {
      ReportError("the DRM info of an audio sample is not valid.");
      return;
    }
    audio_stream_->AddSample(std::move(written));
  }
  // If Starboard waits for samples, it gets them now.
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
  // As in WriteAudioSamples(): a sample that can't be written is an error of
  // the player.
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
    // Starboard takes at most one DRM info.
    if (sample.drm_info.size() > 1) {
      ReportError("a video sample has more than one DRM info.");
      return;
    }
    // It takes at most one side data, of the one type that there is.
    const base::span<const guest::CobaltPlayerSampleSideData> side_data =
        sample.side_data.get();
    if (side_data.size() > 1 ||
        (!side_data.empty() &&
         side_data[0].side_data_type !=
             COBALT_PLAYER_SAMPLE_SIDE_DATA_TYPE_MATROSKA_BLOCK_ADDITIONAL)) {
      ReportError("the side data of a video sample is not valid.");
      return;
    }
    auto written = std::make_unique<VideoSampleInfo>(sample, std::move(buffer));
    if (!SetDrmInfo(sample.drm_info.get(), written.get())) {
      ReportError("the DRM info of a video sample is not valid.");
      return;
    }
    video_stream_->AddSample(std::move(written));
  }
  // If Starboard waits for samples, it gets them now.
  WritePendingSamples();
}

void Player::WriteEndOfStream(CobaltMediaType media_type) {
  if (!is_valid()) {
    return;
  }
  // Nothing for a number that is not a media type, and for a stream that
  // the player has not.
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
  // The web player places the player once it has said where the video is.
  if (!is_valid() || is_placed_by_web_player_ || width < 0 || height < 0) {
    return;
  }
  sb_player_interface_->SetBounds(sb_player_, z_index, x, y, width, height);
}

bool Player::SetPlaybackRate(double playback_rate) {
  constexpr double kMinPlaybackRate = 0.0;
  constexpr double kMaxPlaybackRate = 16.0;
  if (!is_valid()) {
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
  if (!is_valid()) {
    return;
  }
  volume_ = std::clamp(volume, kMinVolume, kMaxVolume);
  sb_player_interface_->SetVolume(sb_player_, volume_);
  PublishPlayerState();
}

void Player::GetInfo(CobaltPlayerInfo* info) {
  // An info of zeros if the SbPlayer is destroyed, or has had an error.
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
  // The one state is "needs data".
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
  // The player plays nothing more, from now. `message` is gone when this
  // returns: the task has a copy.
  Player* self = static_cast<Player*>(context);
  self->has_error_ = true;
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
  // A ticket that is not that of the last seek is of an earlier seek.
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
  // Starboard has done with a sample. It does not say of which media type:
  // the stream that gave it the sample has it.
  if (audio_stream_ && audio_stream_->DeallocateSample(sample_buffer)) {
    return;
  }
  if (video_stream_) {
    video_stream_->DeallocateSample(sample_buffer);
  }
}

void Player::RunStatus(SbPlayerState state, int ticket) {
  // A ticket that is not that of the last seek is of an earlier seek. The
  // guest is told that the player is made also if it has called seek()
  // already.
  if (!is_valid() ||
      (ticket != ticket_ && state != kSbPlayerStateInitialized)) {
    return;
  }
  if (state == kSbPlayerStatePresenting && !has_presented_) {
    // The web player learns that the player plays, if its rate is above 0.
    has_presented_ = true;
    PublishPlayerState();
  } else if (state == kSbPlayerStateEndOfStream && has_presented_) {
    // The web player learns that the player plays no more. After a seek,
    // Starboard says again that the player presents.
    has_presented_ = false;
    PublishPlayerState();
  }
  status_callback_.Run(handle(), static_cast<CobaltPlayerState>(state));
}

void Player::RunError(SbPlayerError error, const std::string& message) {
  // Not is_valid(), which is false already: `has_error_` was set when the
  // task was posted. The guest is told for as long as the SbPlayer is there.
  if (!SbPlayerIsValid(sb_player_)) {
    return;
  }
  error_callback_.Run(handle(), static_cast<CobaltPlayerError>(error), message);
}

void Player::ReportError(const std::string& message) {
  LOG(ERROR) << "player: " << message;
  has_error_ = true;
  // Starboard has no error for what the player itself finds: "decode" is the
  // one that is not about the platform.
  task_runner_->PostTask(FROM_HERE,
                         base::BindOnce(&Player::RunError, weak_this_,
                                        kSbPlayerErrorDecode, message));
}

}  // namespace cobalt::wasm
