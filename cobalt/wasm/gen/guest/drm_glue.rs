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

//! Generated from drm.widl. The glue of the interface `drm`: the code between
//! the API (`drm.rs`) and the raw ABI (`drm_raw.rs`).
//!
//! To change this file, change the IDL file and run
//! cobalt/wasm/tools/regen.py.

use crate::drm::{
    CobaltDrmEncryptionPattern, CobaltDrmEncryptionScheme, CobaltDrmKeyInfo, CobaltDrmKeyStatus,
    CobaltDrmSampleInfo, CobaltDrmServerCertificateUpdatedCallback, CobaltDrmSessionClosedCallback,
    CobaltDrmSessionKeyStatusesChangedCallback, CobaltDrmSessionRequestType,
    CobaltDrmSessionUpdateRequestCallback, CobaltDrmSessionUpdatedCallback, CobaltDrmStatus,
    CobaltDrmSubSampleMapping,
};
use crate::drm_raw;
use crate::payload::{plain, Payload, Resolve};
use crate::runtime::CobaltRuntimeHandle;
use crate::runtime_glue;

// ---- Plain types: nothing to resolve in a payload ----

plain!(
    CobaltDrmSessionRequestType,
    CobaltDrmStatus,
    CobaltDrmKeyStatus,
    CobaltDrmSubSampleMapping,
    CobaltDrmEncryptionScheme,
    CobaltDrmEncryptionPattern,
);

// ---- Indirect structs: resolved in a payload ----

impl Resolve for CobaltDrmKeyInfo<'_> {
    const PLAIN: bool = false;

    unsafe fn resolve(at_: *mut Self, payload_: &mut Payload) {
        // SAFETY: the caller's condition: each field is in the payload.
        unsafe {
            payload_.resolve_field(&raw mut (*at_).key_id);
        }
    }
}

impl Resolve for CobaltDrmSampleInfo<'_> {
    const PLAIN: bool = false;

    unsafe fn resolve(at_: *mut Self, payload_: &mut Payload) {
        // SAFETY: the caller's condition: each field is in the payload.
        unsafe {
            payload_.resolve_field(&raw mut (*at_).initialization_vector);
            payload_.resolve_field(&raw mut (*at_).key_id);
            payload_.resolve_field(&raw mut (*at_).subsample_mapping);
        }
    }
}

// ---- Callback types ----

// typedef void SessionUpdateRequestCallback(Handle drm_system, int32_t ticket,
//                                           Status status,
//                                           SessionRequestType request_type,
//                                           string error_message,
//                                           ARRAY(uint8_t) session_id,
//                                           ARRAY(uint8_t) content,
//                                           string url);
pub(crate) fn new_cobalt_drm_session_update_request_callback(
    mut f_: impl FnMut(
            CobaltRuntimeHandle,
            i32,
            CobaltDrmStatus,
            CobaltDrmSessionRequestType,
            &str,
            &[u8],
            &[u8],
            &str,
        ) + 'static,
) -> CobaltDrmSessionUpdateRequestCallback {
    let run_ = move |(payload_size,): (u32,)| {
        #[repr(C)]
        struct Header_<'a> {
            drm_system: CobaltRuntimeHandle,
            ticket: i32,
            status: CobaltDrmStatus,
            request_type: CobaltDrmSessionRequestType,
            error_message: &'a str,
            session_id: &'a [u8],
            content: &'a [u8],
            url: &'a str,
        }
        const _: () = assert!(size_of::<Header_<'_>>() == 48 && align_of::<Header_<'_>>() == 4);
        impl Resolve for Header_<'_> {
            const PLAIN: bool = false;

            unsafe fn resolve(at_: *mut Self, payload_: &mut Payload) {
                // SAFETY: the caller's condition: each field is in the payload.
                unsafe {
                    payload_.resolve_field(&raw mut (*at_).error_message);
                    payload_.resolve_field(&raw mut (*at_).session_id);
                    payload_.resolve_field(&raw mut (*at_).content);
                    payload_.resolve_field(&raw mut (*at_).url);
                }
            }
        }
        let mut payload_ = Payload::take(payload_size);
        // SAFETY: `Header_` is the header of this callback type (R13.11). It is
        // resolved, once, before it is used.
        let header_ = unsafe { payload_.resolve_header::<Header_<'_>>() };
        f_(
            header_.drm_system,
            header_.ticket,
            header_.status,
            header_.request_type,
            header_.error_message,
            header_.session_id,
            header_.content,
            header_.url,
        )
    };
    CobaltDrmSessionUpdateRequestCallback { id: runtime_glue::CALLBACKS_VI.register(run_) }
}

