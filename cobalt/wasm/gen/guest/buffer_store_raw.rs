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

//! Generated from buffer_store.widl. The raw ABI of the interface
//! `buffer_store` (Part III): Wasm values and layouts only.
//!
//! To change this file, change the IDL file and run
//! cobalt/wasm/tools/regen.py.

use core::mem::offset_of;

use crate::buffer_store::CobaltBufferStoreBuffer;
use crate::wire::assert_slice_layout;

// Layouts of the structs: the size, the alignment, where each field is, and
// that an array of the struct is passed as an address and a count
// (`wire.rs`).
const _: () = {
    assert!(
        size_of::<CobaltBufferStoreBuffer>() == 8 && align_of::<CobaltBufferStoreBuffer>() == 4
    );
    assert!(offset_of!(CobaltBufferStoreBuffer, data) == 0);
    assert_slice_layout::<CobaltBufferStoreBuffer>(&[]);
};

// Imports: the Wasm imports of the guest module.
#[link(wasm_import_module = "cobalt_buffer_store")]
unsafe extern "C" {
    #[link_name = "create"]
    pub(crate) fn cobalt_buffer_store_create(max_size: u32) -> u32;
    #[link_name = "destroy"]
    pub(crate) fn cobalt_buffer_store_destroy(buffer_store: u32);
    #[link_name = "add_buffers"]
    pub(crate) fn cobalt_buffer_store_add_buffers(
        buffer_store: u32,
        buffers: u32,
        buffers_count: u32,
        ids: u32,
        ids_count: u32,
    ) -> u32;
    #[link_name = "remove_buffers"]
    pub(crate) fn cobalt_buffer_store_remove_buffers(
        buffer_store: u32,
        buffers: u32,
        buffers_count: u32,
    );
    #[link_name = "get_bytes_in_use"]
    pub(crate) fn cobalt_buffer_store_get_bytes_in_use(buffer_store: u32) -> u32;
}
