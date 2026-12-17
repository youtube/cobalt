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

// Generated from buffer_store.widl. The glue of the interface `buffer_store`:
// the code between the raw functions (`buffer_store_raw.h`) and the functions
// of host code (`buffer_store_host.h`). Do not edit.
//
// To change this file, change the IDL file and run
// cobalt/wasm/tools/regen.py.

#include "base/check.h"
#include "cobalt/wasm/gen/host/buffer_store_host.h"
#include "cobalt/wasm/gen/host/buffer_store_raw.h"
#include "cobalt/wasm/host/core/guest_memory.h"
#include "cobalt/wasm/host/core/wasm_env.h"

namespace cobalt::wasm {

namespace {

bool GuestValue(WasmEnv& env, uint32_t address, CobaltBufferStoreBuffer* out) {
  const wire::CobaltBufferStoreBuffer* in_;
  if (!GuestValue(env, address, &in_)) {
    return false;
  }
  if (!GuestArray(env, in_->data.address, in_->data.count, &out->data)) {
    return false;
  }
  return true;
}

}  // namespace

namespace raw {

// MODULE_IMPORT Handle create(int32_t max_size);
uint32_t cobalt_buffer_store_create(WasmEnv& env, uint32_t max_size) {
  DCHECK(env.BeginImport());
  const CobaltRuntimeHandle result_ =
      cobalt::wasm::cobalt_buffer_store_create(env.GetWeakPtr(), max_size);
  DCHECK(env.EndImport());
  return result_;
}

// MODULE_IMPORT void destroy(Handle buffer_store);
void cobalt_buffer_store_destroy(WasmEnv& env, uint32_t buffer_store) {
  DCHECK(env.BeginImport());
  cobalt::wasm::cobalt_buffer_store_destroy(env.GetWeakPtr(), buffer_store);
  DCHECK(env.EndImport());
}

// MODULE_IMPORT uint32_t add_buffers(Handle buffer_store,
//                                    ARRAY(Buffer) buffers,
//                                    ARRAY(BufferId)* ids);
uint32_t cobalt_buffer_store_add_buffers(WasmEnv& env,
                                         uint32_t buffer_store,
                                         uint32_t buffers,
                                         uint32_t buffers_count,
                                         uint32_t ids,
                                         uint32_t ids_count) {
  DCHECK(env.BeginImport());
  base::span<const wire::CobaltBufferStoreBuffer> buffers_wire_;
  if (!GuestArray(env, buffers, buffers_count, &buffers_wire_)) {
    return 0;
  }
  auto* buffers_data_ =
      static_cast<CobaltBufferStoreBuffer*>(env.import_arena().Allocate(
          buffers_wire_.size() * sizeof(CobaltBufferStoreBuffer)));
  base::span<CobaltBufferStoreBuffer> buffers_ = UNSAFE_BUFFERS(
      base::span<CobaltBufferStoreBuffer>(buffers_data_, buffers_wire_.size()));
  for (uint32_t i0_ = 0; i0_ < buffers_wire_.size(); ++i0_) {
    if (!GuestValue(env, buffers + i0_ * sizeof(wire::CobaltBufferStoreBuffer),
                    &buffers_[i0_])) {
      return 0;
    }
  }
  base::span<CobaltBufferStoreBufferId> ids_;
  if (!GuestArray(env, ids, ids_count, &ids_)) {
    return 0;
  }
  const uint32_t result_ = cobalt::wasm::cobalt_buffer_store_add_buffers(
      env.GetWeakPtr(), buffer_store, buffers_, ids_);
  DCHECK(env.EndImport());
  return result_;
}

// MODULE_IMPORT void remove_buffers(Handle buffer_store,
//                                   ARRAY(BufferId) buffers);
void cobalt_buffer_store_remove_buffers(WasmEnv& env,
                                        uint32_t buffer_store,
                                        uint32_t buffers,
                                        uint32_t buffers_count) {
  DCHECK(env.BeginImport());
  base::span<const CobaltBufferStoreBufferId> buffers_;
  if (!GuestArray(env, buffers, buffers_count, &buffers_)) {
    return;
  }
  cobalt::wasm::cobalt_buffer_store_remove_buffers(env.GetWeakPtr(),
                                                   buffer_store, buffers_);
  DCHECK(env.EndImport());
}

// MODULE_IMPORT int32_t get_bytes_in_use(Handle buffer_store);
uint32_t cobalt_buffer_store_get_bytes_in_use(WasmEnv& env,
                                              uint32_t buffer_store) {
  DCHECK(env.BeginImport());
  const int32_t result_ = cobalt::wasm::cobalt_buffer_store_get_bytes_in_use(
      env.GetWeakPtr(), buffer_store);
  DCHECK(env.EndImport());
  return result_;
}

}  // namespace raw

}  // namespace cobalt::wasm
