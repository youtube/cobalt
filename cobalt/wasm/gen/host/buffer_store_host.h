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
// Buffer stores: where the app keeps bytes in memory of the host, and not in
// its own memory. The app adds buffers to a store, and names them by their
// ids from then on. A store does not know what its buffers are for.
//
// The samples of media are kept so: the app adds the data of each sample as
// a buffer, and tells a player to play it, with write_audio_samples() and
// write_video_samples() of the interface player. A buffer can be written to
// a player more than once, and to more than one player.
//
// A buffer store is named by a handle, which create() gives.
//
// An import does nothing if its `buffer_store` is not the handle of a buffer
// store. Its result is then 0.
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

// Names a buffer of a buffer store. The store gives it when the buffer is
// added, and it means nothing to another store. It is not a Handle. The id
// of a buffer that was removed can be the id of a buffer that is added
// later: at the soonest, the 4,095th buffer that takes its place.
using CobaltBufferStoreBufferId = uint32_t;

// Not the id of a buffer.
inline constexpr uint32_t COBALT_BUFFER_STORE_INVALID_BUFFER_ID = 0;

// A buffer that the app adds.
struct CobaltBufferStoreBuffer {
  // The bytes of the buffer. The store copies them in add_buffers(): the app
  // can free its data when the call returns.
  base::span<const uint8_t> data;
};

namespace guest {

// `CobaltBufferStoreBuffer` as it is in the guest's memory and in a payload.
struct CobaltBufferStoreBuffer {
  span<const uint8_t> data;
};
static_assert(sizeof(CobaltBufferStoreBuffer) == 8 &&
              alignof(CobaltBufferStoreBuffer) == 4);
static_assert(offsetof(CobaltBufferStoreBuffer, data) == 0);

}  // namespace guest

// Imports: the host implements these.

// Makes a buffer store that holds at most `max_size` bytes, and at most
// 1,048,576 buffers. The result is 0 if `max_size` is not more than 0, or if
// the platform does not allow a store of that size: the maximum sizes of the
// stores that exist are, together, at most the buffer budget of the
// platform, for the audio and for the largest video that it can play.
// MODULE_IMPORT Handle create(int32_t max_size);
CobaltRuntimeHandle cobalt_buffer_store_create(const WasmEnvPtr& env,
                                               int32_t max_size);

// Destroys a buffer store, with its buffers: the handle is not one of a
// buffer store any more. A player that was made with the store plays the
// samples that were written to it, and no more samples can be written to it.
// MODULE_IMPORT void destroy(Handle buffer_store);
void cobalt_buffer_store_destroy(const WasmEnvPtr& env,
                                 CobaltRuntimeHandle buffer_store);

// Adds buffers to the store, which copies them. `ids` gets the id of each
// buffer that is added, in the order of `buffers`. The result is how many
// buffers were added, from the first one. It is less than the count of
// `buffers` if `ids` has no room for one more id, if the store has no room
// for the next buffer or has 1,048,576 buffers, or if the next buffer is
// empty.
// MODULE_IMPORT uint32_t add_buffers(Handle buffer_store,
//                                    ARRAY(Buffer) buffers,
//                                    ARRAY(BufferId)* ids);
uint32_t cobalt_buffer_store_add_buffers(
    const WasmEnvPtr& env,
    CobaltRuntimeHandle buffer_store,
    base::span<const guest::CobaltBufferStoreBuffer> buffers,
    base::span<CobaltBufferStoreBufferId> ids);

// Takes buffers out of the store: the app has no more use for them. Their
// ids are not the ids of buffers any more, and their bytes do not count for
// the store any more. A player that a buffer was written to still plays it.
// An id that is not the id of a buffer of the store is passed over.
// MODULE_IMPORT void remove_buffers(Handle buffer_store,
//                                   ARRAY(BufferId) buffers);
void cobalt_buffer_store_remove_buffers(
    const WasmEnvPtr& env,
    CobaltRuntimeHandle buffer_store,
    base::span<const CobaltBufferStoreBufferId> buffers);

// Gives the bytes of the buffers that are in the store. The store has room
// for a buffer that has at most `max_size` less this, if it has fewer than
// 1,048,576 buffers.
// MODULE_IMPORT int32_t get_bytes_in_use(Handle buffer_store);
int32_t cobalt_buffer_store_get_bytes_in_use(const WasmEnvPtr& env,
                                             CobaltRuntimeHandle buffer_store);

}  // namespace cobalt::wasm

#endif  // COBALT_WASM_GEN_HOST_BUFFER_STORE_HOST_H_
