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

// Stubs of the imports of the interface `drm` (idl/drm.widl), for a build that
// has no Starboard media: `use_starboard_media` is false. With Starboard
// media, host/media/drm_host.cc has the host code of the interface, and this
// file is not built. Each stub logs once that it is not implemented. No DRM
// system is made: create_system() gives the handle 0, and no callback ever
// runs.

#include <stdint.h>

#include <string_view>

#include "base/containers/span.h"
#include "base/notimplemented.h"
#include "cobalt/wasm/gen/host/drm_host.h"
#include "cobalt/wasm/gen/host/runtime_host.h"
#include "cobalt/wasm/host/core/wasm_env.h"

namespace cobalt::wasm {

// The callbacks are dropped. 0 is not the handle of a DRM system: the
// platform has no such key system.
CobaltRuntimeHandle cobalt_drm_create_system(
    const WasmEnvPtr& env,
    std::string_view key_system,
    CobaltDrmSessionUpdateRequestCallback update_request_callback,
    CobaltDrmSessionUpdatedCallback session_updated_callback,
    CobaltDrmSessionKeyStatusesChangedCallback key_statuses_changed_callback,
    CobaltDrmServerCertificateUpdatedCallback
        server_certificate_updated_callback,
    CobaltDrmSessionClosedCallback session_closed_callback) {
  NOTIMPLEMENTED_LOG_ONCE();
  return 0;
}

// The call is not made: no callback answers it.
int32_t cobalt_drm_generate_session_update_request(
    const WasmEnvPtr& env,
    CobaltRuntimeHandle drm_system,
    std::string_view init_data_type,
    base::span<const uint8_t> initialization_data) {
  NOTIMPLEMENTED_LOG_ONCE();
  return COBALT_DRM_TICKET_INVALID;
}

// The call is not made: no callback answers it.
int32_t cobalt_drm_update_session(const WasmEnvPtr& env,
                                  CobaltRuntimeHandle drm_system,
                                  base::span<const uint8_t> key,
                                  base::span<const uint8_t> session_id) {
  NOTIMPLEMENTED_LOG_ONCE();
  return COBALT_DRM_TICKET_INVALID;
}

void cobalt_drm_close_session(const WasmEnvPtr& env,
                              CobaltRuntimeHandle drm_system,
                              base::span<const uint8_t> session_id) {
  NOTIMPLEMENTED_LOG_ONCE();
}

bool cobalt_drm_is_server_certificate_updatable(
    const WasmEnvPtr& env,
    CobaltRuntimeHandle drm_system) {
  NOTIMPLEMENTED_LOG_ONCE();
  return false;
}

// The call is not made: no callback answers it.
int32_t cobalt_drm_update_server_certificate(
    const WasmEnvPtr& env,
    CobaltRuntimeHandle drm_system,
    base::span<const uint8_t> certificate) {
  NOTIMPLEMENTED_LOG_ONCE();
  return COBALT_DRM_TICKET_INVALID;
}

// -1: the DRM system has no metrics. `metrics` is left as it is.
int32_t cobalt_drm_get_metrics(const WasmEnvPtr& env,
                               CobaltRuntimeHandle drm_system,
                               base::span<uint8_t> metrics) {
  NOTIMPLEMENTED_LOG_ONCE();
  return -1;
}

void cobalt_drm_destroy_system(const WasmEnvPtr& env,
                               CobaltRuntimeHandle drm_system) {
  NOTIMPLEMENTED_LOG_ONCE();
}

}  // namespace cobalt::wasm