impl Drop for CobaltDrmSessionUpdateRequestCallback {
    fn drop(&mut self) {
        runtime_glue::CALLBACKS_VI.unregister(self.id);
    }
}

// typedef void SessionUpdatedCallback(Handle drm_system, int32_t ticket,
//                                     Status status, string error_message,
//                                     ARRAY(uint8_t) session_id);
pub(crate) fn new_cobalt_drm_session_updated_callback(
    mut f_: impl FnMut(CobaltRuntimeHandle, i32, CobaltDrmStatus, &str, &[u8]) + 'static,
) -> CobaltDrmSessionUpdatedCallback {
    let run_ = move |(payload_size,): (u32,)| {
        #[repr(C)]
        struct Header_<'a> {
            drm_system: CobaltRuntimeHandle,
            ticket: i32,
            status: CobaltDrmStatus,
            error_message: &'a str,
            session_id: &'a [u8],
        }
        const _: () = assert!(size_of::<Header_<'_>>() == 28 && align_of::<Header_<'_>>() == 4);
        impl Resolve for Header_<'_> {
            const PLAIN: bool = false;

            unsafe fn resolve(at_: *mut Self, payload_: &mut Payload) {
                // SAFETY: the caller's condition: each field is in the payload.
                unsafe {
                    payload_.resolve_field(&raw mut (*at_).error_message);
                    payload_.resolve_field(&raw mut (*at_).session_id);
                }
            }
        }
        let mut payload_ = Payload::take(payload_size);
        // SAFETY: `Header_` is the header of this callback type (R13.11). It is
        // resolved, once, before it is used.
        let header_ = unsafe { payload_.resolve_header::<Header_<'_>>() };
        f_(
            header_.drm_system,
            header_.ticket,
            header_.status,
            header_.error_message,
            header_.session_id,
        )
    };
    CobaltDrmSessionUpdatedCallback { id: runtime_glue::CALLBACKS_VI.register(run_) }
}

impl Drop for CobaltDrmSessionUpdatedCallback {
    fn drop(&mut self) {
        runtime_glue::CALLBACKS_VI.unregister(self.id);
    }
}

// typedef void SessionKeyStatusesChangedCallback(Handle drm_system,
//                                                ARRAY(uint8_t) session_id,
//                                                ARRAY(KeyInfo) keys);
pub(crate) fn new_cobalt_drm_session_key_statuses_changed_callback(
    mut f_: impl FnMut(CobaltRuntimeHandle, &[u8], &[CobaltDrmKeyInfo<'_>]) + 'static,
) -> CobaltDrmSessionKeyStatusesChangedCallback {
    let run_ = move |(payload_size,): (u32,)| {
        #[repr(C)]
        struct Header_<'a> {
            drm_system: CobaltRuntimeHandle,
            session_id: &'a [u8],
            keys: &'a [CobaltDrmKeyInfo<'a>],
        }
        const _: () = assert!(size_of::<Header_<'_>>() == 20 && align_of::<Header_<'_>>() == 4);
        impl Resolve for Header_<'_> {
            const PLAIN: bool = false;

            unsafe fn resolve(at_: *mut Self, payload_: &mut Payload) {
                // SAFETY: the caller's condition: each field is in the payload.
                unsafe {
                    payload_.resolve_field(&raw mut (*at_).session_id);
                    payload_.resolve_field(&raw mut (*at_).keys);
                }
            }
        }
        let mut payload_ = Payload::take(payload_size);
        // SAFETY: `Header_` is the header of this callback type (R13.11). It is
        // resolved, once, before it is used.
        let header_ = unsafe { payload_.resolve_header::<Header_<'_>>() };
        f_(header_.drm_system, header_.session_id, header_.keys)
    };
    CobaltDrmSessionKeyStatusesChangedCallback { id: runtime_glue::CALLBACKS_VI.register(run_) }
}

impl Drop for CobaltDrmSessionKeyStatusesChangedCallback {
    fn drop(&mut self) {
        runtime_glue::CALLBACKS_VI.unregister(self.id);
    }
}

