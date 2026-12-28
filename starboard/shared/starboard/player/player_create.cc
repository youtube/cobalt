// Copyright 2016 The Cobalt Authors. All Rights Reserved.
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

// clang-format off
#include "starboard/player.h"
// clang-format on

#include <memory>
#include <string>
#include <utility>

#include "starboard/common/log.h"
#include "starboard/common/media.h"
#include "starboard/common/string.h"
#include "starboard/configuration.h"
#include "starboard/decode_target.h"
#include "starboard/player.h"
#include "starboard/shared/media_session/playback_state.h"
#include "starboard/shared/starboard/media/media_support_internal.h"
#include "starboard/shared/starboard/player/filter/filter_based_player_worker_handler.h"
#include "starboard/shared/starboard/player/player_creation_context.h"
#include "starboard/shared/starboard/player/player_internal.h"
#include "starboard/shared/starboard/player/player_worker.h"

using ::starboard::MimeType;
using ::starboard::VideoSupportQueryParams;

SbPlayer SbPlayerCreate(SbWindow /*window*/,
                        const SbPlayerCreationParam* creation_param,
                        SbPlayerDeallocateSampleFunc sample_deallocate_func,
                        SbPlayerDecoderStatusFunc decoder_status_func,
                        SbPlayerStatusFunc player_status_func,
                        SbPlayerErrorFunc player_error_func,
                        void* context,
                        SbDecodeTargetGraphicsContextProvider* provider) {
  if (!player_error_func) {
    SB_LOG(ERROR) << "|player_error_func| cannot be null.";
    return kSbPlayerInvalid;
  }

  if (!creation_param) {
    SB_LOG(ERROR) << "CreationParam cannot be null.";
    player_error_func(kSbPlayerInvalid, context, kSbPlayerErrorDecode,
                      "CreationParam cannot be null");
    return kSbPlayerInvalid;
  }

  const SbMediaAudioStreamInfo& audio_stream_info =
      creation_param->audio_stream_info;
  const SbMediaVideoStreamInfo& video_stream_info =
      creation_param->video_stream_info;

  bool has_audio = audio_stream_info.codec != kSbMediaAudioCodecNone;
  bool has_video = video_stream_info.codec != kSbMediaVideoCodecNone;

  const char* audio_mime = has_audio ? audio_stream_info.mime : "";
  const char* video_mime = has_video ? video_stream_info.mime : "";
  const char* max_video_capabilities =
      has_video ? video_stream_info.max_video_capabilities : "";

  if (!audio_mime) {
    SB_LOG(ERROR) << "creation_param->audio_stream_info.mime cannot be null.";
    player_error_func(kSbPlayerInvalid, context, kSbPlayerErrorDecode,
                      "creation_param->audio_stream_info.mime cannot be null");
    return kSbPlayerInvalid;
  }
  if (!video_mime) {
    SB_LOG(ERROR) << "creation_param->video_stream_info.mime cannot be null.";
    player_error_func(kSbPlayerInvalid, context, kSbPlayerErrorDecode,
                      "creation_param->video_stream_info.mime cannot be null");
    return kSbPlayerInvalid;
  }
  if (!max_video_capabilities) {
    SB_LOG(ERROR) << "creation_param->video_stream_info.max_video_capabilities"
                  << " cannot be null.";
    player_error_func(kSbPlayerInvalid, context, kSbPlayerErrorDecode,
                      "creation_param->video_stream_info.max_video_"
                      "capabilities cannot be null");
    return kSbPlayerInvalid;
  }

  SB_LOG(INFO) << "SbPlayerCreate() called with audio mime \"" << audio_mime
               << "\", video mime \"" << video_mime
               << "\", and max video capabilities \"" << max_video_capabilities
               << "\".";

  SbMediaAudioCodec audio_codec = audio_stream_info.codec;
  SbMediaVideoCodec video_codec = video_stream_info.codec;
#if SB_PLAYER_ENABLE_VIDEO_DUMPER
  SbDrmSystem drm_system = creation_param->drm_system;
#endif  // SB_PLAYER_ENABLE_VIDEO_DUMPER
  const auto output_mode = creation_param->output_mode;

  if (!sample_deallocate_func) {
    SB_LOG(ERROR) << "|sample_deallocate_func| cannot be null.";
    player_error_func(kSbPlayerInvalid, context, kSbPlayerErrorDecode,
                      "|sample_deallocate_func| cannot be null");
    return kSbPlayerInvalid;
  }

  if (!decoder_status_func) {
    SB_LOG(ERROR) << "|decoder_status_func| cannot be null.";
    player_error_func(kSbPlayerInvalid, context, kSbPlayerErrorDecode,
                      "|decoder_status_func| cannot be null");
    return kSbPlayerInvalid;
  }

  if (!player_status_func) {
    SB_LOG(ERROR) << "|player_status_func| cannot be null.";
    player_error_func(kSbPlayerInvalid, context, kSbPlayerErrorDecode,
                      "|player_status_func| cannot be null");
    return kSbPlayerInvalid;
  }

  const int64_t kDefaultBitRate = 0;
  if (audio_codec != kSbMediaAudioCodecNone) {
    auto audio_mime_type = MimeType::Create(audio_mime);
    if (strlen(audio_mime) > 0 && !audio_mime_type) {
      SB_LOG(ERROR) << "Invalid audio mime type: " << audio_mime;
      player_error_func(kSbPlayerInvalid, context, kSbPlayerErrorDecode,
                        "Invalid audio mime type.");
      return kSbPlayerInvalid;
    }
    if (!MediaIsAudioSupported(audio_codec,
                               audio_mime_type ? &*audio_mime_type : nullptr,
                               kDefaultBitRate)) {
      SB_LOG(ERROR) << "Unsupported audio codec "
                    << starboard::GetMediaAudioCodecName(audio_codec) << ".";
      player_error_func(kSbPlayerInvalid, context, kSbPlayerErrorDecode,
                        starboard::FormatString(
                            "Unsupported audio codec: %s",
                            starboard::GetMediaAudioCodecName(audio_codec))
                            .c_str());
      return kSbPlayerInvalid;
    }
  }

  if (video_codec != kSbMediaVideoCodecNone) {
    auto video_mime_type = MimeType::Create(video_mime);
    if (strlen(video_mime) > 0 && !video_mime_type) {
      SB_LOG(ERROR) << "Invalid video mime type: " << video_mime;
      player_error_func(kSbPlayerInvalid, context, kSbPlayerErrorDecode,
                        "Invalid video mime type.");
      return kSbPlayerInvalid;
    }
    // Fields that aren't set explicitly keep their default values, i.e. they
    // are unknown and shouldn't be considered.
    VideoSupportQueryParams params;
    params.codec_info.codec = video_codec;
    params.bitrate = kDefaultBitRate;
    params.decode_to_texture_required =
        output_mode == kSbPlayerOutputModeDecodeToTexture;
    if (!MediaIsVideoSupported(video_mime_type ? &*video_mime_type : nullptr,
                               params)) {
      SB_LOG(ERROR) << "Unsupported video codec "
                    << starboard::GetMediaVideoCodecName(video_codec) << ".";
      player_error_func(kSbPlayerInvalid, context, kSbPlayerErrorDecode,
                        starboard::FormatString(
                            "Unsupported video codec: %s",
                            starboard::GetMediaVideoCodecName(video_codec))
                            .c_str());
      return kSbPlayerInvalid;
    }
  }

  if (audio_codec == kSbMediaAudioCodecNone &&
      video_codec == kSbMediaVideoCodecNone) {
    SB_LOG(ERROR) << "SbPlayerCreate() requires at least one audio track or"
                  << " one video track.";
    player_error_func(kSbPlayerInvalid, context, kSbPlayerErrorDecode,
                      "SbPlayerCreate() requires at least one audio track or "
                      "one video track");
    return kSbPlayerInvalid;
  }

  std::string error_message;
  if (audio_stream_info.codec != kSbMediaAudioCodecNone &&
      audio_stream_info.number_of_channels > SbAudioSinkGetMaxChannels()) {
    error_message = starboard::FormatString(
        "Number of audio channels (%d) exceeds the maximum number of audio "
        "channels supported by this platform (%d)",
        audio_stream_info.number_of_channels, SbAudioSinkGetMaxChannels());
    SB_LOG(ERROR) << error_message << ".";
    player_error_func(kSbPlayerInvalid, context, kSbPlayerErrorDecode,
                      error_message.c_str());
    return kSbPlayerInvalid;
  }

  if (SbPlayerGetPreferredOutputMode(creation_param) != output_mode) {
    error_message = starboard::FormatString("Unsupported player output mode %d",
                                            output_mode);
    SB_LOG(ERROR) << error_message << ".";
    player_error_func(kSbPlayerInvalid, context, kSbPlayerErrorDecode,
                      error_message.c_str());
    return kSbPlayerInvalid;
  }

  starboard::UpdateActiveSessionPlatformPlaybackState(starboard::kPlaying);

  // Keep default/empty platform options on non-Android platforms so
  // ExperimentalFeatures is not newly activated outside Android.
  auto creation_context = starboard::PlayerCreationContext::FromCreationParam(
      creation_param, provider);
  std::unique_ptr<starboard::PlayerWorker::Handler> handler =
      std::make_unique<starboard::FilterBasedPlayerWorkerHandler>(
          std::move(creation_context));

  auto player = std::make_unique<starboard::SbPlayerPrivateImpl>(
      audio_codec, video_codec, sample_deallocate_func, decoder_status_func,
      player_status_func, player_error_func, context, std::move(handler));

#if SB_PLAYER_ENABLE_VIDEO_DUMPER
  starboard::VideoDmpWriter::OnPlayerCreate(
      player.get(), audio_codec, video_codec, drm_system, &audio_stream_info);
#endif  // SB_PLAYER_ENABLE_VIDEO_DUMPER

  return player.release();
}
