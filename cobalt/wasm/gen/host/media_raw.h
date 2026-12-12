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

// Generated from media.widl. The raw ABI of the interface `media` (Part III):
// the raw function of each import and export, and the wire struct of each
// indirect struct. Do not edit.
//
// To change this file, change the IDL file and run
// cobalt/wasm/tools/regen.py.

#ifndef COBALT_WASM_GEN_HOST_MEDIA_RAW_H_
#define COBALT_WASM_GEN_HOST_MEDIA_RAW_H_

#include <stddef.h>
#include <stdint.h>

#include "cobalt/wasm/gen/host/media_host.h"
#include "cobalt/wasm/host/core/wasm_env.h"
#include "cobalt/wasm/host/core/wire.h"

namespace cobalt::wasm {

namespace wire {

struct CobaltMediaVideoStreamInfo {
  CobaltMediaVideoCodec codec;
  Pair mime;
  Pair max_video_capabilities;
  int32_t frame_width;
  int32_t frame_height;
  CobaltMediaColorMetadata color_metadata;
};
static_assert(sizeof(CobaltMediaVideoStreamInfo) == 168 &&
              alignof(CobaltMediaVideoStreamInfo) == 4);
static_assert(offsetof(CobaltMediaVideoStreamInfo, codec) == 0);
static_assert(offsetof(CobaltMediaVideoStreamInfo, mime) == 4);
static_assert(offsetof(CobaltMediaVideoStreamInfo, max_video_capabilities) ==
              12);
static_assert(offsetof(CobaltMediaVideoStreamInfo, frame_width) == 20);
static_assert(offsetof(CobaltMediaVideoStreamInfo, frame_height) == 24);
static_assert(offsetof(CobaltMediaVideoStreamInfo, color_metadata) == 28);

struct CobaltMediaAudioStreamInfo {
  CobaltMediaAudioCodec codec;
  Pair mime;
  uint32_t number_of_channels;
  uint32_t samples_per_second;
  uint32_t bits_per_sample;
  Pair audio_specific_config;
};
static_assert(sizeof(CobaltMediaAudioStreamInfo) == 32 &&
              alignof(CobaltMediaAudioStreamInfo) == 4);
static_assert(offsetof(CobaltMediaAudioStreamInfo, codec) == 0);
static_assert(offsetof(CobaltMediaAudioStreamInfo, mime) == 4);
static_assert(offsetof(CobaltMediaAudioStreamInfo, number_of_channels) == 12);
static_assert(offsetof(CobaltMediaAudioStreamInfo, samples_per_second) == 16);
static_assert(offsetof(CobaltMediaAudioStreamInfo, bits_per_sample) == 20);
static_assert(offsetof(CobaltMediaAudioStreamInfo, audio_specific_config) ==
              24);

}  // namespace wire

namespace raw {

// Imports: the glue defines these.
uint32_t cobalt_media_can_play_mime_and_key_system(WasmEnv& env,
                                                   uint32_t mime,
                                                   uint32_t mime_len,
                                                   uint32_t key_system,
                                                   uint32_t key_system_len);
uint32_t cobalt_media_can_change_type(WasmEnv& env,
                                      uint32_t current_mime,
                                      uint32_t current_mime_len,
                                      uint32_t new_mime,
                                      uint32_t new_mime_len);
uint32_t cobalt_media_get_audio_output_count(WasmEnv& env);
uint32_t cobalt_media_get_audio_configuration(WasmEnv& env,
                                              uint32_t output_index,
                                              uint32_t configuration);
uint32_t cobalt_media_get_buffer_allocation_unit(WasmEnv& env);
uint32_t cobalt_media_get_audio_buffer_budget(WasmEnv& env);
uint64_t cobalt_media_get_buffer_garbage_collection_duration_threshold(
    WasmEnv& env);
uint32_t cobalt_media_get_initial_buffer_capacity(WasmEnv& env);
uint32_t cobalt_media_is_buffer_pool_allocate_on_demand(WasmEnv& env);
uint32_t cobalt_media_get_video_buffer_budget(WasmEnv& env,
                                              uint32_t codec,
                                              uint32_t resolution_width,
                                              uint32_t resolution_height,
                                              uint32_t bits_per_pixel);

}  // namespace raw
}  // namespace cobalt::wasm

#endif  // COBALT_WASM_GEN_HOST_MEDIA_RAW_H_
