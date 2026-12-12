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

// Generated from buffer_store.widl. The raw ABI of the interface
// `buffer_store` (Part III): the raw function of each import and export, and
// the wire struct of each indirect struct. Do not edit.
//
// To change this file, change the IDL file and run
// cobalt/wasm/tools/regen.py.

#ifndef COBALT_WASM_GEN_HOST_BUFFER_STORE_RAW_H_
#define COBALT_WASM_GEN_HOST_BUFFER_STORE_RAW_H_

#include <stddef.h>
#include <stdint.h>

#include "cobalt/wasm/host/core/wasm_env.h"
#include "cobalt/wasm/host/core/wire.h"

namespace cobalt::wasm {

namespace wire {

struct CobaltBufferStoreBuffer {
  Pair data;
};
static_assert(sizeof(CobaltBufferStoreBuffer) == 8 &&
              alignof(CobaltBufferStoreBuffer) == 4);
static_assert(offsetof(CobaltBufferStoreBuffer, data) == 0);

}  // namespace wire

namespace raw {

// Imports: the glue defines these.
uint32_t cobalt_buffer_store_create(WasmEnv& env, uint32_t max_size);
void cobalt_buffer_store_destroy(WasmEnv& env, uint32_t buffer_store);
uint32_t cobalt_buffer_store_add_buffers(WasmEnv& env,
                                         uint32_t buffer_store,
                                         uint32_t buffers,
                                         uint32_t buffers_count,
                                         uint32_t ids,
                                         uint32_t ids_count);
void cobalt_buffer_store_remove_buffers(WasmEnv& env,
                                        uint32_t buffer_store,
                                        uint32_t buffers,
                                        uint32_t buffers_count);
uint32_t cobalt_buffer_store_get_bytes_in_use(WasmEnv& env,
                                              uint32_t buffer_store);

}  // namespace raw
}  // namespace cobalt::wasm

#endif  // COBALT_WASM_GEN_HOST_BUFFER_STORE_RAW_H_
