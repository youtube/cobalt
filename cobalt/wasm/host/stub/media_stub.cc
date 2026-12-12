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

// Stubs of the imports of the interface `media` (idl/media.widl), for a build
// that has no Starboard media: `use_starboard_media` is false. With Starboard
// media, host/media/media_host.cc has the host code of the interface, and
// this file is not built. Each stub logs once that it is not implemented, and
// gives a value that does no harm: false, or 0.

#include <stdint.h>

#include <string_view>

#include "base/notimplemented.h"
#include "cobalt/wasm/gen/host/media_host.h"
#include "cobalt/wasm/host/core/wasm_env.h"

namespace cobalt::wasm {

bool cobalt_media_can_play_mime_and_key_system(const WasmEnvPtr& env,
                                               std::string_view mime,
                                               std::string_view key_system) {
  NOTIMPLEMENTED_LOG_ONCE();
  return false;
}

bool cobalt_media_can_change_type(const WasmEnvPtr& env,
                                  std::string_view current_mime,
                                  std::string_view new_mime) {
  NOTIMPLEMENTED_LOG_ONCE();
  return false;
}

// The device has at least one audio output: the stub gives 0, and no
// configuration.
int32_t cobalt_media_get_audio_output_count(const WasmEnvPtr& env) {
  NOTIMPLEMENTED_LOG_ONCE();
  return 0;
}

// `configuration` is left as it is.
bool cobalt_media_get_audio_configuration(
    const WasmEnvPtr& env,
    int32_t output_index,
    CobaltMediaAudioConfiguration* configuration) {
  NOTIMPLEMENTED_LOG_ONCE();
  return false;
}

int32_t cobalt_media_get_buffer_allocation_unit(const WasmEnvPtr& env) {
  NOTIMPLEMENTED_LOG_ONCE();
  return 0;
}

int32_t cobalt_media_get_audio_buffer_budget(const WasmEnvPtr& env) {
  NOTIMPLEMENTED_LOG_ONCE();
  return 0;
}

int64_t cobalt_media_get_buffer_garbage_collection_duration_threshold(
    const WasmEnvPtr& env) {
  NOTIMPLEMENTED_LOG_ONCE();
  return 0;
}

int32_t cobalt_media_get_initial_buffer_capacity(const WasmEnvPtr& env) {
  NOTIMPLEMENTED_LOG_ONCE();
  return 0;
}

bool cobalt_media_is_buffer_pool_allocate_on_demand(const WasmEnvPtr& env) {
  NOTIMPLEMENTED_LOG_ONCE();
  return false;
}

int32_t cobalt_media_get_video_buffer_budget(const WasmEnvPtr& env,
                                             CobaltMediaVideoCodec codec,
                                             int32_t resolution_width,
                                             int32_t resolution_height,
                                             int32_t bits_per_pixel) {
  NOTIMPLEMENTED_LOG_ONCE();
  return 0;
}

}  // namespace cobalt::wasm
