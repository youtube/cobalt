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

//! Generated from buffer_store.widl. The API of the interface `buffer_store`,
//! for app code.
//!
//! To change this file, change the IDL file and run
//! cobalt/wasm/tools/regen.py.

// Host-managed byte buffer stores for keeping large data (such as media
// samples) outside guest linear memory. Buffers are added via add_buffers()
// and referenced by BufferId in player::write_audio_samples() and
// player::write_video_samples(); a buffer may be submitted multiple times and
// to multiple players.
//
// Imports with an invalid `buffer_store` handle are no-ops and return 0.

use crate::buffer_store_glue;
use crate::runtime::CobaltRuntimeHandle;

// Identifier for a buffer within its store (not a Handle, and meaningless to
// other stores). Removed IDs are not reused for at least 4,095 insertions in
// the same slot.
pub type CobaltBufferStoreBufferId = u32;

// Sentinel value that never refers to a valid buffer.
pub const COBALT_BUFFER_STORE_INVALID_BUFFER_ID: u32 = 0;

// Input buffer passed to add_buffers().
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct CobaltBufferStoreBuffer<'a> {
    // Buffer bytes. Copied during add_buffers(), so the caller may free the
    // source memory once the call returns.
    pub data: &'a [u8],
}

// Imports: app code calls these.

// Creates a buffer store holding at most `max_size` bytes and 1,048,576
// buffers. Returns 0 if `max_size` <= 0. The app chooses `max_size`: the host
// does not check it against the platform's buffer budgets, which the app can
// get from media::get_audio_buffer_budget() and
// media::get_video_buffer_budget().
// MODULE_IMPORT Handle create(int32_t max_size);
#[inline]
pub fn cobalt_buffer_store_create(max_size: i32) -> CobaltRuntimeHandle {
    buffer_store_glue::cobalt_buffer_store_create(max_size)
}

// Destroys `buffer_store` and all its buffers, invalidating the handle.
// Players using this store finish playing already-written samples, but
// subsequent writes will fail.
// MODULE_IMPORT void destroy(Handle buffer_store);
#[inline]
pub fn cobalt_buffer_store_destroy(buffer_store: CobaltRuntimeHandle) {
    buffer_store_glue::cobalt_buffer_store_destroy(buffer_store)
}

// Copies `buffers` into `buffer_store` and writes their assigned IDs into
// `ids` in order. Returns the number of buffers added (from index 0). Stops
// early if `ids` runs out of space, the store reaches `max_size` or 1,048,576
// buffers, or a buffer is empty.
// MODULE_IMPORT uint32_t add_buffers(Handle buffer_store,
//                                    ARRAY(Buffer) buffers,
//                                    ARRAY(BufferId)* ids);
#[inline]
pub fn cobalt_buffer_store_add_buffers(
    buffer_store: CobaltRuntimeHandle,
    buffers: &[CobaltBufferStoreBuffer<'_>],
    ids: &mut [CobaltBufferStoreBufferId],
) -> u32 {
    buffer_store_glue::cobalt_buffer_store_add_buffers(buffer_store, buffers, ids)
}

// Removes the given buffers from `buffer_store`, invalidating their IDs and
// reclaiming their byte count. Players already holding a buffer continue
// playing it. Unknown IDs are ignored.
// MODULE_IMPORT void remove_buffers(Handle buffer_store,
//                                   ARRAY(BufferId) buffers);
#[inline]
pub fn cobalt_buffer_store_remove_buffers(
    buffer_store: CobaltRuntimeHandle,
    buffers: &[CobaltBufferStoreBufferId],
) {
    buffer_store_glue::cobalt_buffer_store_remove_buffers(buffer_store, buffers)
}

// Returns the total bytes currently stored in `buffer_store`. Remaining
// capacity is `max_size` minus this value (up to 1,048,576 buffers).
// MODULE_IMPORT int32_t get_bytes_in_use(Handle buffer_store);
#[inline]
pub fn cobalt_buffer_store_get_bytes_in_use(buffer_store: CobaltRuntimeHandle) -> i32 {
    buffer_store_glue::cobalt_buffer_store_get_bytes_in_use(buffer_store)
}
