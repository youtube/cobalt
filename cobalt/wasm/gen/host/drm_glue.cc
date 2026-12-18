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

// Generated from drm.widl. The glue of the interface `drm`: the code between
// the raw functions (`drm_raw.h`) and the functions of host code
// (`drm_host.h`). Do not edit.
//
// To change this file, change the IDL file and run
// cobalt/wasm/tools/regen.py.

#include <stddef.h>
#include <string.h>

#include "base/check.h"
#include "base/functional/bind.h"
#include "cobalt/wasm/gen/host/drm_host.h"
#include "cobalt/wasm/gen/host/drm_raw.h"
#include "cobalt/wasm/gen/host/runtime_raw.h"
#include "cobalt/wasm/host/core/guest_pair.h"
#include "cobalt/wasm/host/core/payload.h"
#include "cobalt/wasm/host/core/wasm_env.h"

namespace cobalt::wasm {

namespace {

guest::CobaltDrmKeyInfo ToGuest(Payload& payload,
                                const CobaltDrmKeyInfo& value) {
  guest::CobaltDrmKeyInfo guest_;
  UNSAFE_BUFFERS(memset(&guest_, 0, sizeof(guest_)));
  guest_.key_id = payload.AppendArray(value.key_id.data(), value.key_id.size(),
                                      sizeof(uint8_t));
  guest_.status = value.status;
  return guest_;
}

// typedef void SessionUpdateRequestCallback(Handle drm_system, int32_t ticket,
//                                           Status status,
//                                           SessionRequestType request_type,
//                                           string error_message,
//                                           ARRAY(uint8_t) session_id,
//                                           ARRAY(uint8_t) content,
//                                           string url);
void RunCobaltDrmSessionUpdateRequestCallback(
    const WasmEnvPtr& env_,
    uint32_t id_,
    CobaltRuntimeHandle drm_system,
    int32_t ticket,
    CobaltDrmStatus status,
    CobaltDrmSessionRequestType request_type,
    std::string_view error_message,
    base::span<const uint8_t> session_id,
    base::span<const uint8_t> content,
    std::string_view url) {
  WasmEnv* instance_ = env_.get();
  if (!instance_) {
    return;
  }
  DCHECK(instance_->BeginExport());
  struct Header_ {
    CobaltRuntimeHandle drm_system;
    int32_t ticket;
    CobaltDrmStatus status;
    CobaltDrmSessionRequestType request_type;
    guest::Pair error_message;
    guest::Pair session_id;
    guest::Pair content;
    guest::Pair url;
  };
  static_assert(sizeof(Header_) == 48 && alignof(Header_) == 4);
  Payload& payload_ = instance_->export_payload();
  auto* header_ =
      static_cast<Header_*>(payload_.AllocateHeader(sizeof(Header_)));
  header_->drm_system = drm_system;
  header_->ticket = ticket;
  header_->status = status;
  header_->request_type = request_type;
  header_->error_message = payload_.AppendString(error_message);
  header_->session_id = payload_.AppendArray(
      session_id.data(), session_id.size(), sizeof(uint8_t));
  header_->content =
      payload_.AppendArray(content.data(), content.size(), sizeof(uint8_t));
  header_->url = payload_.AppendString(url);
  raw::cobalt_runtime_run_vi(*instance_, id_, payload_.size());
  DCHECK(!env_ || instance_->EndExport());
}

// typedef void SessionUpdatedCallback(Handle drm_system, int32_t ticket,
//                                     Status status, string error_message,
//                                     ARRAY(uint8_t) session_id);
void RunCobaltDrmSessionUpdatedCallback(const WasmEnvPtr& env_,
                                        uint32_t id_,
                                        CobaltRuntimeHandle drm_system,
                                        int32_t ticket,
                                        CobaltDrmStatus status,
                                        std::string_view error_message,
                                        base::span<const uint8_t> session_id) {
  WasmEnv* instance_ = env_.get();
  if (!instance_) {
    return;
  }
  DCHECK(instance_->BeginExport());
  struct Header_ {
    CobaltRuntimeHandle drm_system;
    int32_t ticket;
    CobaltDrmStatus status;
    guest::Pair error_message;
    guest::Pair session_id;
  };
  static_assert(sizeof(Header_) == 28 && alignof(Header_) == 4);
  Payload& payload_ = instance_->export_payload();
  auto* header_ =
      static_cast<Header_*>(payload_.AllocateHeader(sizeof(Header_)));
  header_->drm_system = drm_system;
  header_->ticket = ticket;
  header_->status = status;
  header_->error_message = payload_.AppendString(error_message);
  header_->session_id = payload_.AppendArray(
      session_id.data(), session_id.size(), sizeof(uint8_t));
  raw::cobalt_runtime_run_vi(*instance_, id_, payload_.size());
  DCHECK(!env_ || instance_->EndExport());
}

// typedef void SessionKeyStatusesChangedCallback(Handle drm_system,
//                                                ARRAY(uint8_t) session_id,
//                                                ARRAY(KeyInfo) keys);
void RunCobaltDrmSessionKeyStatusesChangedCallback(
    const WasmEnvPtr& env_,
    uint32_t id_,
    CobaltRuntimeHandle drm_system,
    base::span<const uint8_t> session_id,
    base::span<const CobaltDrmKeyInfo> keys) {
  WasmEnv* instance_ = env_.get();
  if (!instance_) {
    return;
  }
  DCHECK(instance_->BeginExport());
  struct Header_ {
    CobaltRuntimeHandle drm_system;
    guest::Pair session_id;
    guest::Pair keys;
  };
  static_assert(sizeof(Header_) == 20 && alignof(Header_) == 4);
  Payload& payload_ = instance_->export_payload();
  auto* header_ =
      static_cast<Header_*>(payload_.AllocateHeader(sizeof(Header_)));
  header_->drm_system = drm_system;
  header_->session_id = payload_.AppendArray(
      session_id.data(), session_id.size(), sizeof(uint8_t));
  auto* keys_ = static_cast<guest::CobaltDrmKeyInfo*>(payload_.AllocateArray(
      keys.size(), sizeof(guest::CobaltDrmKeyInfo), &header_->keys));
  for (size_t i0_ = 0; i0_ < keys.size(); ++i0_) {
    UNSAFE_BUFFERS(keys_[i0_]) = ToGuest(payload_, keys[i0_]);
  }
  raw::cobalt_runtime_run_vi(*instance_, id_, payload_.size());
  DCHECK(!env_ || instance_->EndExport());
}

// typedef void ServerCertificateUpdatedCallback(Handle drm_system,
//                                               int32_t ticket, Status status,
//                                               string error_message);
void RunCobaltDrmServerCertificateUpdatedCallback(
    const WasmEnvPtr& env_,
    uint32_t id_,
    CobaltRuntimeHandle drm_system,
    int32_t ticket,
    CobaltDrmStatus status,
    std::string_view error_message) {
  WasmEnv* instance_ = env_.get();
  if (!instance_) {
    return;
  }
  DCHECK(instance_->BeginExport());
  struct Header_ {
    CobaltRuntimeHandle drm_system;
    int32_t ticket;
    CobaltDrmStatus status;
    guest::Pair error_message;
  };
  static_assert(sizeof(Header_) == 20 && alignof(Header_) == 4);
  Payload& payload_ = instance_->export_payload();
  auto* header_ =
      static_cast<Header_*>(payload_.AllocateHeader(sizeof(Header_)));
  header_->drm_system = drm_system;
  header_->ticket = ticket;
  header_->status = status;
  header_->error_message = payload_.AppendString(error_message);
  raw::cobalt_runtime_run_vi(*instance_, id_, payload_.size());
  DCHECK(!env_ || instance_->EndExport());
}

// typedef void SessionClosedCallback(Handle drm_system,
//                                    ARRAY(uint8_t) session_id);
void RunCobaltDrmSessionClosedCallback(const WasmEnvPtr& env_,
                                       uint32_t id_,
                                       CobaltRuntimeHandle drm_system,
                                       base::span<const uint8_t> session_id) {
  WasmEnv* instance_ = env_.get();
  if (!instance_) {
    return;
  }
  DCHECK(instance_->BeginExport());
  struct Header_ {
    CobaltRuntimeHandle drm_system;
    guest::Pair session_id;
  };
  static_assert(sizeof(Header_) == 12 && alignof(Header_) == 4);
  Payload& payload_ = instance_->export_payload();
  auto* header_ =
      static_cast<Header_*>(payload_.AllocateHeader(sizeof(Header_)));
  header_->drm_system = drm_system;
  header_->session_id = payload_.AppendArray(
      session_id.data(), session_id.size(), sizeof(uint8_t));
  raw::cobalt_runtime_run_vi(*instance_, id_, payload_.size());
  DCHECK(!env_ || instance_->EndExport());
}

}  // namespace

namespace raw {

// MODULE_IMPORT Handle create_system(
//     string key_system, SessionUpdateRequestCallback update_request_callback,
//     SessionUpdatedCallback session_updated_callback,
//     SessionKeyStatusesChangedCallback key_statuses_changed_callback,
//     ServerCertificateUpdatedCallback server_certificate_updated_callback,
//     SessionClosedCallback session_closed_callback);
uint32_t cobalt_drm_create_system(WasmEnv& env,
                                  uint32_t key_system,
                                  uint32_t key_system_len,
                                  uint32_t update_request_callback,
                                  uint32_t session_updated_callback,
                                  uint32_t key_statuses_changed_callback,
                                  uint32_t server_certificate_updated_callback,
                                  uint32_t session_closed_callback) {
  DCHECK(env.BeginImport());
  const std::string_view key_system_ =
      env.GuestString(key_system, key_system_len);
  if (env.is_dead()) {
    return 0;
  }
  const CobaltRuntimeHandle result_ = cobalt::wasm::cobalt_drm_create_system(
      env.GetWeakPtr(), key_system_,
      base::BindRepeating(&RunCobaltDrmSessionUpdateRequestCallback,
                          env.GetWeakPtr(), update_request_callback),
      base::BindRepeating(&RunCobaltDrmSessionUpdatedCallback, env.GetWeakPtr(),
                          session_updated_callback),
      base::BindRepeating(&RunCobaltDrmSessionKeyStatusesChangedCallback,
                          env.GetWeakPtr(), key_statuses_changed_callback),
      base::BindRepeating(&RunCobaltDrmServerCertificateUpdatedCallback,
                          env.GetWeakPtr(),
                          server_certificate_updated_callback),
      base::BindRepeating(&RunCobaltDrmSessionClosedCallback, env.GetWeakPtr(),
                          session_closed_callback));
  DCHECK(env.EndImport());
  return result_;
}

// MODULE_IMPORT int32_t generate_session_update_request(
//     Handle drm_system, string init_data_type,
//     ARRAY(uint8_t) initialization_data);
uint32_t cobalt_drm_generate_session_update_request(
    WasmEnv& env,
    uint32_t drm_system,
    uint32_t init_data_type,
    uint32_t init_data_type_len,
    uint32_t initialization_data,
    uint32_t initialization_data_count) {
  DCHECK(env.BeginImport());
  const std::string_view init_data_type_ =
      env.GuestString(init_data_type, init_data_type_len);
  const base::span<const uint8_t> initialization_data_ =
      env.GuestArray<const uint8_t>(initialization_data,
                                    initialization_data_count);
  if (env.is_dead()) {
    return 0;
  }
  const int32_t result_ =
      cobalt::wasm::cobalt_drm_generate_session_update_request(
          env.GetWeakPtr(), drm_system, init_data_type_, initialization_data_);
  DCHECK(env.EndImport());
  return result_;
}

// MODULE_IMPORT int32_t update_session(Handle drm_system, ARRAY(uint8_t) key,
//                                      ARRAY(uint8_t) session_id);
uint32_t cobalt_drm_update_session(WasmEnv& env,
                                   uint32_t drm_system,
                                   uint32_t key,
                                   uint32_t key_count,
                                   uint32_t session_id,
                                   uint32_t session_id_count) {
  DCHECK(env.BeginImport());
  const base::span<const uint8_t> key_ =
      env.GuestArray<const uint8_t>(key, key_count);
  const base::span<const uint8_t> session_id_ =
      env.GuestArray<const uint8_t>(session_id, session_id_count);
  if (env.is_dead()) {
    return 0;
  }
  const int32_t result_ = cobalt::wasm::cobalt_drm_update_session(
      env.GetWeakPtr(), drm_system, key_, session_id_);
  DCHECK(env.EndImport());
  return result_;
}

// MODULE_IMPORT void close_session(Handle drm_system,
//                                  ARRAY(uint8_t) session_id);
void cobalt_drm_close_session(WasmEnv& env,
                              uint32_t drm_system,
                              uint32_t session_id,
                              uint32_t session_id_count) {
  DCHECK(env.BeginImport());
  const base::span<const uint8_t> session_id_ =
      env.GuestArray<const uint8_t>(session_id, session_id_count);
  if (env.is_dead()) {
    return;
  }
  cobalt::wasm::cobalt_drm_close_session(env.GetWeakPtr(), drm_system,
                                         session_id_);
  DCHECK(env.EndImport());
}

// MODULE_IMPORT bool is_server_certificate_updatable(Handle drm_system);
uint32_t cobalt_drm_is_server_certificate_updatable(WasmEnv& env,
                                                    uint32_t drm_system) {
  DCHECK(env.BeginImport());
  const bool result_ = cobalt::wasm::cobalt_drm_is_server_certificate_updatable(
      env.GetWeakPtr(), drm_system);
  DCHECK(env.EndImport());
  return result_ ? 1 : 0;
}

// MODULE_IMPORT int32_t update_server_certificate(Handle drm_system,
//                                                 ARRAY(uint8_t) certificate);
uint32_t cobalt_drm_update_server_certificate(WasmEnv& env,
                                              uint32_t drm_system,
                                              uint32_t certificate,
                                              uint32_t certificate_count) {
  DCHECK(env.BeginImport());
  const base::span<const uint8_t> certificate_ =
      env.GuestArray<const uint8_t>(certificate, certificate_count);
  if (env.is_dead()) {
    return 0;
  }
  const int32_t result_ = cobalt::wasm::cobalt_drm_update_server_certificate(
      env.GetWeakPtr(), drm_system, certificate_);
  DCHECK(env.EndImport());
  return result_;
}

// MODULE_IMPORT int32_t get_metrics(Handle drm_system,
//                                   ARRAY(uint8_t)* metrics);
uint32_t cobalt_drm_get_metrics(WasmEnv& env,
                                uint32_t drm_system,
                                uint32_t metrics,
                                uint32_t metrics_count) {
  DCHECK(env.BeginImport());
  const base::span<uint8_t> metrics_ =
      env.GuestArray<uint8_t>(metrics, metrics_count);
  if (env.is_dead()) {
    return 0;
  }
  const int32_t result_ = cobalt::wasm::cobalt_drm_get_metrics(
      env.GetWeakPtr(), drm_system, metrics_);
  DCHECK(env.EndImport());
  return result_;
}

// MODULE_IMPORT void destroy_system(Handle drm_system);
void cobalt_drm_destroy_system(WasmEnv& env, uint32_t drm_system) {
  DCHECK(env.BeginImport());
  cobalt::wasm::cobalt_drm_destroy_system(env.GetWeakPtr(), drm_system);
  DCHECK(env.EndImport());
}

}  // namespace raw

}  // namespace cobalt::wasm
