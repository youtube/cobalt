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

//! Generated from fetch.widl. The glue of the interface `fetch`: the code
//! between the API (`fetch.rs`) and the raw ABI (`fetch_raw.rs`).
//!
//! To change this file, change the IDL file and run
//! cobalt/wasm/tools/regen.py.

use crate::fetch::{
    CobaltFetchErrorCallback, CobaltFetchHeader, CobaltFetchReadableCallback, CobaltFetchRequest,
    CobaltFetchResponseCallback,
};
use crate::fetch_raw;
use crate::payload::Payload;
use crate::runtime::{CobaltRuntimeErrorMessage, CobaltRuntimeHandle};
use crate::runtime_glue;

// ---- Callback types ----

// typedef void ResponseCallback(int32_t status, ARRAY(Header) headers);
pub(crate) fn new_cobalt_fetch_response_callback(
    mut f_: impl FnMut(i32, &[CobaltFetchHeader<'_>]) + 'static,
) -> CobaltFetchResponseCallback {
    let run_ = move |(payload_size,): (u32,)| {
        #[repr(C)]
        struct Header_<'a> {
            status: i32,
            headers: &'a [CobaltFetchHeader<'a>],
        }
        const _: () = assert!(size_of::<Header_<'_>>() == 12 && align_of::<Header_<'_>>() == 4);
        let payload_ = Payload::take(payload_size);
        // SAFETY: `Header_` is the header of this callback type (R13.11).
        let header_ = unsafe { payload_.header::<Header_<'_>>() };
        f_(header_.status, header_.headers)
    };
    CobaltFetchResponseCallback { id: runtime_glue::CALLBACKS_VI.register(run_) }
}

impl Drop for CobaltFetchResponseCallback {
    fn drop(&mut self) {
        runtime_glue::CALLBACKS_VI.unregister(self.id);
    }
}

// typedef void ReadableCallback();
pub(crate) fn new_cobalt_fetch_readable_callback(
    mut f_: impl FnMut() + 'static,
) -> CobaltFetchReadableCallback {
    let run_ = move |()| f_();
    CobaltFetchReadableCallback { id: runtime_glue::CALLBACKS_V.register(run_) }
}

impl Drop for CobaltFetchReadableCallback {
    fn drop(&mut self) {
        runtime_glue::CALLBACKS_V.unregister(self.id);
    }
}

// typedef void ErrorCallback(int32_t error);
pub(crate) fn new_cobalt_fetch_error_callback(
    mut f_: impl FnMut(i32) + 'static,
) -> CobaltFetchErrorCallback {
    let run_ = move |(error,): (u32,)| f_(error as i32);
    CobaltFetchErrorCallback { id: runtime_glue::CALLBACKS_VI.register(run_) }
}

impl Drop for CobaltFetchErrorCallback {
    fn drop(&mut self) {
        runtime_glue::CALLBACKS_VI.unregister(self.id);
    }
}

// ---- Imports ----

// MODULE_IMPORT Handle start(Request request,
//                            ResponseCallback response_callback,
//                            ReadableCallback readable_callback,
//                            ErrorCallback error_callback,
//                            ErrorMessage* error_message);
#[inline]
pub(crate) fn cobalt_fetch_start(
    request: &CobaltFetchRequest<'_>,
    response_callback: &CobaltFetchResponseCallback,
    readable_callback: &CobaltFetchReadableCallback,
    error_callback: &CobaltFetchErrorCallback,
    error_message: &mut CobaltRuntimeErrorMessage,
) -> CobaltRuntimeHandle {
    // SAFETY: the addresses are valid for the call (R12.4, R12.5, R12.6).
    unsafe {
        fetch_raw::cobalt_fetch_start(
            request as *const CobaltFetchRequest<'_> as u32,
            response_callback.id,
            readable_callback.id,
            error_callback.id,
            error_message as *mut CobaltRuntimeErrorMessage as u32,
        )
    }
}

// MODULE_IMPORT int32_t read(Handle request, ARRAY(uint8_t)* data);
#[inline]
pub(crate) fn cobalt_fetch_read(request: CobaltRuntimeHandle, data: &mut [u8]) -> i32 {
    // SAFETY: the addresses are valid for the call (R12.5, R12.7).
    let result_ = unsafe {
        fetch_raw::cobalt_fetch_read(request, data.as_mut_ptr() as u32, data.len() as u32)
    };
    result_ as i32
}

// MODULE_IMPORT void close(Handle request);
#[inline]
pub(crate) fn cobalt_fetch_close(request: CobaltRuntimeHandle) {
    unsafe { fetch_raw::cobalt_fetch_close(request) }
}
