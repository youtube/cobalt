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

// The host code of the interface `player` (idl/player.widl): the functions
// of its imports, which gen/host/player_host.h declares. Each finds the
// Player of the guest's handle, and calls the function of the same name on
// it: the calls of Starboard are in player.cc.

#include "cobalt/wasm/gen/host/player_host.h"

#include <stdint.h>

#include <memory>
#include <utility>

#include "base/containers/span.h"
#include "base/logging.h"
#include "base/memory/weak_ptr.h"
#include "cobalt/wasm/gen/host/media_host.h"
#include "cobalt/wasm/gen/host/runtime_host.h"
#include "cobalt/wasm/host/core/wasm_env.h"
#include "cobalt/wasm/host/media/buffer_store.h"
#include "cobalt/wasm/host/media/drm_system.h"
#include "cobalt/wasm/host/media/player.h"
#include "starboard/drm.h"

namespace cobalt::wasm {

namespace {

// The player with `player_handle`, or null: the guest can give any number.
// An import with a handle that is not one of a player does nothing.
Player* GetPlayer(const WasmEnvPtr& env, CobaltRuntimeHandle player_handle) {
  auto* player =
      static_cast<Player*>(env->GetResource(player_handle, Player::kType));
  LOG_IF(ERROR, !player) << "player: " << player_handle
                         << " is not the handle of a player.";
  return player;
}

}  // namespace

// The env owns the player. 0 if a handle is not what it has to be, if the
// platform can't make the player, or if the constructor of the player found
// that what the guest gave is not in its memory, which is a fault: the object
// is destroyed here.
CobaltRuntimeHandle cobalt_player_create(
    const WasmEnvPtr& env,
    CobaltRuntimeHandle store_handle,
    CobaltRuntimeHandle drm_system_handle,
    uint32_t video_surface_id,
    const guest::CobaltMediaAudioStreamInfo& audio_stream_info,
    const guest::CobaltMediaVideoStreamInfo& video_stream_info,
    CobaltPlayerOutputMode output_mode,
    base::span<const guest::CobaltPlayerExperimentalFeature>
        experimental_features,
    CobaltPlayerDecoderStatusCallback decoder_status_callback,
    CobaltPlayerStatusCallback status_callback,
    CobaltPlayerErrorCallback error_callback) {
  base::WeakPtr<BufferStore> store =
      BufferStore::GetBufferStore(*env, store_handle);
  if (!store) {
    return COBALT_RUNTIME_INVALID_HANDLE;
  }
  // 0 is no DRM system. Another handle has to be one of a DRM system.
  SbDrmSystem sb_drm_system = kSbDrmSystemInvalid;
  if (drm_system_handle != COBALT_RUNTIME_INVALID_HANDLE) {
    sb_drm_system = DrmSystem::GetSbDrmSystem(*env, drm_system_handle);
    if (!SbDrmSystemIsValid(sb_drm_system)) {
      LOG(ERROR) << "player: " << drm_system_handle
                 << " is not the handle of a DRM system.";
      return COBALT_RUNTIME_INVALID_HANDLE;
    }
  }
  if (output_mode != COBALT_PLAYER_OUTPUT_MODE_PUNCH_OUT) {
    LOG(ERROR) << "player: only the output mode PUNCH_OUT is supported.";
    return COBALT_RUNTIME_INVALID_HANDLE;
  }
  auto player = std::make_unique<Player>(
      env, std::move(store), sb_drm_system, video_surface_id, audio_stream_info,
      video_stream_info, output_mode, experimental_features,
      std::move(decoder_status_callback), std::move(status_callback),
      std::move(error_callback));
  if (!player->is_valid()) {
    return COBALT_RUNTIME_INVALID_HANDLE;
  }
  // `env` is not null here: a player is valid only if the instance was alive
  // after the last read of the guest's data.
  return env->AddResource(std::move(player));
}

// INVALID if `drm_system_handle` is not 0 and not the handle of a DRM system,
// or if the stream infos are not those of a playback.
CobaltPlayerOutputMode cobalt_player_get_preferred_output_mode(
    const WasmEnvPtr& env,
    CobaltRuntimeHandle drm_system_handle,
    const guest::CobaltMediaAudioStreamInfo& audio_stream_info,
    const guest::CobaltMediaVideoStreamInfo& video_stream_info,
    CobaltPlayerOutputMode output_mode) {
  // 0 is no DRM system. Another handle has to be one of a DRM system.
  SbDrmSystem sb_drm_system = kSbDrmSystemInvalid;
  if (drm_system_handle != COBALT_RUNTIME_INVALID_HANDLE) {
    sb_drm_system = DrmSystem::GetSbDrmSystem(*env, drm_system_handle);
    if (!SbDrmSystemIsValid(sb_drm_system)) {
      LOG(ERROR) << "player: " << drm_system_handle
                 << " is not the handle of a DRM system.";
      return COBALT_PLAYER_OUTPUT_MODE_INVALID;
    }
  }
  return Player::GetPreferredOutputMode(sb_drm_system, audio_stream_info,
                                        video_stream_info, output_mode);
}

// Does nothing if `player_handle` is not the handle of a player.
void cobalt_player_destroy(const WasmEnvPtr& env,
                           CobaltRuntimeHandle player_handle) {
  env->RemoveResource(player_handle, Player::kType);
}

void cobalt_player_seek(const WasmEnvPtr& env,
                        CobaltRuntimeHandle player_handle,
                        int64_t seek_to_timestamp) {
  Player* player = GetPlayer(env, player_handle);
  if (player) {
    player->Seek(seek_to_timestamp);
  }
}

void cobalt_player_update_audio_stream_info(
    const WasmEnvPtr& env,
    CobaltRuntimeHandle player_handle,
    const guest::CobaltMediaAudioStreamInfo& stream_info) {
  Player* player = GetPlayer(env, player_handle);
  if (player) {
    player->UpdateAudioStreamInfo(stream_info);
  }
}

void cobalt_player_update_video_stream_info(
    const WasmEnvPtr& env,
    CobaltRuntimeHandle player_handle,
    const guest::CobaltMediaVideoStreamInfo& stream_info) {
  Player* player = GetPlayer(env, player_handle);
  if (player) {
    player->UpdateVideoStreamInfo(stream_info);
  }
}

void cobalt_player_write_audio_samples(
    const WasmEnvPtr& env,
    CobaltRuntimeHandle player_handle,
    base::span<const guest::CobaltPlayerAudioSample> samples) {
  Player* player = GetPlayer(env, player_handle);
  if (player) {
    player->WriteAudioSamples(samples);
  }
}

void cobalt_player_write_video_samples(
    const WasmEnvPtr& env,
    CobaltRuntimeHandle player_handle,
    base::span<const guest::CobaltPlayerVideoSample> samples) {
  Player* player = GetPlayer(env, player_handle);
  if (player) {
    player->WriteVideoSamples(samples);
  }
}

void cobalt_player_write_end_of_stream(const WasmEnvPtr& env,
                                       CobaltRuntimeHandle player_handle,
                                       CobaltMediaType media_type) {
  Player* player = GetPlayer(env, player_handle);
  if (player) {
    player->WriteEndOfStream(media_type);
  }
}

void cobalt_player_set_bounds(const WasmEnvPtr& env,
                              CobaltRuntimeHandle player_handle,
                              int32_t z_index,
                              int32_t x,
                              int32_t y,
                              int32_t width,
                              int32_t height) {
  Player* player = GetPlayer(env, player_handle);
  if (player) {
    player->SetBounds(z_index, x, y, width, height);
  }
}

bool cobalt_player_set_playback_rate(const WasmEnvPtr& env,
                                     CobaltRuntimeHandle player_handle,
                                     double playback_rate) {
  Player* player = GetPlayer(env, player_handle);
  return player && player->SetPlaybackRate(playback_rate);
}

void cobalt_player_set_volume(const WasmEnvPtr& env,
                              CobaltRuntimeHandle player_handle,
                              double volume) {
  Player* player = GetPlayer(env, player_handle);
  if (player) {
    player->SetVolume(volume);
  }
}

// `info` is left as it is if `player_handle` is not the handle of a player.
void cobalt_player_get_info(const WasmEnvPtr& env,
                            CobaltRuntimeHandle player_handle,
                            CobaltPlayerInfo* info) {
  Player* player = GetPlayer(env, player_handle);
  if (player) {
    player->GetInfo(info);
  }
}

}  // namespace cobalt::wasm
