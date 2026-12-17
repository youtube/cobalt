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

// Generated from media.widl. The glue of the interface `media`: the code
// between the raw functions (`media_raw.h`) and the functions of host code
// (`media_host.h`). Do not edit.
//
// To change this file, change the IDL file and run
// cobalt/wasm/tools/regen.py.

#include "base/check.h"
#include "cobalt/wasm/gen/host/media_host.h"
#include "cobalt/wasm/gen/host/media_raw.h"
#include "cobalt/wasm/host/core/guest_memory.h"
#include "cobalt/wasm/host/core/wasm_env.h"

namespace cobalt::wasm {

namespace raw {

// MODULE_IMPORT bool can_play_mime_and_key_system(string mime,
//                                                 string key_system);
uint32_t cobalt_media_can_play_mime_and_key_system(WasmEnv& env,
                                                   uint32_t mime,
                                                   uint32_t mime_len,
                                                   uint32_t key_system,
                                                   uint32_t key_system_len) {
  DCHECK(env.BeginImport());
  std::string_view mime_;
  if (!GuestString(env, mime, mime_len, &mime_)) {
    return 0;
  }
  std::string_view key_system_;
  if (!GuestString(env, key_system, key_system_len, &key_system_)) {
    return 0;
  }
  const bool result_ = cobalt::wasm::cobalt_media_can_play_mime_and_key_system(
      env.GetWeakPtr(), mime_, key_system_);
  DCHECK(env.EndImport());
  return result_ ? 1 : 0;
}

// MODULE_IMPORT bool can_change_type(string current_mime, string new_mime);
uint32_t cobalt_media_can_change_type(WasmEnv& env,
                                      uint32_t current_mime,
                                      uint32_t current_mime_len,
                                      uint32_t new_mime,
                                      uint32_t new_mime_len) {
  DCHECK(env.BeginImport());
  std::string_view current_mime_;
  if (!GuestString(env, current_mime, current_mime_len, &current_mime_)) {
    return 0;
  }
  std::string_view new_mime_;
  if (!GuestString(env, new_mime, new_mime_len, &new_mime_)) {
    return 0;
  }
  const bool result_ = cobalt::wasm::cobalt_media_can_change_type(
      env.GetWeakPtr(), current_mime_, new_mime_);
  DCHECK(env.EndImport());
  return result_ ? 1 : 0;
}

// MODULE_IMPORT int32_t get_audio_output_count();
uint32_t cobalt_media_get_audio_output_count(WasmEnv& env) {
  DCHECK(env.BeginImport());
  const int32_t result_ =
      cobalt::wasm::cobalt_media_get_audio_output_count(env.GetWeakPtr());
  DCHECK(env.EndImport());
  return result_;
}

// MODULE_IMPORT bool get_audio_configuration(
//     int32_t output_index, AudioConfiguration* configuration);
uint32_t cobalt_media_get_audio_configuration(WasmEnv& env,
                                              uint32_t output_index,
                                              uint32_t configuration) {
  DCHECK(env.BeginImport());
  CobaltMediaAudioConfiguration* configuration_;
  if (!GuestValue(env, configuration, &configuration_)) {
    return 0;
  }
  const bool result_ = cobalt::wasm::cobalt_media_get_audio_configuration(
      env.GetWeakPtr(), output_index, configuration_);
  DCHECK(env.EndImport());
  return result_ ? 1 : 0;
}

// MODULE_IMPORT int32_t get_buffer_allocation_unit();
uint32_t cobalt_media_get_buffer_allocation_unit(WasmEnv& env) {
  DCHECK(env.BeginImport());
  const int32_t result_ =
      cobalt::wasm::cobalt_media_get_buffer_allocation_unit(env.GetWeakPtr());
  DCHECK(env.EndImport());
  return result_;
}

// MODULE_IMPORT int32_t get_audio_buffer_budget();
uint32_t cobalt_media_get_audio_buffer_budget(WasmEnv& env) {
  DCHECK(env.BeginImport());
  const int32_t result_ =
      cobalt::wasm::cobalt_media_get_audio_buffer_budget(env.GetWeakPtr());
  DCHECK(env.EndImport());
  return result_;
}

// MODULE_IMPORT int64_t get_buffer_garbage_collection_duration_threshold();
uint64_t cobalt_media_get_buffer_garbage_collection_duration_threshold(
    WasmEnv& env) {
  DCHECK(env.BeginImport());
  const int64_t result_ = cobalt::wasm::
      cobalt_media_get_buffer_garbage_collection_duration_threshold(
          env.GetWeakPtr());
  DCHECK(env.EndImport());
  return result_;
}

// MODULE_IMPORT int32_t get_initial_buffer_capacity();
uint32_t cobalt_media_get_initial_buffer_capacity(WasmEnv& env) {
  DCHECK(env.BeginImport());
  const int32_t result_ =
      cobalt::wasm::cobalt_media_get_initial_buffer_capacity(env.GetWeakPtr());
  DCHECK(env.EndImport());
  return result_;
}

// MODULE_IMPORT bool is_buffer_pool_allocate_on_demand();
uint32_t cobalt_media_is_buffer_pool_allocate_on_demand(WasmEnv& env) {
  DCHECK(env.BeginImport());
  const bool result_ =
      cobalt::wasm::cobalt_media_is_buffer_pool_allocate_on_demand(
          env.GetWeakPtr());
  DCHECK(env.EndImport());
  return result_ ? 1 : 0;
}

// MODULE_IMPORT int32_t get_video_buffer_budget(VideoCodec codec,
//                                               int32_t resolution_width,
//                                               int32_t resolution_height,
//                                               int32_t bits_per_pixel);
uint32_t cobalt_media_get_video_buffer_budget(WasmEnv& env,
                                              uint32_t codec,
                                              uint32_t resolution_width,
                                              uint32_t resolution_height,
                                              uint32_t bits_per_pixel) {
  DCHECK(env.BeginImport());
  const auto codec_ = static_cast<CobaltMediaVideoCodec>(codec);
  DCHECK(IsValid(codec_));
  const int32_t result_ = cobalt::wasm::cobalt_media_get_video_buffer_budget(
      env.GetWeakPtr(), codec_, resolution_width, resolution_height,
      bits_per_pixel);
  DCHECK(env.EndImport());
  return result_;
}

}  // namespace raw

}  // namespace cobalt::wasm