// typedef void ServerCertificateUpdatedCallback(Handle drm_system,
//                                               int32_t ticket, Status status,
//                                               string error_message);
pub(crate) fn new_cobalt_drm_server_certificate_updated_callback(
    mut f_: impl FnMut(CobaltRuntimeHandle, i32, CobaltDrmStatus, &str) + 'static,
) -> CobaltDrmServerCertificateUpdatedCallback {
    let run_ = move |(payload_size,): (u32,)| {
        #[repr(C)]
        struct Header_<'a> {
            drm_system: CobaltRuntimeHandle,
            ticket: i32,
            status: CobaltDrmStatus,
            error_message: &'a str,
        }
        const _: () = assert!(size_of::<Header_<'_>>() == 20 && align_of::<Header_<'_>>() == 4);
        impl Resolve for Header_<'_> {
            const PLAIN: bool = false;

            unsafe fn resolve(at_: *mut Self, payload_: &mut Payload) {
                // SAFETY: the caller's condition: each field is in the payload.
                unsafe {
                    payload_.resolve_field(&raw mut (*at_).error_message);
                }
            }
        }
        let mut payload_ = Payload::take(payload_size);
        // SAFETY: `Header_` is the header of this callback type (R13.11). It is
        // resolved, once, before it is used.
        let header_ = unsafe { payload_.resolve_header::<Header_<'_>>() };
        f_(header_.drm_system, header_.ticket, header_.status, header_.error_message)
    };
    CobaltDrmServerCertificateUpdatedCallback { id: runtime_glue::CALLBACKS_VI.register(run_) }
}

impl Drop for CobaltDrmServerCertificateUpdatedCallback {
    fn drop(&mut self) {
        runtime_glue::CALLBACKS_VI.unregister(self.id);
    }
}

// typedef void SessionClosedCallback(Handle drm_system,
//                                    ARRAY(uint8_t) session_id);
pub(crate) fn new_cobalt_drm_session_closed_callback(
    mut f_: impl FnMut(CobaltRuntimeHandle, &[u8]) + 'static,
) -> CobaltDrmSessionClosedCallback {
    let run_ = move |(payload_size,): (u32,)| {
        #[repr(C)]
        struct Header_<'a> {
            drm_system: CobaltRuntimeHandle,
            session_id: &'a [u8],
        }
        const _: () = assert!(size_of::<Header_<'_>>() == 12 && align_of::<Header_<'_>>() == 4);
        impl Resolve for Header_<'_> {
            const PLAIN: bool = false;

            unsafe fn resolve(at_: *mut Self, payload_: &mut Payload) {
                // SAFETY: the caller's condition: each field is in the payload.
                unsafe {
                    payload_.resolve_field(&raw mut (*at_).session_id);
                }
            }
        }
        let mut payload_ = Payload::take(payload_size);
        // SAFETY: `Header_` is the header of this callback type (R13.11). It is
        // resolved, once, before it is used.
        let header_ = unsafe { payload_.resolve_header::<Header_<'_>>() };
        f_(header_.drm_system, header_.session_id)
    };
    CobaltDrmSessionClosedCallback { id: runtime_glue::CALLBACKS_VI.register(run_) }
}

impl Drop for CobaltDrmSessionClosedCallback {
    fn drop(&mut self) {
        runtime_glue::CALLBACKS_VI.unregister(self.id);
    }
}

// ---- Imports ----

// MODULE_IMPORT Handle create_system(
//     string key_system, SessionUpdateRequestCallback update_request_callback,
//     SessionUpdatedCallback session_updated_callback,
//     SessionKeyStatusesChangedCallback key_statuses_changed_callback,
//     ServerCertificateUpdatedCallback server_certificate_updated_callback,
//     SessionClosedCallback session_closed_callback);
#[inline]
pub(crate) fn cobalt_drm_create_system(
    key_system: &str,
    update_request_callback: &CobaltDrmSessionUpdateRequestCallback,
    session_updated_callback: &CobaltDrmSessionUpdatedCallback,
    key_statuses_changed_callback: &CobaltDrmSessionKeyStatusesChangedCallback,
    server_certificate_updated_callback: &CobaltDrmServerCertificateUpdatedCallback,
    session_closed_callback: &CobaltDrmSessionClosedCallback,
) -> CobaltRuntimeHandle {
    // SAFETY: the addresses are valid for the call (R12.4, R12.5).
    unsafe {
        drm_raw::cobalt_drm_create_system(
            key_system.as_ptr() as u32,
            key_system.len() as u32,
            update_request_callback.id,
            session_updated_callback.id,
            key_statuses_changed_callback.id,
            server_certificate_updated_callback.id,
            session_closed_callback.id,
        )
    }
}

