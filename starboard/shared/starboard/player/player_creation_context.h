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

#ifndef STARBOARD_SHARED_STARBOARD_PLAYER_PLAYER_CREATION_CONTEXT_H_
#define STARBOARD_SHARED_STARBOARD_PLAYER_PLAYER_CREATION_CONTEXT_H_

#include <string>
#include <utility>

#include "starboard/decode_target.h"
#include "starboard/drm.h"
#include "starboard/player.h"
#include "starboard/shared/internal_only.h"
#include "starboard/shared/starboard/experimental_features.h"
#include "starboard/shared/starboard/media/media_util.h"

namespace starboard {

// Optional per-player platform settings captured once at SbPlayerCreate().
struct PlayerPlatformOptions {
  int max_video_input_size = 0;
  std::string max_video_resolution;
  void* surface_view = nullptr;
  ExperimentalFeatures experimental_features;
};

// Immutable snapshot of all inputs required to construct a
// PlayerWorker::Handler and its underlying PlayerComponents.
struct PlayerCreationContext {
  AudioStreamInfo audio_stream_info;
  VideoStreamInfo video_stream_info;
  SbDrmSystem drm_system = kSbDrmSystemInvalid;
  SbPlayerOutputMode output_mode = kSbPlayerOutputModeInvalid;
  SbDecodeTargetGraphicsContextProvider*
      decode_target_graphics_context_provider = nullptr;
  PlayerPlatformOptions platform_options;

  static PlayerCreationContext FromCreationParam(
      const SbPlayerCreationParam* creation_param,
      SbDecodeTargetGraphicsContextProvider* provider,
      PlayerPlatformOptions platform_options = {}) {
    PlayerCreationContext context;
    context.audio_stream_info =
        AudioStreamInfo(creation_param->audio_stream_info);
    context.video_stream_info =
        VideoStreamInfo(creation_param->video_stream_info);
    context.drm_system = creation_param->drm_system;
    context.output_mode = creation_param->output_mode;
    context.decode_target_graphics_context_provider = provider;
    context.platform_options = std::move(platform_options);
    return context;
  }
};

}  // namespace starboard

#endif  // STARBOARD_SHARED_STARBOARD_PLAYER_PLAYER_CREATION_CONTEXT_H_
