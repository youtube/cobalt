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

// Host implementations of the `player` interface. A handle that names no
// player is a fault, except in destroy().

#include "cobalt/wasm/gen/host/player_host.h"

#include <stdint.h>

#include <memory>
#include <utility>

#include "base/containers/span.h"
#include "base/logging.h"
#include "base/memory/weak_ptr.h"
#include "base/strings/stringprintf.h"
#include "cobalt/wasm/gen/host/media_host.h"
#include "cobalt/wasm/gen/host/runtime_host.h"
#include "cobalt/wasm/host/common/error_message.h"
#include "cobalt/wasm/host/core/wasm_env.h"
#include "cobalt/wasm/host/media/buffer_store.h"
#include "cobalt/wasm/host/media/drm_system.h"
#include "cobalt/wasm/host/media/player.h"
#include "starboard/drm.h"

namespace cobalt::wasm {

namespace {

// Faults and returns nullptr if `player_handle` names no player. `env` is null
// after the fault.
Player* GetPlayer(const WasmEnvPtr& env, CobaltRuntimeHandle player_handle) {
  auto* player =
      static_cast<Player*>(env->GetResource(player_handle, Player::kType));
  if (!player) {
    env->Fault(
        base::StringPrintf("%u is not the handle of a player", player_handle));
  }
  return player;
}

}  // namespace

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
    CobaltPlayerErrorCallback error_callback,
    CobaltRuntimeErrorMessage* error_message) {
  base::WeakPtr<BufferStore> store =
      BufferStore::GetBufferStore(*env, store_handle);
  if (!store) {
    WriteErrorMessage(
        base::StringPrintf("Invalid buffer_store handle: %u", store_handle),
        error_message);
    return COBALT_RUNTIME_INVALID_HANDLE;
  }
  // COBALT_RUNTIME_INVALID_HANDLE means clear playback; any other handle must
  // resolve to a valid DrmSystem.
  SbDrmSystem sb_drm_system = kSbDrmSystemInvalid;
  if (drm_system_handle != COBALT_RUNTIME_INVALID_HANDLE) {
    sb_drm_system = DrmSystem::GetSbDrmSystem(*env, drm_system_handle);
    if (!SbDrmSystemIsValid(sb_drm_system)) {
      WriteErrorMessage(base::StringPrintf("Invalid drm_system handle: %u",
                                           drm_system_handle),
                        error_message);
      return COBALT_RUNTIME_INVALID_HANDLE;
    }
  }
  if (output_mode != COBALT_PLAYER_OUTPUT_MODE_PUNCH_OUT) {
    WriteErrorMessage(
        base::StringPrintf(
            "Unsupported output_mode: %u (only PUNCH_OUT is supported)",
            static_cast<uint32_t>(output_mode)),
        error_message);
    return COBALT_RUNTIME_INVALID_HANDLE;
  }
  auto player = std::make_unique<Player>(
      env, std::move(store), sb_drm_system, video_surface_id, audio_stream_info,
      video_stream_info, output_mode, experimental_features,
      std::move(decoder_status_callback), std::move(status_callback),
      std::move(error_callback), error_message);
  if (!player->is_valid()) {
    // The constructor wrote why. If the platform made the player and the
    // player reported an error at once, there is no reason to write:
    // `error_message` stays as the guest passed it.
    return COBALT_RUNTIME_INVALID_HANDLE;
  }
  // Safe: Player::is_valid() guarantees `env` did not fault during creation.
  const CobaltRuntimeHandle player_handle = env->AddResource(std::move(player));
  // The SbPlayer uses the SbDrmSystem until the player is destroyed. `env` is
  // null if AddResource() faulted, so check the handle first.
  if (player_handle != COBALT_RUNTIME_INVALID_HANDLE &&
      drm_system_handle != COBALT_RUNTIME_INVALID_HANDLE) {
    env->AddResourceDependency(player_handle, drm_system_handle);
  }
  return player_handle;
}

CobaltPlayerOutputMode cobalt_player_get_preferred_output_mode(
    const WasmEnvPtr& env,
    CobaltRuntimeHandle drm_system_handle,
    const guest::CobaltMediaAudioStreamInfo& audio_stream_info,
    const guest::CobaltMediaVideoStreamInfo& video_stream_info,
    CobaltPlayerOutputMode output_mode) {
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

CobaltPlayerWriteResult cobalt_player_write_audio_samples(
    const WasmEnvPtr& env,
    CobaltRuntimeHandle player_handle,
    base::span<const guest::CobaltPlayerAudioSample> samples) {
  Player* player = GetPlayer(env, player_handle);
  return player ? player->WriteAudioSamples(samples)
                : COBALT_PLAYER_WRITE_RESULT_PLAYER_ERROR;
}

CobaltPlayerWriteResult cobalt_player_write_video_samples(
    const WasmEnvPtr& env,
    CobaltRuntimeHandle player_handle,
    base::span<const guest::CobaltPlayerVideoSample> samples) {
  Player* player = GetPlayer(env, player_handle);
  return player ? player->WriteVideoSamples(samples)
                : COBALT_PLAYER_WRITE_RESULT_PLAYER_ERROR;
}

CobaltPlayerWriteResult cobalt_player_write_end_of_stream(
    const WasmEnvPtr& env,
    CobaltRuntimeHandle player_handle,
    CobaltMediaType media_type) {
  Player* player = GetPlayer(env, player_handle);
  return player ? player->WriteEndOfStream(media_type)
                : COBALT_PLAYER_WRITE_RESULT_PLAYER_ERROR;
}

uint32_t cobalt_player_get_maximum_number_of_samples_per_write(
    const WasmEnvPtr& env,
    CobaltRuntimeHandle player_handle,
    CobaltMediaType media_type) {
  Player* player = GetPlayer(env, player_handle);
  return player ? player->GetMaximumNumberOfSamplesPerWrite(media_type) : 0;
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

void cobalt_player_get_info(const WasmEnvPtr& env,
                            CobaltRuntimeHandle player_handle,
                            CobaltPlayerInfo* info) {
  Player* player = GetPlayer(env, player_handle);
  if (player) {
    player->GetInfo(info);
  }
}

}  // namespace cobalt::wasm
