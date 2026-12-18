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

// The host code of the interface `buffer_store` (idl/buffer_store.widl): the
// functions of its imports, which gen/host/buffer_store_host.h declares.
// Each finds the BufferStore of the guest's handle, and calls the function
// of the same name on it: the buffers are in buffer_store.cc. An import with
// a handle that is not one of a buffer store does nothing.

#include "cobalt/wasm/gen/host/buffer_store_host.h"

#include <stdint.h>

#include <memory>
#include <utility>

#include "base/containers/span.h"
#include "base/memory/weak_ptr.h"
#include "cobalt/wasm/gen/host/runtime_host.h"
#include "cobalt/wasm/host/core/wasm_env.h"
#include "cobalt/wasm/host/media/buffer_store.h"

namespace cobalt::wasm {

// The env owns the buffer store. 0 if the platform does not allow a store of
// `max_size` bytes: the object is destroyed here.
CobaltRuntimeHandle cobalt_buffer_store_create(const WasmEnvPtr& env,
                                               int32_t max_size) {
  auto store = std::make_unique<BufferStore>(max_size);
  if (!store->is_valid()) {
    return COBALT_RUNTIME_INVALID_HANDLE;
  }
  return env->AddResource(std::move(store));
}

// Does nothing if `store_handle` is not the handle of a buffer store.
void cobalt_buffer_store_destroy(const WasmEnvPtr& env,
                                 CobaltRuntimeHandle store_handle) {
  env->RemoveResource(store_handle, BufferStore::kType);
}

uint32_t cobalt_buffer_store_add_buffers(
    const WasmEnvPtr& env,
    CobaltRuntimeHandle store_handle,
    base::span<const guest::CobaltBufferStoreBuffer> buffers,
    base::span<CobaltBufferStoreBufferId> ids) {
  const base::WeakPtr<BufferStore> store =
      BufferStore::GetBufferStore(*env, store_handle);
  return store ? store->AddBuffers(buffers, ids) : 0;
}

void cobalt_buffer_store_remove_buffers(
    const WasmEnvPtr& env,
    CobaltRuntimeHandle store_handle,
    base::span<const CobaltBufferStoreBufferId> buffers) {
  const base::WeakPtr<BufferStore> store =
      BufferStore::GetBufferStore(*env, store_handle);
  if (store) {
    store->RemoveBuffers(buffers);
  }
}

int32_t cobalt_buffer_store_get_bytes_in_use(const WasmEnvPtr& env,
                                             CobaltRuntimeHandle store_handle) {
  const base::WeakPtr<BufferStore> store =
      BufferStore::GetBufferStore(*env, store_handle);
  return store ? store->GetBytesInUse() : 0;
}

}  // namespace cobalt::wasm
