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

// Stubs of the imports of the interface `player` (idl/player.widl), for a
// build that has no Starboard media: `use_starboard_media` is false. With
// Starboard media, host/media/player_host.cc has the host code of the
// interface, and this file is not built. Each stub logs once that it is not
// implemented. No player is made: create() gives the handle 0, and no
// callback ever runs.

#include <stdint.h>

#include "base/containers/span.h"
#include "base/notimplemented.h"
#include "cobalt/wasm/gen/host/media_host.h"
#include "cobalt/wasm/gen/host/player_host.h"
#include "cobalt/wasm/gen/host/runtime_host.h"
#include "cobalt/wasm/host/core/wasm_env.h"

namespace cobalt::wasm {

// The callbacks are dropped. COBALT_RUNTIME_INVALID_HANDLE is not the handle
// of a player: the platform can't make this one.
CobaltRuntimeHandle cobalt_player_create(
    const WasmEnvPtr& env,
    CobaltRuntimeHandle buffer_store,
    CobaltRuntimeHandle drm_system,
    uint32_t video_surface_id,
    const guest::CobaltMediaAudioStreamInfo& audio_stream_info,
    const guest::CobaltMediaVideoStreamInfo& video_stream_info,
    CobaltPlayerOutputMode output_mode,
    base::span<const guest::CobaltPlayerExperimentalFeature>
        experimental_features,
    CobaltPlayerDecoderStatusCallback decoder_status_callback,
    CobaltPlayerStatusCallback status_callback,
    CobaltPlayerErrorCallback error_callback) {
  NOTIMPLEMENTED_LOG_ONCE();
  return COBALT_RUNTIME_INVALID_HANDLE;
}

CobaltPlayerOutputMode cobalt_player_get_preferred_output_mode(
    const WasmEnvPtr& env,
    CobaltRuntimeHandle drm_system,
    const guest::CobaltMediaAudioStreamInfo& audio_stream_info,
    const guest::CobaltMediaVideoStreamInfo& video_stream_info,
    CobaltPlayerOutputMode output_mode) {
  NOTIMPLEMENTED_LOG_ONCE();
  return COBALT_PLAYER_OUTPUT_MODE_INVALID;
}

void cobalt_player_destroy(const WasmEnvPtr& env, CobaltRuntimeHandle player) {
  NOTIMPLEMENTED_LOG_ONCE();
}

void cobalt_player_seek(const WasmEnvPtr& env,
                        CobaltRuntimeHandle player,
                        int64_t seek_to_timestamp) {
  NOTIMPLEMENTED_LOG_ONCE();
}

void cobalt_player_update_audio_stream_info(
    const WasmEnvPtr& env,
    CobaltRuntimeHandle player,
    const guest::CobaltMediaAudioStreamInfo& stream_info) {
  NOTIMPLEMENTED_LOG_ONCE();
}

void cobalt_player_update_video_stream_info(
    const WasmEnvPtr& env,
    CobaltRuntimeHandle player,
    const guest::CobaltMediaVideoStreamInfo& stream_info) {
  NOTIMPLEMENTED_LOG_ONCE();
}

// Nothing is written.
void cobalt_player_write_audio_samples(
    const WasmEnvPtr& env,
    CobaltRuntimeHandle player,
    base::span<const guest::CobaltPlayerAudioSample> samples) {
  NOTIMPLEMENTED_LOG_ONCE();
}

// Nothing is written.
void cobalt_player_write_video_samples(
    const WasmEnvPtr& env,
    CobaltRuntimeHandle player,
    base::span<const guest::CobaltPlayerVideoSample> samples) {
  NOTIMPLEMENTED_LOG_ONCE();
}

void cobalt_player_write_end_of_stream(const WasmEnvPtr& env,
                                       CobaltRuntimeHandle player,
                                       CobaltMediaType media_type) {
  NOTIMPLEMENTED_LOG_ONCE();
}

void cobalt_player_set_bounds(const WasmEnvPtr& env,
                              CobaltRuntimeHandle player,
                              int32_t z_index,
                              int32_t x,
                              int32_t y,
                              int32_t width,
                              int32_t height) {
  NOTIMPLEMENTED_LOG_ONCE();
}

bool cobalt_player_set_playback_rate(const WasmEnvPtr& env,
                                     CobaltRuntimeHandle player,
                                     double playback_rate) {
  NOTIMPLEMENTED_LOG_ONCE();
  return false;
}

void cobalt_player_set_volume(const WasmEnvPtr& env,
                              CobaltRuntimeHandle player,
                              double volume) {
  NOTIMPLEMENTED_LOG_ONCE();
}

// `info` is left as it is.
void cobalt_player_get_info(const WasmEnvPtr& env,
                            CobaltRuntimeHandle player,
                            CobaltPlayerInfo* info) {
  NOTIMPLEMENTED_LOG_ONCE();
}

}  // namespace cobalt::wasm