// MODULE_IMPORT int32_t generate_session_update_request(
//     Handle drm_system, string init_data_type,
//     ARRAY(uint8_t) initialization_data);
#[inline]
pub(crate) fn cobalt_drm_generate_session_update_request(
    drm_system: CobaltRuntimeHandle,
    init_data_type: &str,
    initialization_data: &[u8],
) -> i32 {
    // SAFETY: the addresses are valid for the call (R12.4, R12.5).
    let result_ = unsafe {
        drm_raw::cobalt_drm_generate_session_update_request(
            drm_system,
            init_data_type.as_ptr() as u32,
            init_data_type.len() as u32,
            initialization_data.as_ptr() as u32,
            initialization_data.len() as u32,
        )
    };
    result_ as i32
}

// MODULE_IMPORT int32_t update_session(Handle drm_system, ARRAY(uint8_t) key,
//                                      ARRAY(uint8_t) session_id);
#[inline]
pub(crate) fn cobalt_drm_update_session(
    drm_system: CobaltRuntimeHandle,
    key: &[u8],
    session_id: &[u8],
) -> i32 {
    // SAFETY: the addresses are valid for the call (R12.4, R12.5).
    let result_ = unsafe {
        drm_raw::cobalt_drm_update_session(
            drm_system,
            key.as_ptr() as u32,
            key.len() as u32,
            session_id.as_ptr() as u32,
            session_id.len() as u32,
        )
    };
    result_ as i32
}

// MODULE_IMPORT void close_session(Handle drm_system,
//                                  ARRAY(uint8_t) session_id);
#[inline]
pub(crate) fn cobalt_drm_close_session(drm_system: CobaltRuntimeHandle, session_id: &[u8]) {
    // SAFETY: the addresses are valid for the call (R12.4, R12.5).
    unsafe {
        drm_raw::cobalt_drm_close_session(
            drm_system,
            session_id.as_ptr() as u32,
            session_id.len() as u32,
        )
    }
}

// MODULE_IMPORT bool is_server_certificate_updatable(Handle drm_system);
#[inline]
pub(crate) fn cobalt_drm_is_server_certificate_updatable(drm_system: CobaltRuntimeHandle) -> bool {
    let result_ = unsafe { drm_raw::cobalt_drm_is_server_certificate_updatable(drm_system) };
    result_ != 0
}

// MODULE_IMPORT int32_t update_server_certificate(Handle drm_system,
//                                                 ARRAY(uint8_t) certificate);
#[inline]
pub(crate) fn cobalt_drm_update_server_certificate(
    drm_system: CobaltRuntimeHandle,
    certificate: &[u8],
) -> i32 {
    // SAFETY: the addresses are valid for the call (R12.4, R12.5).
    let result_ = unsafe {
        drm_raw::cobalt_drm_update_server_certificate(
            drm_system,
            certificate.as_ptr() as u32,
            certificate.len() as u32,
        )
    };
    result_ as i32
}

// MODULE_IMPORT int32_t get_metrics(Handle drm_system,
//                                   ARRAY(uint8_t)* metrics);
#[inline]
pub(crate) fn cobalt_drm_get_metrics(drm_system: CobaltRuntimeHandle, metrics: &mut [u8]) -> i32 {
    // SAFETY: the addresses are valid for the call (R12.5, R12.7).
    let result_ = unsafe {
        drm_raw::cobalt_drm_get_metrics(
            drm_system,
            metrics.as_mut_ptr() as u32,
            metrics.len() as u32,
        )
    };
    result_ as i32
}

// MODULE_IMPORT void destroy_system(Handle drm_system);
#[inline]
pub(crate) fn cobalt_drm_destroy_system(drm_system: CobaltRuntimeHandle) {
    unsafe { drm_raw::cobalt_drm_destroy_system(drm_system) }
}
