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
    CobaltFetchCache, CobaltFetchCredentials, CobaltFetchErrorCallback, CobaltFetchHeader,
    CobaltFetchMethod, CobaltFetchPriority, CobaltFetchReadableCallback, CobaltFetchReferrerPolicy,
    CobaltFetchRequest, CobaltFetchResponseCallback,
};
use crate::fetch_raw;
use crate::panics::undeclared_enum_value;
use crate::payload::Payload;
use crate::runtime::CobaltRuntimeHandle;
use crate::runtime_glue;

// ---- Enums: a value that the host sent (R17.12) ----

impl CobaltFetchMethod {
    #[allow(dead_code)]
    pub(crate) fn from_raw(value_: u32) -> CobaltFetchMethod {
        match value_ {
            0 => CobaltFetchMethod::Get,
            1 => CobaltFetchMethod::Post,
            2 => CobaltFetchMethod::Head,
            3 => CobaltFetchMethod::Put,
            4 => CobaltFetchMethod::Delete,
            5 => CobaltFetchMethod::Patch,
            6 => CobaltFetchMethod::Options,
            _ => undeclared_enum_value("CobaltFetchMethod", value_),
        }
    }
}

impl CobaltFetchCredentials {
    #[allow(dead_code)]
    pub(crate) fn from_raw(value_: u32) -> CobaltFetchCredentials {
        match value_ {
            0 => CobaltFetchCredentials::Omit,
            1 => CobaltFetchCredentials::SameOrigin,
            2 => CobaltFetchCredentials::Include,
            _ => undeclared_enum_value("CobaltFetchCredentials", value_),
        }
    }
}

impl CobaltFetchCache {
    #[allow(dead_code)]
    pub(crate) fn from_raw(value_: u32) -> CobaltFetchCache {
        match value_ {
            0 => CobaltFetchCache::Default,
            1 => CobaltFetchCache::NoStore,
            2 => CobaltFetchCache::Reload,
            3 => CobaltFetchCache::NoCache,
            4 => CobaltFetchCache::ForceCache,
            _ => undeclared_enum_value("CobaltFetchCache", value_),
        }
    }
}

impl CobaltFetchPriority {
    #[allow(dead_code)]
    pub(crate) fn from_raw(value_: u32) -> CobaltFetchPriority {
        match value_ {
            0 => CobaltFetchPriority::Auto,
            1 => CobaltFetchPriority::Low,
            2 => CobaltFetchPriority::High,
            _ => undeclared_enum_value("CobaltFetchPriority", value_),
        }
    }
}

impl CobaltFetchReferrerPolicy {
    #[allow(dead_code)]
    pub(crate) fn from_raw(value_: u32) -> CobaltFetchReferrerPolicy {
        match value_ {
            0 => CobaltFetchReferrerPolicy::Default,
            1 => CobaltFetchReferrerPolicy::NoReferrer,
            2 => CobaltFetchReferrerPolicy::NoReferrerWhenDowngrade,
            3 => CobaltFetchReferrerPolicy::SameOrigin,
            4 => CobaltFetchReferrerPolicy::Origin,
            5 => CobaltFetchReferrerPolicy::StrictOrigin,
            6 => CobaltFetchReferrerPolicy::OriginWhenCrossOrigin,
            7 => CobaltFetchReferrerPolicy::StrictOriginWhenCrossOrigin,
            8 => CobaltFetchReferrerPolicy::UnsafeUrl,
            _ => undeclared_enum_value("CobaltFetchReferrerPolicy", value_),
        }
    }
}

// ---- Indirect structs: resolved in a payload ----

impl CobaltFetchHeader<'_> {
    /// Resolves the struct at `at_`, in place.
    ///
    /// # Safety
    /// `at_` is in `payload_`, and holds the struct as the host wrote it
    /// (R13.11): it is not resolved yet.
    #[allow(dead_code)]
    pub(crate) unsafe fn resolve(at_: *mut Self, payload_: &mut Payload) {
        // SAFETY: the caller's condition: each field is in the payload.
        unsafe {
            payload_.resolve_str(&raw mut (*at_).name);
            payload_.resolve_str(&raw mut (*at_).value);
        }
    }
}

impl CobaltFetchRequest<'_> {
    /// Resolves the struct at `at_`, in place.
    ///
    /// # Safety
    /// `at_` is in `payload_`, and holds the struct as the host wrote it
    /// (R13.11): it is not resolved yet.
    #[allow(dead_code)]
    pub(crate) unsafe fn resolve(at_: *mut Self, payload_: &mut Payload) {
        // SAFETY: the caller's condition: each field is in the payload.
        unsafe {
            payload_.resolve_str(&raw mut (*at_).url);
            payload_.resolve_slice_with(&raw mut (*at_).headers, |payload_, element_| {
                CobaltFetchHeader::resolve(element_, payload_)
            });
            payload_.resolve_slice(&raw mut (*at_).body);
        }
    }
}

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
        let mut payload_ = Payload::take(payload_size);
        // SAFETY: `Header_` is the header of this callback type (R13.11). Each string
        // and array of it is resolved, once, before it is used.
        let header_ = unsafe {
            let at_ = payload_.header_ptr::<Header_<'_>>();
            payload_.resolve_slice_with(&raw mut (*at_).headers, |payload_, element_| {
                CobaltFetchHeader::resolve(element_, payload_)
            });
            payload_.header::<Header_<'_>>()
        };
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
//                            ErrorCallback error_callback);
pub(crate) fn cobalt_fetch_start(
    request: &CobaltFetchRequest<'_>,
    response_callback: &CobaltFetchResponseCallback,
    readable_callback: &CobaltFetchReadableCallback,
    error_callback: &CobaltFetchErrorCallback,
) -> CobaltRuntimeHandle {
    // SAFETY: the addresses are valid for the call (R12.4, R12.5).
    unsafe {
        fetch_raw::cobalt_fetch_start(
            request as *const CobaltFetchRequest<'_> as u32,
            response_callback.id,
            readable_callback.id,
            error_callback.id,
        )
    }
}

// MODULE_IMPORT int32_t read(Handle request, ARRAY(uint8_t)* data);
pub(crate) fn cobalt_fetch_read(request: CobaltRuntimeHandle, data: &mut [u8]) -> i32 {
    // SAFETY: the addresses are valid for the call (R12.5, R12.7).
    let result_ = unsafe {
        fetch_raw::cobalt_fetch_read(request, data.as_mut_ptr() as u32, data.len() as u32)
    };
    result_ as i32
}

// MODULE_IMPORT void close(Handle request);
pub(crate) fn cobalt_fetch_close(request: CobaltRuntimeHandle) {
    unsafe { fetch_raw::cobalt_fetch_close(request) }
}
