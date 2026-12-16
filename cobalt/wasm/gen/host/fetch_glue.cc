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

// Generated from fetch.widl. The glue of the interface `fetch`: the code
// between the raw functions (`fetch_raw.h`) and the functions of host code
// (`fetch_host.h`). Do not edit.
//
// To change this file, change the IDL file and run
// cobalt/wasm/tools/regen.py.

#include <stddef.h>
#include <string.h>

#include "base/functional/bind.h"
#include "cobalt/wasm/gen/host/fetch_host.h"
#include "cobalt/wasm/gen/host/fetch_raw.h"
#include "cobalt/wasm/gen/host/runtime_raw.h"
#include "cobalt/wasm/host/core/guest_memory.h"
#include "cobalt/wasm/host/core/payload.h"
#include "cobalt/wasm/host/core/wasm_env.h"
#include "cobalt/wasm/host/core/wire.h"

namespace cobalt::wasm {

namespace {

bool GuestValue(WasmEnv& env, uint32_t address, CobaltFetchHeader* out) {
  const wire::CobaltFetchHeader* in_;
  if (!GuestValue(env, address, &in_)) {
    return false;
  }
  if (!GuestString(env, in_->name.address, in_->name.count, &out->name)) {
    return false;
  }
  if (!GuestString(env, in_->value.address, in_->value.count, &out->value)) {
    return false;
  }
  return true;
}

bool GuestValue(WasmEnv& env, uint32_t address, CobaltFetchRequest* out) {
  const wire::CobaltFetchRequest* in_;
  if (!GuestValue(env, address, &in_)) {
    return false;
  }
  if (!GuestString(env, in_->url.address, in_->url.count, &out->url)) {
    return false;
  }
  out->method = in_->method;
  base::span<const wire::CobaltFetchHeader> headers_wire_;
  if (!GuestArray(env, in_->headers.address, in_->headers.count,
                  &headers_wire_)) {
    return false;
  }
  auto* headers_data_ =
      static_cast<CobaltFetchHeader*>(env.import_arena().Allocate(
          headers_wire_.size() * sizeof(CobaltFetchHeader)));
  base::span<CobaltFetchHeader> headers_ = UNSAFE_BUFFERS(
      base::span<CobaltFetchHeader>(headers_data_, headers_wire_.size()));
  for (uint32_t i0_ = 0; i0_ < headers_wire_.size(); ++i0_) {
    if (!GuestValue(
            env, in_->headers.address + i0_ * sizeof(wire::CobaltFetchHeader),
            &headers_[i0_])) {
      return false;
    }
  }
  out->headers = headers_;
  if (!GuestArray(env, in_->body.address, in_->body.count, &out->body)) {
    return false;
  }
  out->credentials = in_->credentials;
  out->cache = in_->cache;
  out->priority = in_->priority;
  out->referrer_policy = in_->referrer_policy;
  return true;
}

wire::CobaltFetchHeader ToWire(Payload& payload,
                               const CobaltFetchHeader& value) {
  wire::CobaltFetchHeader wire_;
  UNSAFE_BUFFERS(memset(&wire_, 0, sizeof(wire_)));
  wire_.name = payload.AppendString(value.name);
  wire_.value = payload.AppendString(value.value);
  return wire_;
}

// typedef void ResponseCallback(int32_t status, ARRAY(Header) headers);
void RunCobaltFetchResponseCallback(
    const WasmEnvPtr& env_,
    uint32_t id_,
    int32_t status,
    base::span<const CobaltFetchHeader> headers) {
  WasmEnv* instance_ = env_.get();
  if (!instance_) {
    return;
  }
  auto export_scope_ = instance_->BeginExport();
  struct Header_ {
    int32_t status;
    wire::Pair headers;
  };
  static_assert(sizeof(Header_) == 12 && alignof(Header_) == 4);
  Payload& payload_ = instance_->export_payload();
  auto* header_ =
      static_cast<Header_*>(payload_.AllocateHeader(sizeof(Header_)));
  header_->status = status;
  auto* headers_ = static_cast<wire::CobaltFetchHeader*>(payload_.AllocateArray(
      headers.size(), sizeof(wire::CobaltFetchHeader), &header_->headers));
  for (size_t i0_ = 0; i0_ < headers.size(); ++i0_) {
    UNSAFE_BUFFERS(headers_[i0_]) = ToWire(payload_, headers[i0_]);
  }
  raw::cobalt_runtime_run_vi(*instance_, id_, payload_.size());
}

// typedef void ReadableCallback();
void RunCobaltFetchReadableCallback(const WasmEnvPtr& env_, uint32_t id_) {
  WasmEnv* instance_ = env_.get();
  if (!instance_) {
    return;
  }
  auto export_scope_ = instance_->BeginExport();
  raw::cobalt_runtime_run_v(*instance_, id_);
}

// typedef void ErrorCallback(int32_t error);
void RunCobaltFetchErrorCallback(const WasmEnvPtr& env_,
                                 uint32_t id_,
                                 int32_t error) {
  WasmEnv* instance_ = env_.get();
  if (!instance_) {
    return;
  }
  auto export_scope_ = instance_->BeginExport();
  raw::cobalt_runtime_run_vi(*instance_, id_, error);
}

}  // namespace

namespace raw {

// MODULE_IMPORT Handle start(Request request,
//                            ResponseCallback response_callback,
//                            ReadableCallback readable_callback,
//                            ErrorCallback error_callback);
uint32_t cobalt_fetch_start(WasmEnv& env,
                            uint32_t request,
                            uint32_t response_callback,
                            uint32_t readable_callback,
                            uint32_t error_callback) {
  auto import_scope_ = env.BeginImport();
  CobaltFetchRequest request_;
  if (!GuestValue(env, request, &request_)) {
    return 0;
  }
  return cobalt::wasm::cobalt_fetch_start(
      env.GetWeakPtr(), request_,
      base::BindRepeating(&RunCobaltFetchResponseCallback, env.GetWeakPtr(),
                          response_callback),
      base::BindRepeating(&RunCobaltFetchReadableCallback, env.GetWeakPtr(),
                          readable_callback),
      base::BindRepeating(&RunCobaltFetchErrorCallback, env.GetWeakPtr(),
                          error_callback));
}

// MODULE_IMPORT int32_t read(Handle request, ARRAY(uint8_t)* data);
uint32_t cobalt_fetch_read(WasmEnv& env,
                           uint32_t request,
                           uint32_t data,
                           uint32_t data_count) {
  auto import_scope_ = env.BeginImport();
  base::span<uint8_t> data_;
  if (!GuestArray(env, data, data_count, &data_)) {
    return 0;
  }
  return cobalt::wasm::cobalt_fetch_read(env.GetWeakPtr(), request, data_);
}

// MODULE_IMPORT void close(Handle request);
void cobalt_fetch_close(WasmEnv& env, uint32_t request) {
  auto import_scope_ = env.BeginImport();
  cobalt::wasm::cobalt_fetch_close(env.GetWeakPtr(), request);
}

}  // namespace raw

}  // namespace cobalt::wasm
