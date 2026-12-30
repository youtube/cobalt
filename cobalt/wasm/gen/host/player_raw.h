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

// Generated from player.widl. The raw ABI of the interface `player`: the raw
// function of each import and export. Do not edit.
//
// To change this file, change the IDL file and run
// cobalt/wasm/tools/regen.py.

#ifndef COBALT_WASM_GEN_HOST_PLAYER_RAW_H_
#define COBALT_WASM_GEN_HOST_PLAYER_RAW_H_

#include <stdint.h>

#include "cobalt/wasm/host/core/wasm_env.h"

namespace cobalt::wasm::raw {

// Imports: the glue defines these.
uint32_t cobalt_player_create(WasmEnv& env,
                              uint32_t buffer_store,
                              uint32_t drm_system,
                              uint32_t video_surface_id,
                              uint32_t audio_stream_info,
                              uint32_t video_stream_info,
                              uint32_t output_mode,
                              uint32_t experimental_features,
                              uint32_t experimental_features_count,
                              uint32_t decoder_status_callback,
                              uint32_t status_callback,
                              uint32_t error_callback,
                              uint32_t error_message);
uint32_t cobalt_player_get_preferred_output_mode(WasmEnv& env,
                                                 uint32_t drm_system,
                                                 uint32_t audio_stream_info,
                                                 uint32_t video_stream_info,
                                                 uint32_t output_mode);
void cobalt_player_destroy(WasmEnv& env, uint32_t player);
void cobalt_player_seek(WasmEnv& env,
                        uint32_t player,
                        uint64_t seek_to_timestamp);
void cobalt_player_update_audio_stream_info(WasmEnv& env,
                                            uint32_t player,
                                            uint32_t stream_info);
void cobalt_player_update_video_stream_info(WasmEnv& env,
                                            uint32_t player,
                                            uint32_t stream_info);
uint32_t cobalt_player_write_audio_samples(WasmEnv& env,
                                           uint32_t player,
                                           uint32_t samples,
                                           uint32_t samples_count);
uint32_t cobalt_player_write_video_samples(WasmEnv& env,
                                           uint32_t player,
                                           uint32_t samples,
                                           uint32_t samples_count);
uint32_t cobalt_player_write_end_of_stream(WasmEnv& env,
                                           uint32_t player,
                                           uint32_t media_type);
uint32_t cobalt_player_get_maximum_number_of_samples_per_write(
    WasmEnv& env,
    uint32_t player,
    uint32_t media_type);
void cobalt_player_set_bounds(WasmEnv& env,
                              uint32_t player,
                              uint32_t z_index,
                              uint32_t x,
                              uint32_t y,
                              uint32_t width,
                              uint32_t height);
uint32_t cobalt_player_set_playback_rate(WasmEnv& env,
                                         uint32_t player,
                                         double playback_rate);
void cobalt_player_set_volume(WasmEnv& env, uint32_t player, double volume);
void cobalt_player_get_info(WasmEnv& env, uint32_t player, uint32_t info);

}  // namespace cobalt::wasm::raw

#endif  // COBALT_WASM_GEN_HOST_PLAYER_RAW_H_
