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

// Host implementations of the `drm` interface. Invalid handles are no-ops.

#include "cobalt/wasm/gen/host/drm_host.h"

#include <stdint.h>

#include <memory>
#include <string_view>
#include <utility>

#include "base/containers/span.h"
#include "base/logging.h"
#include "cobalt/wasm/gen/host/runtime_host.h"
#include "cobalt/wasm/host/common/starboard_conversions.h"
#include "cobalt/wasm/host/core/wasm_env.h"
#include "cobalt/wasm/host/media/drm_system.h"

namespace cobalt::wasm {

namespace {

DrmSystem* GetDrmSystem(const WasmEnvPtr& env,
                        CobaltRuntimeHandle drm_system_handle) {
  auto* drm_system = static_cast<DrmSystem*>(
      env->GetResource(drm_system_handle, DrmSystem::kType));
  LOG_IF(ERROR, !drm_system)
      << "drm: " << drm_system_handle << " is not the handle of a DRM system.";
  return drm_system;
}

}  // namespace

CobaltRuntimeHandle cobalt_drm_create_system(
    const WasmEnvPtr& env,
    std::string_view key_system,
    CobaltDrmSessionUpdateRequestCallback update_request_callback,
    CobaltDrmSessionUpdatedCallback session_updated_callback,
    CobaltDrmSessionKeyStatusesChangedCallback key_statuses_changed_callback,
    CobaltDrmServerCertificateUpdatedCallback
        server_certificate_updated_callback,
    CobaltDrmSessionClosedCallback session_closed_callback) {
  auto drm_system = std::make_unique<DrmSystem>(
      env, ToCString(key_system), std::move(update_request_callback),
      std::move(session_updated_callback),
      std::move(key_statuses_changed_callback),
      std::move(server_certificate_updated_callback),
      std::move(session_closed_callback));
  if (!drm_system->is_valid()) {
    return COBALT_RUNTIME_INVALID_HANDLE;
  }
  return env->AddResource(std::move(drm_system));
}

int32_t cobalt_drm_generate_session_update_request(
    const WasmEnvPtr& env,
    CobaltRuntimeHandle drm_system_handle,
    std::string_view init_data_type,
    base::span<const uint8_t> initialization_data) {
  DrmSystem* drm_system = GetDrmSystem(env, drm_system_handle);
  return drm_system ? drm_system->GenerateSessionUpdateRequest(
                          init_data_type, initialization_data)
                    : COBALT_DRM_TICKET_INVALID;
}

int32_t cobalt_drm_update_session(const WasmEnvPtr& env,
                                  CobaltRuntimeHandle drm_system_handle,
                                  base::span<const uint8_t> key,
                                  base::span<const uint8_t> session_id) {
  DrmSystem* drm_system = GetDrmSystem(env, drm_system_handle);
  return drm_system ? drm_system->UpdateSession(key, session_id)
                    : COBALT_DRM_TICKET_INVALID;
}

void cobalt_drm_close_session(const WasmEnvPtr& env,
                              CobaltRuntimeHandle drm_system_handle,
                              base::span<const uint8_t> session_id) {
  DrmSystem* drm_system = GetDrmSystem(env, drm_system_handle);
  if (drm_system) {
    drm_system->CloseSession(session_id);
  }
}

bool cobalt_drm_is_server_certificate_updatable(
    const WasmEnvPtr& env,
    CobaltRuntimeHandle drm_system_handle) {
  DrmSystem* drm_system = GetDrmSystem(env, drm_system_handle);
  return drm_system && drm_system->IsServerCertificateUpdatable();
}

int32_t cobalt_drm_update_server_certificate(
    const WasmEnvPtr& env,
    CobaltRuntimeHandle drm_system_handle,
    base::span<const uint8_t> certificate) {
  DrmSystem* drm_system = GetDrmSystem(env, drm_system_handle);
  return drm_system ? drm_system->UpdateServerCertificate(certificate)
                    : COBALT_DRM_TICKET_INVALID;
}

int32_t cobalt_drm_get_metrics(const WasmEnvPtr& env,
                               CobaltRuntimeHandle drm_system_handle,
                               base::span<uint8_t> metrics) {
  DrmSystem* drm_system = GetDrmSystem(env, drm_system_handle);
  return drm_system ? drm_system->GetMetrics(metrics) : -1;
}

void cobalt_drm_destroy_system(const WasmEnvPtr& env,
                               CobaltRuntimeHandle drm_system_handle) {
  env->RemoveResource(drm_system_handle, DrmSystem::kType);
}

}  // namespace cobalt::wasm
