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

// Stubs of the imports of the interface `buffer_store`
// (idl/buffer_store.widl), for a build that has no Starboard media:
// `use_starboard_media` is false. With Starboard media,
// host/media/buffer_store_host.cc has the host code of the interface, and
// this file is not built. Each stub logs once that it is not implemented. No
// buffer store is made: create() gives the handle 0, and no buffer is added.

#include <stdint.h>

#include "base/containers/span.h"
#include "base/notimplemented.h"
#include "cobalt/wasm/gen/host/buffer_store_host.h"
#include "cobalt/wasm/gen/host/runtime_host.h"
#include "cobalt/wasm/host/core/wasm_env.h"

namespace cobalt::wasm {

// COBALT_RUNTIME_INVALID_HANDLE is not the handle of a buffer store: the
// platform does not allow this one.
CobaltRuntimeHandle cobalt_buffer_store_create(const WasmEnvPtr& env,
                                               int32_t max_size) {
  NOTIMPLEMENTED_LOG_ONCE();
  return COBALT_RUNTIME_INVALID_HANDLE;
}

void cobalt_buffer_store_destroy(const WasmEnvPtr& env,
                                 CobaltRuntimeHandle buffer_store) {
  NOTIMPLEMENTED_LOG_ONCE();
}

// 0: no buffer is added, and `ids` is left as it is.
uint32_t cobalt_buffer_store_add_buffers(
    const WasmEnvPtr& env,
    CobaltRuntimeHandle buffer_store,
    base::span<const guest::CobaltBufferStoreBuffer> buffers,
    base::span<CobaltBufferStoreBufferId> ids) {
  NOTIMPLEMENTED_LOG_ONCE();
  return 0;
}

void cobalt_buffer_store_remove_buffers(
    const WasmEnvPtr& env,
    CobaltRuntimeHandle buffer_store,
    base::span<const CobaltBufferStoreBufferId> buffers) {
  NOTIMPLEMENTED_LOG_ONCE();
}

// 0: no buffer is in a store.
int32_t cobalt_buffer_store_get_bytes_in_use(const WasmEnvPtr& env,
                                             CobaltRuntimeHandle buffer_store) {
  NOTIMPLEMENTED_LOG_ONCE();
  return 0;
}

}  // namespace cobalt::wasm
