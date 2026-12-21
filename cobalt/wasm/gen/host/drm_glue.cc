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

#include "base/check.h"
#include "base/functional/bind.h"
#include "cobalt/wasm/gen/host/drm_host.h"
#include "cobalt/wasm/gen/host/drm_raw.h"
#include "cobalt/wasm/gen/host/runtime_raw.h"
#include "cobalt/wasm/host/core/guest.h"
#include "cobalt/wasm/host/core/payload.h"
#include "cobalt/wasm/host/core/wasm_env.h"

namespace cobalt::wasm {

namespace {

// The bytes that `value` needs in the data of a payload.
size_t DataSize(const CobaltDrmKeyInfo& value) {
  size_t size_ = 0;
  size_ += PayloadAlign(value.key_id.size_bytes());
  return size_;
}

// Writes `value` at `address`, which is in the guest's memory and in a
// payload, and its data at the end of that payload.
void WriteStruct(PayloadWriter& writer,
                 uint32_t address,
                 const CobaltDrmKeyInfo& value) {
  guest::CobaltDrmKeyInfo guest_;
  guest_.key_id = {
      writer.Append(value.key_id.data(), value.key_id.size_bytes()),
      static_cast<uint32_t>(value.key_id.size())};
  guest_.status = value.status;
  writer.Write(address, guest_);
}

// The parameters of RunCobaltDrmSessionUpdateRequestCallback(), as host code
// passes them.
struct CobaltDrmSessionUpdateRequestCallbackParams_ {
  CobaltRuntimeHandle drm_system;
  int32_t ticket;
  CobaltDrmStatus status;
  CobaltDrmSessionRequestType request_type;
  std::string_view error_message;
  base::span<const uint8_t> session_id;
  base::span<const uint8_t> content;
  std::string_view url;
};
// The header of its payload: the parameters, as they are in the guest's
// memory.
struct CobaltDrmSessionUpdateRequestCallbackHeader_ {
  CobaltRuntimeHandle drm_system;
  int32_t ticket;
  CobaltDrmStatus status;
  CobaltDrmSessionRequestType request_type;
  guest::string_view error_message;
  guest::span<const uint8_t> session_id;
  guest::span<const uint8_t> content;
  guest::string_view url;
};
static_assert(sizeof(CobaltDrmSessionUpdateRequestCallbackHeader_) == 48 &&
              alignof(CobaltDrmSessionUpdateRequestCallbackHeader_) == 4);

// The size of the payload: the header, and the data.
size_t PayloadSize(const CobaltDrmSessionUpdateRequestCallbackParams_& value) {
  size_t size_ =
      PayloadAlign(sizeof(CobaltDrmSessionUpdateRequestCallbackHeader_));
  size_ += PayloadAlign(value.error_message.size());
  size_ += PayloadAlign(value.session_id.size_bytes());
  size_ += PayloadAlign(value.content.size_bytes());
  size_ += PayloadAlign(value.url.size());
  return size_;
}

// Writes the parameters into a payload. It makes room for the header, which
// is the first thing in the payload, and then does what WriteStruct() does
// for a struct: it fills the header, with its data after it, and writes it.
void WriteParams(PayloadWriter& writer,
                 const CobaltDrmSessionUpdateRequestCallbackParams_& value) {
  CobaltDrmSessionUpdateRequestCallbackHeader_ header_;
  const uint32_t header_address_ = writer.Reserve(sizeof(header_));
  header_.drm_system = value.drm_system;
  header_.ticket = value.ticket;
  header_.status = value.status;
  header_.request_type = value.request_type;
  header_.error_message = {writer.AppendString(value.error_message),
                           static_cast<uint32_t>(value.error_message.size())};
  header_.session_id = {
      writer.Append(value.session_id.data(), value.session_id.size_bytes()),
      static_cast<uint32_t>(value.session_id.size())};
  header_.content = {
      writer.Append(value.content.data(), value.content.size_bytes()),
      static_cast<uint32_t>(value.content.size())};
  header_.url = {writer.AppendString(value.url),
                 static_cast<uint32_t>(value.url.size())};
  writer.Write(header_address_, header_);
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
  const CobaltDrmSessionUpdateRequestCallbackParams_ params_{
      drm_system,    ticket,     status,  request_type,
      error_message, session_id, content, url};
  const size_t size_ = PayloadSize(params_);
  if (size_ <= instance_->payload_capacity()) {
    // The payload fits the guest's buffer: it is written there now, and the
    // guest calls no take.
    PayloadWriter& writer_ = instance_->StartPayloadWrite();
    WriteParams(writer_, params_);
    DCHECK(writer_.size() == size_);
    raw::cobalt_runtime_run_vi(*instance_, id_, static_cast<uint32_t>(size_));
    DCHECK(!env_ || instance_->EndExport());
    return;
  }
  // It does not fit: take writes it, during the call. The callback has the
  // address of `params_`: the env drops it below, before `params_` is gone.
  instance_->KeepPayloadForTake(
      size_, base::BindOnce(
                 [](const CobaltDrmSessionUpdateRequestCallbackParams_* value_,
                    PayloadWriter& writer_) { WriteParams(writer_, *value_); },
                 base::Unretained(&params_)));
  raw::cobalt_runtime_run_vi(*instance_, id_, static_cast<uint32_t>(size_));
  // The env drops a payload that the guest did not take. A dead instance
  // has done so already (Fault()).
  if (env_) {
    instance_->ClearPayload();
  }
  DCHECK(!env_ || instance_->EndExport());
}

// The parameters of RunCobaltDrmSessionUpdatedCallback(), as host code passes
// them.
struct CobaltDrmSessionUpdatedCallbackParams_ {
  CobaltRuntimeHandle drm_system;
  int32_t ticket;
  CobaltDrmStatus status;
  std::string_view error_message;
  base::span<const uint8_t> session_id;
};
// The header of its payload: the parameters, as they are in the guest's
// memory.
struct CobaltDrmSessionUpdatedCallbackHeader_ {
  CobaltRuntimeHandle drm_system;
  int32_t ticket;
  CobaltDrmStatus status;
  guest::string_view error_message;
  guest::span<const uint8_t> session_id;
};
static_assert(sizeof(CobaltDrmSessionUpdatedCallbackHeader_) == 28 &&
              alignof(CobaltDrmSessionUpdatedCallbackHeader_) == 4);

// The size of the payload: the header, and the data.
size_t PayloadSize(const CobaltDrmSessionUpdatedCallbackParams_& value) {
  size_t size_ = PayloadAlign(sizeof(CobaltDrmSessionUpdatedCallbackHeader_));
  size_ += PayloadAlign(value.error_message.size());
  size_ += PayloadAlign(value.session_id.size_bytes());
  return size_;
}

// Writes the parameters into a payload. It makes room for the header, which
// is the first thing in the payload, and then does what WriteStruct() does
// for a struct: it fills the header, with its data after it, and writes it.
void WriteParams(PayloadWriter& writer,
                 const CobaltDrmSessionUpdatedCallbackParams_& value) {
  CobaltDrmSessionUpdatedCallbackHeader_ header_;
  const uint32_t header_address_ = writer.Reserve(sizeof(header_));
  header_.drm_system = value.drm_system;
  header_.ticket = value.ticket;
  header_.status = value.status;
  header_.error_message = {writer.AppendString(value.error_message),
                           static_cast<uint32_t>(value.error_message.size())};
  header_.session_id = {
      writer.Append(value.session_id.data(), value.session_id.size_bytes()),
      static_cast<uint32_t>(value.session_id.size())};
  writer.Write(header_address_, header_);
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
  const CobaltDrmSessionUpdatedCallbackParams_ params_{
      drm_system, ticket, status, error_message, session_id};
  const size_t size_ = PayloadSize(params_);
  if (size_ <= instance_->payload_capacity()) {
    // The payload fits the guest's buffer: it is written there now, and the
    // guest calls no take.
    PayloadWriter& writer_ = instance_->StartPayloadWrite();
    WriteParams(writer_, params_);
    DCHECK(writer_.size() == size_);
    raw::cobalt_runtime_run_vi(*instance_, id_, static_cast<uint32_t>(size_));
    DCHECK(!env_ || instance_->EndExport());
    return;
  }
  // It does not fit: take writes it, during the call. The callback has the
  // address of `params_`: the env drops it below, before `params_` is gone.
  instance_->KeepPayloadForTake(
      size_, base::BindOnce(
                 [](const CobaltDrmSessionUpdatedCallbackParams_* value_,
                    PayloadWriter& writer_) { WriteParams(writer_, *value_); },
                 base::Unretained(&params_)));
  raw::cobalt_runtime_run_vi(*instance_, id_, static_cast<uint32_t>(size_));
  // The env drops a payload that the guest did not take. A dead instance
  // has done so already (Fault()).
  if (env_) {
    instance_->ClearPayload();
  }
  DCHECK(!env_ || instance_->EndExport());
}

// The parameters of RunCobaltDrmSessionKeyStatusesChangedCallback(), as host
// code passes them.
struct CobaltDrmSessionKeyStatusesChangedCallbackParams_ {
  CobaltRuntimeHandle drm_system;
  base::span<const uint8_t> session_id;
  base::span<const CobaltDrmKeyInfo> keys;
};
// The header of its payload: the parameters, as they are in the guest's
// memory.
struct CobaltDrmSessionKeyStatusesChangedCallbackHeader_ {
  CobaltRuntimeHandle drm_system;
  guest::span<const uint8_t> session_id;
  guest::span<const guest::CobaltDrmKeyInfo> keys;
};
static_assert(sizeof(CobaltDrmSessionKeyStatusesChangedCallbackHeader_) == 20 &&
              alignof(CobaltDrmSessionKeyStatusesChangedCallbackHeader_) == 4);

// The size of the payload: the header, and the data.
size_t PayloadSize(
    const CobaltDrmSessionKeyStatusesChangedCallbackParams_& value) {
  size_t size_ =
      PayloadAlign(sizeof(CobaltDrmSessionKeyStatusesChangedCallbackHeader_));
  size_ += PayloadAlign(value.session_id.size_bytes());
  size_ += PayloadAlign(value.keys.size() * sizeof(guest::CobaltDrmKeyInfo));
  for (const auto& e0_ : value.keys) {
    size_ += DataSize(e0_);
  }
  return size_;
}

// Writes the parameters into a payload. It makes room for the header, which
// is the first thing in the payload, and then does what WriteStruct() does
// for a struct: it fills the header, with its data after it, and writes it.
void WriteParams(
    PayloadWriter& writer,
    const CobaltDrmSessionKeyStatusesChangedCallbackParams_& value) {
  CobaltDrmSessionKeyStatusesChangedCallbackHeader_ header_;
  const uint32_t header_address_ = writer.Reserve(sizeof(header_));
  header_.drm_system = value.drm_system;
  header_.session_id = {
      writer.Append(value.session_id.data(), value.session_id.size_bytes()),
      static_cast<uint32_t>(value.session_id.size())};
  const uint32_t keys_ =
      writer.Reserve(value.keys.size() * sizeof(guest::CobaltDrmKeyInfo));
  for (uint32_t i0_ = 0; i0_ < value.keys.size(); ++i0_) {
    WriteStruct(writer, keys_ + i0_ * uint32_t{sizeof(guest::CobaltDrmKeyInfo)},
                value.keys[i0_]);
  }
  header_.keys = {keys_, static_cast<uint32_t>(value.keys.size())};
  writer.Write(header_address_, header_);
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
  const CobaltDrmSessionKeyStatusesChangedCallbackParams_ params_{
      drm_system, session_id, keys};
  const size_t size_ = PayloadSize(params_);
  if (size_ <= instance_->payload_capacity()) {
    // The payload fits the guest's buffer: it is written there now, and the
    // guest calls no take.
    PayloadWriter& writer_ = instance_->StartPayloadWrite();
    WriteParams(writer_, params_);
    DCHECK(writer_.size() == size_);
    raw::cobalt_runtime_run_vi(*instance_, id_, static_cast<uint32_t>(size_));
    DCHECK(!env_ || instance_->EndExport());
    return;
  }
  // It does not fit: take writes it, during the call. The callback has the
  // address of `params_`: the env drops it below, before `params_` is gone.
  instance_->KeepPayloadForTake(
      size_,
      base::BindOnce(
          [](const CobaltDrmSessionKeyStatusesChangedCallbackParams_* value_,
             PayloadWriter& writer_) { WriteParams(writer_, *value_); },
          base::Unretained(&params_)));
  raw::cobalt_runtime_run_vi(*instance_, id_, static_cast<uint32_t>(size_));
  // The env drops a payload that the guest did not take. A dead instance
  // has done so already (Fault()).
  if (env_) {
    instance_->ClearPayload();
  }
  DCHECK(!env_ || instance_->EndExport());
}

// The parameters of RunCobaltDrmServerCertificateUpdatedCallback(), as host
// code passes them.
struct CobaltDrmServerCertificateUpdatedCallbackParams_ {
  CobaltRuntimeHandle drm_system;
  int32_t ticket;
  CobaltDrmStatus status;
  std::string_view error_message;
};
// The header of its payload: the parameters, as they are in the guest's
// memory.
struct CobaltDrmServerCertificateUpdatedCallbackHeader_ {
  CobaltRuntimeHandle drm_system;
  int32_t ticket;
  CobaltDrmStatus status;
  guest::string_view error_message;
};
static_assert(sizeof(CobaltDrmServerCertificateUpdatedCallbackHeader_) == 20 &&
              alignof(CobaltDrmServerCertificateUpdatedCallbackHeader_) == 4);

// The size of the payload: the header, and the data.
size_t PayloadSize(
    const CobaltDrmServerCertificateUpdatedCallbackParams_& value) {
  size_t size_ =
      PayloadAlign(sizeof(CobaltDrmServerCertificateUpdatedCallbackHeader_));
  size_ += PayloadAlign(value.error_message.size());
  return size_;
}

// Writes the parameters into a payload. It makes room for the header, which
// is the first thing in the payload, and then does what WriteStruct() does
// for a struct: it fills the header, with its data after it, and writes it.
void WriteParams(
    PayloadWriter& writer,
    const CobaltDrmServerCertificateUpdatedCallbackParams_& value) {
  CobaltDrmServerCertificateUpdatedCallbackHeader_ header_;
  const uint32_t header_address_ = writer.Reserve(sizeof(header_));
  header_.drm_system = value.drm_system;
  header_.ticket = value.ticket;
  header_.status = value.status;
  header_.error_message = {writer.AppendString(value.error_message),
                           static_cast<uint32_t>(value.error_message.size())};
  writer.Write(header_address_, header_);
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
  const CobaltDrmServerCertificateUpdatedCallbackParams_ params_{
      drm_system, ticket, status, error_message};
  const size_t size_ = PayloadSize(params_);
  if (size_ <= instance_->payload_capacity()) {
    // The payload fits the guest's buffer: it is written there now, and the
    // guest calls no take.
    PayloadWriter& writer_ = instance_->StartPayloadWrite();
    WriteParams(writer_, params_);
    DCHECK(writer_.size() == size_);
    raw::cobalt_runtime_run_vi(*instance_, id_, static_cast<uint32_t>(size_));
    DCHECK(!env_ || instance_->EndExport());
    return;
  }
  // It does not fit: take writes it, during the call. The callback has the
  // address of `params_`: the env drops it below, before `params_` is gone.
  instance_->KeepPayloadForTake(
      size_,
      base::BindOnce(
          [](const CobaltDrmServerCertificateUpdatedCallbackParams_* value_,
             PayloadWriter& writer_) { WriteParams(writer_, *value_); },
          base::Unretained(&params_)));
  raw::cobalt_runtime_run_vi(*instance_, id_, static_cast<uint32_t>(size_));
  // The env drops a payload that the guest did not take. A dead instance
  // has done so already (Fault()).
  if (env_) {
    instance_->ClearPayload();
  }
  DCHECK(!env_ || instance_->EndExport());
}

// The parameters of RunCobaltDrmSessionClosedCallback(), as host code passes
// them.
struct CobaltDrmSessionClosedCallbackParams_ {
  CobaltRuntimeHandle drm_system;
  base::span<const uint8_t> session_id;
};
// The header of its payload: the parameters, as they are in the guest's
// memory.
struct CobaltDrmSessionClosedCallbackHeader_ {
  CobaltRuntimeHandle drm_system;
  guest::span<const uint8_t> session_id;
};
static_assert(sizeof(CobaltDrmSessionClosedCallbackHeader_) == 12 &&
              alignof(CobaltDrmSessionClosedCallbackHeader_) == 4);

// The size of the payload: the header, and the data.
size_t PayloadSize(const CobaltDrmSessionClosedCallbackParams_& value) {
  size_t size_ = PayloadAlign(sizeof(CobaltDrmSessionClosedCallbackHeader_));
  size_ += PayloadAlign(value.session_id.size_bytes());
  return size_;
}

// Writes the parameters into a payload. It makes room for the header, which
// is the first thing in the payload, and then does what WriteStruct() does
// for a struct: it fills the header, with its data after it, and writes it.
void WriteParams(PayloadWriter& writer,
                 const CobaltDrmSessionClosedCallbackParams_& value) {
  CobaltDrmSessionClosedCallbackHeader_ header_;
  const uint32_t header_address_ = writer.Reserve(sizeof(header_));
  header_.drm_system = value.drm_system;
  header_.session_id = {
      writer.Append(value.session_id.data(), value.session_id.size_bytes()),
      static_cast<uint32_t>(value.session_id.size())};
  writer.Write(header_address_, header_);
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
  const CobaltDrmSessionClosedCallbackParams_ params_{drm_system, session_id};
  const size_t size_ = PayloadSize(params_);
  if (size_ <= instance_->payload_capacity()) {
    // The payload fits the guest's buffer: it is written there now, and the
    // guest calls no take.
    PayloadWriter& writer_ = instance_->StartPayloadWrite();
    WriteParams(writer_, params_);
    DCHECK(writer_.size() == size_);
    raw::cobalt_runtime_run_vi(*instance_, id_, static_cast<uint32_t>(size_));
    DCHECK(!env_ || instance_->EndExport());
    return;
  }
  // It does not fit: take writes it, during the call. The callback has the
  // address of `params_`: the env drops it below, before `params_` is gone.
  instance_->KeepPayloadForTake(
      size_, base::BindOnce(
                 [](const CobaltDrmSessionClosedCallbackParams_* value_,
                    PayloadWriter& writer_) { WriteParams(writer_, *value_); },
                 base::Unretained(&params_)));
  raw::cobalt_runtime_run_vi(*instance_, id_, static_cast<uint32_t>(size_));
  // The env drops a payload that the guest did not take. A dead instance
  // has done so already (Fault()).
  if (env_) {
    instance_->ClearPayload();
  }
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
