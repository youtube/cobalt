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

#include "base/check.h"
#include "base/functional/bind.h"
#include "cobalt/wasm/gen/host/fetch_host.h"
#include "cobalt/wasm/gen/host/fetch_raw.h"
#include "cobalt/wasm/gen/host/runtime_raw.h"
#include "cobalt/wasm/host/core/guest.h"
#include "cobalt/wasm/host/core/payload.h"
#include "cobalt/wasm/host/core/wasm_env.h"

namespace cobalt::wasm {

namespace {

// The bytes that `value` needs in the data of a payload.
size_t DataSize(const CobaltFetchHeader& value) {
  size_t size_ = 0;
  size_ += PayloadAlign(value.name.size());
  size_ += PayloadAlign(value.value.size());
  return size_;
}

// Writes `value` at `address`, which is in the guest's memory and in a
// payload, and its data at the end of that payload.
void WriteStruct(PayloadWriter& writer,
                 uint32_t address,
                 const CobaltFetchHeader& value) {
  guest::CobaltFetchHeader guest_;
  guest_.name = {writer.AppendString(value.name),
                 static_cast<uint32_t>(value.name.size())};
  guest_.value = {writer.AppendString(value.value),
                  static_cast<uint32_t>(value.value.size())};
  writer.Write(address, guest_);
}

// The parameters of RunCobaltFetchResponseCallback(), as host code passes
// them.
struct CobaltFetchResponseCallbackParams_ {
  int32_t status;
  base::span<const CobaltFetchHeader> headers;
};
// The header of its payload: the parameters, as they are in the guest's
// memory.
struct CobaltFetchResponseCallbackHeader_ {
  int32_t status;
  guest::span<const guest::CobaltFetchHeader> headers;
};
static_assert(sizeof(CobaltFetchResponseCallbackHeader_) == 12 &&
              alignof(CobaltFetchResponseCallbackHeader_) == 4);

// The size of the payload: the header, and the data.
size_t PayloadSize(const CobaltFetchResponseCallbackParams_& value) {
  size_t size_ = PayloadAlign(sizeof(CobaltFetchResponseCallbackHeader_));
  size_ +=
      PayloadAlign(value.headers.size() * sizeof(guest::CobaltFetchHeader));
  for (const auto& e0_ : value.headers) {
    size_ += DataSize(e0_);
  }
  return size_;
}

// Writes the parameters into a payload. It makes room for the header, which
// is the first thing in the payload, and then does what WriteStruct() does
// for a struct: it fills the header, with its data after it, and writes it.
void WriteParams(PayloadWriter& writer,
                 const CobaltFetchResponseCallbackParams_& value) {
  CobaltFetchResponseCallbackHeader_ header_;
  const uint32_t header_address_ = writer.Reserve(sizeof(header_));
  header_.status = value.status;
  const uint32_t headers_ =
      writer.Reserve(value.headers.size() * sizeof(guest::CobaltFetchHeader));
  for (uint32_t i0_ = 0; i0_ < value.headers.size(); ++i0_) {
    WriteStruct(writer,
                headers_ + i0_ * uint32_t{sizeof(guest::CobaltFetchHeader)},
                value.headers[i0_]);
  }
  header_.headers = {headers_, static_cast<uint32_t>(value.headers.size())};
  writer.Write(header_address_, header_);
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
  DCHECK(instance_->BeginExport());
  const CobaltFetchResponseCallbackParams_ params_{status, headers};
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
                 [](const CobaltFetchResponseCallbackParams_* value_,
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

// typedef void ReadableCallback();
void RunCobaltFetchReadableCallback(const WasmEnvPtr& env_, uint32_t id_) {
  WasmEnv* instance_ = env_.get();
  if (!instance_) {
    return;
  }
  DCHECK(instance_->BeginExport());
  raw::cobalt_runtime_run_v(*instance_, id_);
  DCHECK(!env_ || instance_->EndExport());
}

// typedef void ErrorCallback(int32_t error);
void RunCobaltFetchErrorCallback(const WasmEnvPtr& env_,
                                 uint32_t id_,
                                 int32_t error) {
  WasmEnv* instance_ = env_.get();
  if (!instance_) {
    return;
  }
  DCHECK(instance_->BeginExport());
  raw::cobalt_runtime_run_vi(*instance_, id_, error);
  DCHECK(!env_ || instance_->EndExport());
}

}  // namespace

namespace raw {

// MODULE_IMPORT Handle start(Request request,
//                            ResponseCallback response_callback,
//                            ReadableCallback readable_callback,
//                            ErrorCallback error_callback,
//                            ErrorMessage* error_message);
uint32_t cobalt_fetch_start(WasmEnv& env,
                            uint32_t request,
                            uint32_t response_callback,
                            uint32_t readable_callback,
                            uint32_t error_callback,
                            uint32_t error_message) {
  DCHECK(env.BeginImport());
  const guest::CobaltFetchRequest* request_ =
      env.GuestValue<const guest::CobaltFetchRequest>(request);
  CobaltRuntimeErrorMessage* error_message_ =
      env.GuestValue<CobaltRuntimeErrorMessage>(error_message);
  if (env.is_dead()) {
    return 0;
  }
  const CobaltRuntimeHandle result_ = cobalt::wasm::cobalt_fetch_start(
      env.GetWeakPtr(), *request_,
      base::BindRepeating(&RunCobaltFetchResponseCallback, env.GetWeakPtr(),
                          response_callback),
      base::BindRepeating(&RunCobaltFetchReadableCallback, env.GetWeakPtr(),
                          readable_callback),
      base::BindRepeating(&RunCobaltFetchErrorCallback, env.GetWeakPtr(),
                          error_callback),
      error_message_);
  DCHECK(env.EndImport());
  return result_;
}

// MODULE_IMPORT int32_t read(Handle request, ARRAY(uint8_t)* data);
uint32_t cobalt_fetch_read(WasmEnv& env,
                           uint32_t request,
                           uint32_t data,
                           uint32_t data_count) {
  DCHECK(env.BeginImport());
  const base::span<uint8_t> data_ = env.GuestArray<uint8_t>(data, data_count);
  if (env.is_dead()) {
    return 0;
  }
  const int32_t result_ =
      cobalt::wasm::cobalt_fetch_read(env.GetWeakPtr(), request, data_);
  DCHECK(env.EndImport());
  return result_;
}

// MODULE_IMPORT void close(Handle request);
void cobalt_fetch_close(WasmEnv& env, uint32_t request) {
  DCHECK(env.BeginImport());
  cobalt::wasm::cobalt_fetch_close(env.GetWeakPtr(), request);
  DCHECK(env.EndImport());
}

}  // namespace raw

}  // namespace cobalt::wasm
