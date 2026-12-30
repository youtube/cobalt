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

//! Generated from fetch.widl. The raw ABI of the interface `fetch`: Wasm
//! values and layouts only.
//!
//! To change this file, change the IDL file and run
//! cobalt/wasm/tools/regen.py.

use core::mem::offset_of;

use crate::fetch::{
    CobaltFetchCache, CobaltFetchCredentials, CobaltFetchHeader, CobaltFetchMethod,
    CobaltFetchPriority, CobaltFetchReferrerPolicy, CobaltFetchRequest,
};
use crate::wire::assert_slice_layout;

// Layouts of the structs: the size, the alignment, where each field is, and
// that an array of the struct is passed as an address and a count
// (`wire.rs`).
const _: () = {
    assert!(size_of::<CobaltFetchHeader>() == 16 && align_of::<CobaltFetchHeader>() == 4);
    assert!(offset_of!(CobaltFetchHeader, name) == 0);
    assert!(offset_of!(CobaltFetchHeader, value) == 8);
    assert_slice_layout::<CobaltFetchHeader>(&[]);
};
const _: () = {
    assert!(size_of::<CobaltFetchRequest>() == 44 && align_of::<CobaltFetchRequest>() == 4);
    assert!(offset_of!(CobaltFetchRequest, url) == 0);
    assert!(offset_of!(CobaltFetchRequest, method) == 8);
    assert!(offset_of!(CobaltFetchRequest, headers) == 12);
    assert!(offset_of!(CobaltFetchRequest, body) == 20);
    assert!(offset_of!(CobaltFetchRequest, credentials) == 28);
    assert!(offset_of!(CobaltFetchRequest, cache) == 32);
    assert!(offset_of!(CobaltFetchRequest, priority) == 36);
    assert!(offset_of!(CobaltFetchRequest, referrer_policy) == 40);
    assert_slice_layout::<CobaltFetchRequest>(&[]);
};

// The enums: an array of the enum is passed as an address and a count too.
const _: () = assert_slice_layout::<CobaltFetchMethod>(&[]);
const _: () = assert_slice_layout::<CobaltFetchCredentials>(&[]);
const _: () = assert_slice_layout::<CobaltFetchCache>(&[]);
const _: () = assert_slice_layout::<CobaltFetchPriority>(&[]);
const _: () = assert_slice_layout::<CobaltFetchReferrerPolicy>(&[]);

// Imports: the Wasm imports of the guest module.
#[link(wasm_import_module = "cobalt_fetch")]
unsafe extern "C" {
    #[link_name = "start"]
    pub(crate) fn cobalt_fetch_start(
        request: u32,
        response_callback: u32,
        readable_callback: u32,
        error_callback: u32,
        error_message: u32,
    ) -> u32;
    #[link_name = "read"]
    pub(crate) fn cobalt_fetch_read(request: u32, data: u32, data_count: u32) -> u32;
    #[link_name = "close"]
    pub(crate) fn cobalt_fetch_close(request: u32);
}
