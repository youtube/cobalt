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

// Generated from drm.widl. The raw ABI of the interface `drm` (Part III): the
// raw function of each import and export. Do not edit.
//
// To change this file, change the IDL file and run
// cobalt/wasm/tools/regen.py.

#ifndef COBALT_WASM_GEN_HOST_DRM_RAW_H_
#define COBALT_WASM_GEN_HOST_DRM_RAW_H_

#include <stdint.h>

#include "cobalt/wasm/host/core/wasm_env.h"

namespace cobalt::wasm::raw {

// Imports: the glue defines these.
uint32_t cobalt_drm_create_system(WasmEnv& env,
                                  uint32_t key_system,
                                  uint32_t key_system_len,
                                  uint32_t update_request_callback,
                                  uint32_t session_updated_callback,
                                  uint32_t key_statuses_changed_callback,
                                  uint32_t server_certificate_updated_callback,
                                  uint32_t session_closed_callback);
uint32_t cobalt_drm_generate_session_update_request(
    WasmEnv& env,
    uint32_t drm_system,
    uint32_t init_data_type,
    uint32_t init_data_type_len,
    uint32_t initialization_data,
    uint32_t initialization_data_count);
uint32_t cobalt_drm_update_session(WasmEnv& env,
                                   uint32_t drm_system,
                                   uint32_t key,
                                   uint32_t key_count,
                                   uint32_t session_id,
                                   uint32_t session_id_count);
void cobalt_drm_close_session(WasmEnv& env,
                              uint32_t drm_system,
                              uint32_t session_id,
                              uint32_t session_id_count);
uint32_t cobalt_drm_is_server_certificate_updatable(WasmEnv& env,
                                                    uint32_t drm_system);
uint32_t cobalt_drm_update_server_certificate(WasmEnv& env,
                                              uint32_t drm_system,
                                              uint32_t certificate,
                                              uint32_t certificate_count);
uint32_t cobalt_drm_get_metrics(WasmEnv& env,
                                uint32_t drm_system,
                                uint32_t metrics,
                                uint32_t metrics_count);
void cobalt_drm_destroy_system(WasmEnv& env, uint32_t drm_system);

}  // namespace cobalt::wasm::raw

#endif  // COBALT_WASM_GEN_HOST_DRM_RAW_H_
