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
// the raw function of each import and export. Do not edit.
//
// To change this file, change the IDL file and run
// cobalt/wasm/tools/regen.py.

#ifndef COBALT_WASM_GEN_HOST_MEDIA_RAW_H_
#define COBALT_WASM_GEN_HOST_MEDIA_RAW_H_

#include <stdint.h>

#include "cobalt/wasm/host/core/wasm_env.h"

namespace cobalt::wasm::raw {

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

}  // namespace cobalt::wasm::raw

#endif  // COBALT_WASM_GEN_HOST_MEDIA_RAW_H_
