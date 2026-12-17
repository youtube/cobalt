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

// The host code of the interface `media` (idl/media.widl): the functions of
// its imports, which gen/host/media_host.h declares. Each asks Starboard
// media (starboard/media.h), through media::SbMediaInterface.

#include "cobalt/wasm/gen/host/media_host.h"

#include <stdint.h>

#include <string>
#include <string_view>

#include "cobalt/wasm/host/common/starboard_conversions.h"
#include "cobalt/wasm/host/core/wasm_env.h"
#include "media/base/starboard/sbmedia_interface.h"
#include "starboard/media.h"

namespace cobalt::wasm {

using ::media::GetSbMediaInterface;

// "Maybe" counts as true: the device can't tell without playing the media.
bool cobalt_media_can_play_mime_and_key_system(const WasmEnvPtr& env,
                                               std::string_view mime,
                                               std::string_view key_system) {
  const std::string c_mime = ToCString(mime);
  const std::string c_key_system = ToCString(key_system);
  return GetSbMediaInterface()->CanPlayMimeAndKeySystem(c_mime.c_str(),
                                                        c_key_system.c_str()) !=
         kSbMediaSupportTypeNotSupported;
}

bool cobalt_media_can_change_type(const WasmEnvPtr& env,
                                  std::string_view current_mime,
                                  std::string_view new_mime) {
  const std::string c_current_mime = ToCString(current_mime);
  const std::string c_new_mime = ToCString(new_mime);
  return GetSbMediaInterface()->CanChangeType(c_current_mime.c_str(),
                                              c_new_mime.c_str());
}

int32_t cobalt_media_get_audio_output_count(const WasmEnvPtr& env) {
  return GetSbMediaInterface()->GetAudioOutputCount();
}

// `configuration` is in the guest's memory. It is written only if Starboard
// has a configuration to give.
bool cobalt_media_get_audio_configuration(
    const WasmEnvPtr& env,
    int32_t output_index,
    CobaltMediaAudioConfiguration* configuration) {
  // The guest can send any number, and Starboard takes an index that is not
  // negative: no output has a negative index.
  if (output_index < 0) {
    return false;
  }
  SbMediaAudioConfiguration sb_configuration = {};
  if (!GetSbMediaInterface()->GetAudioConfiguration(output_index,
                                                    &sb_configuration)) {
    return false;
  }
  FromSbMediaAudioConfiguration(sb_configuration, configuration);
  return true;
}

int32_t cobalt_media_get_buffer_allocation_unit(const WasmEnvPtr& env) {
  return GetSbMediaInterface()->GetBufferAllocationUnit();
}

int32_t cobalt_media_get_audio_buffer_budget(const WasmEnvPtr& env) {
  return GetSbMediaInterface()->GetAudioBufferBudget();
}

int64_t cobalt_media_get_buffer_garbage_collection_duration_threshold(
    const WasmEnvPtr& env) {
  return GetSbMediaInterface()->GetBufferGarbageCollectionDurationThreshold();
}

int32_t cobalt_media_get_initial_buffer_capacity(const WasmEnvPtr& env) {
  return GetSbMediaInterface()->GetInitialBufferCapacity();
}

bool cobalt_media_is_buffer_pool_allocate_on_demand(const WasmEnvPtr& env) {
  return GetSbMediaInterface()->IsBufferPoolAllocateOnDemand();
}

int32_t cobalt_media_get_video_buffer_budget(const WasmEnvPtr& env,
                                             CobaltMediaVideoCodec codec,
                                             int32_t resolution_width,
                                             int32_t resolution_height,
                                             int32_t bits_per_pixel) {
  return GetSbMediaInterface()->GetVideoBufferBudget(
      static_cast<SbMediaVideoCodec>(codec), resolution_width,
      resolution_height, bits_per_pixel);
}

}  // namespace cobalt::wasm
