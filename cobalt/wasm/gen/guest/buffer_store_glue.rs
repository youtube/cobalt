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

//! Generated from buffer_store.widl. The glue of the interface
//! `buffer_store`: the code between the API (`buffer_store.rs`) and the raw
//! ABI (`buffer_store_raw.rs`).
//!
//! To change this file, change the IDL file and run
//! cobalt/wasm/tools/regen.py.

use crate::buffer_store::{CobaltBufferStoreBuffer, CobaltBufferStoreBufferId};
use crate::buffer_store_raw;
use crate::payload::Payload;
use crate::runtime::CobaltRuntimeHandle;

// ---- Indirect structs: resolved in a payload ----

impl CobaltBufferStoreBuffer<'_> {
    /// Resolves the struct at `at_`, in place.
    ///
    /// # Safety
    /// `at_` is in `payload_`, and holds the struct as the host wrote it
    /// (R13.11): it is not resolved yet.
    #[allow(dead_code)]
    pub(crate) unsafe fn resolve(at_: *mut Self, payload_: &mut Payload) {
        // SAFETY: the caller's condition: each field is in the payload.
        unsafe {
            payload_.resolve_slice(&raw mut (*at_).data);
        }
    }
}

// ---- Imports ----

// MODULE_IMPORT Handle create(int32_t max_size);
#[inline]
pub(crate) fn cobalt_buffer_store_create(max_size: i32) -> CobaltRuntimeHandle {
    unsafe { buffer_store_raw::cobalt_buffer_store_create(max_size as u32) }
}

// MODULE_IMPORT void destroy(Handle buffer_store);
#[inline]
pub(crate) fn cobalt_buffer_store_destroy(buffer_store: CobaltRuntimeHandle) {
    unsafe { buffer_store_raw::cobalt_buffer_store_destroy(buffer_store) }
}

// MODULE_IMPORT uint32_t add_buffers(Handle buffer_store,
//                                    ARRAY(Buffer) buffers,
//                                    ARRAY(BufferId)* ids);
#[inline]
pub(crate) fn cobalt_buffer_store_add_buffers(
    buffer_store: CobaltRuntimeHandle,
    buffers: &[CobaltBufferStoreBuffer<'_>],
    ids: &mut [CobaltBufferStoreBufferId],
) -> u32 {
    // SAFETY: the addresses are valid for the call (R12.4, R12.5, R12.7).
    unsafe {
        buffer_store_raw::cobalt_buffer_store_add_buffers(
            buffer_store,
            buffers.as_ptr() as u32,
            buffers.len() as u32,
            ids.as_mut_ptr() as u32,
            ids.len() as u32,
        )
    }
}

// MODULE_IMPORT void remove_buffers(Handle buffer_store,
//                                   ARRAY(BufferId) buffers);
#[inline]
pub(crate) fn cobalt_buffer_store_remove_buffers(
    buffer_store: CobaltRuntimeHandle,
    buffers: &[CobaltBufferStoreBufferId],
) {
    // SAFETY: the addresses are valid for the call (R12.4, R12.5).
    unsafe {
        buffer_store_raw::cobalt_buffer_store_remove_buffers(
            buffer_store,
            buffers.as_ptr() as u32,
            buffers.len() as u32,
        )
    }
}

// MODULE_IMPORT int32_t get_bytes_in_use(Handle buffer_store);
#[inline]
pub(crate) fn cobalt_buffer_store_get_bytes_in_use(buffer_store: CobaltRuntimeHandle) -> i32 {
    let result_ = unsafe { buffer_store_raw::cobalt_buffer_store_get_bytes_in_use(buffer_store) };
    result_ as i32
}
