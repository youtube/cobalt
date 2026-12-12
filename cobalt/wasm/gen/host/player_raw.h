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

// Generated from player.widl. The raw ABI of the interface `player`
// (Part III): the raw function of each import and export, and the wire struct
// of each indirect struct. Do not edit.
//
// To change this file, change the IDL file and run
// cobalt/wasm/tools/regen.py.

#ifndef COBALT_WASM_GEN_HOST_PLAYER_RAW_H_
#define COBALT_WASM_GEN_HOST_PLAYER_RAW_H_

#include <stddef.h>
#include <stdint.h>

#include "cobalt/wasm/gen/host/buffer_store_host.h"
#include "cobalt/wasm/gen/host/player_host.h"
#include "cobalt/wasm/host/core/wasm_env.h"
#include "cobalt/wasm/host/core/wire.h"

namespace cobalt::wasm {

namespace wire {

struct CobaltPlayerExperimentalFeature {
  Pair key;
  alignas(8) int64_t value;
};
static_assert(sizeof(CobaltPlayerExperimentalFeature) == 16 &&
              alignof(CobaltPlayerExperimentalFeature) == 8);
static_assert(offsetof(CobaltPlayerExperimentalFeature, key) == 0);
static_assert(offsetof(CobaltPlayerExperimentalFeature, value) == 8);

struct CobaltPlayerSampleSideData {
  CobaltPlayerSampleSideDataType side_data_type;
  Pair data;
};
static_assert(sizeof(CobaltPlayerSampleSideData) == 12 &&
              alignof(CobaltPlayerSampleSideData) == 4);
static_assert(offsetof(CobaltPlayerSampleSideData, side_data_type) == 0);
static_assert(offsetof(CobaltPlayerSampleSideData, data) == 4);

struct CobaltPlayerAudioSample {
  CobaltBufferStoreBufferId buffer;
  alignas(8) int64_t timestamp;
  alignas(8) int64_t discarded_duration_from_front;
  alignas(8) int64_t discarded_duration_from_back;
  Pair drm_info;
};
static_assert(sizeof(CobaltPlayerAudioSample) == 40 &&
              alignof(CobaltPlayerAudioSample) == 8);
static_assert(offsetof(CobaltPlayerAudioSample, buffer) == 0);
static_assert(offsetof(CobaltPlayerAudioSample, timestamp) == 8);
static_assert(offsetof(CobaltPlayerAudioSample,
                       discarded_duration_from_front) == 16);
static_assert(offsetof(CobaltPlayerAudioSample, discarded_duration_from_back) ==
              24);
static_assert(offsetof(CobaltPlayerAudioSample, drm_info) == 32);

struct CobaltPlayerVideoSample {
  CobaltBufferStoreBufferId buffer;
  alignas(8) int64_t timestamp;
  bool is_key_frame;
  Pair side_data;
  Pair drm_info;
};
static_assert(sizeof(CobaltPlayerVideoSample) == 40 &&
              alignof(CobaltPlayerVideoSample) == 8);
static_assert(offsetof(CobaltPlayerVideoSample, buffer) == 0);
static_assert(offsetof(CobaltPlayerVideoSample, timestamp) == 8);
static_assert(offsetof(CobaltPlayerVideoSample, is_key_frame) == 16);
static_assert(offsetof(CobaltPlayerVideoSample, side_data) == 20);
static_assert(offsetof(CobaltPlayerVideoSample, drm_info) == 28);

}  // namespace wire

namespace raw {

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
                              uint32_t error_callback);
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
void cobalt_player_write_audio_samples(WasmEnv& env,
                                       uint32_t player,
                                       uint32_t samples,
                                       uint32_t samples_count);
void cobalt_player_write_video_samples(WasmEnv& env,
                                       uint32_t player,
                                       uint32_t samples,
                                       uint32_t samples_count);
void cobalt_player_write_end_of_stream(WasmEnv& env,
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

}  // namespace raw
}  // namespace cobalt::wasm

#endif  // COBALT_WASM_GEN_HOST_PLAYER_RAW_H_
