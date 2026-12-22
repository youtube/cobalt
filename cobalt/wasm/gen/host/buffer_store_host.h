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

// Generated from buffer_store.widl. The host API of the interface
// `buffer_store`: its constants and types, and the functions that host code
// implements (imports) and calls (exports). Do not edit.
//
// Host-managed byte buffer stores for keeping large data (such as media
// samples) outside guest linear memory. Buffers are added via add_buffers()
// and referenced by BufferId in player::write_audio_samples() and
// player::write_video_samples(); a buffer may be submitted multiple times and
// to multiple players.
//
// Imports with an invalid `buffer_store` handle are no-ops and return 0.
//
// To change this file, change the IDL file and run
// cobalt/wasm/tools/regen.py.

#ifndef COBALT_WASM_GEN_HOST_BUFFER_STORE_HOST_H_
#define COBALT_WASM_GEN_HOST_BUFFER_STORE_HOST_H_

#include <stddef.h>
#include <stdint.h>

#include "base/containers/span.h"
#include "cobalt/wasm/gen/host/runtime_host.h"
#include "cobalt/wasm/host/core/guest.h"
#include "cobalt/wasm/host/core/wasm_env.h"

namespace cobalt::wasm {

// Identifier for a buffer within its store (not a Handle, and meaningless to
// other stores). Removed IDs are not reused for at least 4,095 insertions in
// the same slot.
using CobaltBufferStoreBufferId = uint32_t;

// Sentinel value that never refers to a valid buffer.
inline constexpr uint32_t COBALT_BUFFER_STORE_INVALID_BUFFER_ID = 0;

// Input buffer passed to add_buffers().
struct CobaltBufferStoreBuffer {
  // Buffer bytes. Copied during add_buffers(), so the caller may free the
  // source memory once the call returns.
  base::span<const uint8_t> data;
};

namespace guest {

// `CobaltBufferStoreBuffer` as it is in the guest's memory and in a payload.
struct CobaltBufferStoreBuffer {
  guest::span<const uint8_t> data;
};
static_assert(sizeof(CobaltBufferStoreBuffer) == 8 &&
              alignof(CobaltBufferStoreBuffer) == 4);
static_assert(offsetof(CobaltBufferStoreBuffer, data) == 0);

}  // namespace guest

// Imports: the host implements these.

// Creates a buffer store holding at most `max_size` bytes and 1,048,576
// buffers. Returns 0 if `max_size` <= 0. The app chooses `max_size`: the host
// does not check it against the platform's buffer budgets, which the app can
// get from media::get_audio_buffer_budget() and
// media::get_video_buffer_budget().
// MODULE_IMPORT Handle create(int32_t max_size);
CobaltRuntimeHandle cobalt_buffer_store_create(const WasmEnvPtr& env,
                                               int32_t max_size);

// Destroys `buffer_store` and all its buffers, invalidating the handle.
// Players using this store finish playing already-written samples, but
// subsequent writes will fail.
// MODULE_IMPORT void destroy(Handle buffer_store);
void cobalt_buffer_store_destroy(const WasmEnvPtr& env,
                                 CobaltRuntimeHandle buffer_store);

// Copies `buffers` into `buffer_store` and writes their assigned IDs into
// `ids` in order. Returns the number of buffers added (from index 0). Stops
// early if `ids` runs out of space, the store reaches `max_size` or 1,048,576
// buffers, or a buffer is empty.
// MODULE_IMPORT uint32_t add_buffers(Handle buffer_store,
//                                    ARRAY(Buffer) buffers,
//                                    ARRAY(BufferId)* ids);
uint32_t cobalt_buffer_store_add_buffers(
    const WasmEnvPtr& env,
    CobaltRuntimeHandle buffer_store,
    base::span<const guest::CobaltBufferStoreBuffer> buffers,
    base::span<CobaltBufferStoreBufferId> ids);

// Removes the given buffers from `buffer_store`, invalidating their IDs and
// reclaiming their byte count. Players already holding a buffer continue
// playing it. Unknown IDs are ignored.
// MODULE_IMPORT void remove_buffers(Handle buffer_store,
//                                   ARRAY(BufferId) buffers);
void cobalt_buffer_store_remove_buffers(
    const WasmEnvPtr& env,
    CobaltRuntimeHandle buffer_store,
    base::span<const CobaltBufferStoreBufferId> buffers);

// Returns the total bytes currently stored in `buffer_store`. Remaining
// capacity is `max_size` minus this value (up to 1,048,576 buffers).
// MODULE_IMPORT int32_t get_bytes_in_use(Handle buffer_store);
int32_t cobalt_buffer_store_get_bytes_in_use(const WasmEnvPtr& env,
                                             CobaltRuntimeHandle buffer_store);

}  // namespace cobalt::wasm

#endif  // COBALT_WASM_GEN_HOST_BUFFER_STORE_HOST_H_
