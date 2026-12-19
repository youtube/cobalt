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

//! Generated from drm.widl. The API of the interface `drm`, for app code.
//!
//! To change this file, change the IDL file and run
//! cobalt/wasm/tools/regen.py.

// DRM systems: what the app needs to decrypt media, for the player and the
// decoder interfaces. It follows starboard/drm.h.
//
// A DRM system is named by a handle, which create_system() gives. Its
// callbacks run on the instance's thread, after the import that caused them
// has returned.
//
// An import does nothing if its `drm_system` is not the handle of a DRM
// system, or if an array of bytes that it gives to the DRM system is empty.
// Its result is then TICKET_INVALID, false, or -1. The buffer of
// get_metrics() is not such an array: it can be empty.

use crate::drm_glue;
use crate::runtime::CobaltRuntimeHandle;

// The ticket of a callback that the DRM system itself started, and not a call
// of the app. It is also the result of an import that gives a ticket, if the
// call was not made: no callback answers it then.
pub const COBALT_DRM_TICKET_INVALID: i32 = -2147483648;

// The most bytes that a key id or an initialization vector has.
pub const COBALT_DRM_KEY_ID_MAX_SIZE: u32 = 16;
pub const COBALT_DRM_INITIALIZATION_VECTOR_MAX_SIZE: u32 = 16;

// The type of a session request. The values are those of MediaKeyMessageType
// of Encrypted Media Extensions.
#[repr(transparent)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct CobaltDrmSessionRequestType(pub u32);

impl CobaltDrmSessionRequestType {
    pub const LICENSE_REQUEST: Self = Self(0);
    pub const LICENSE_RENEWAL: Self = Self(1);
    pub const LICENSE_RELEASE: Self = Self(2);
    pub const INDIVIDUALIZATION_REQUEST: Self = Self(3);
}

// How an operation on a session ended. The errors are the error names of
// Encrypted Media Extensions.
#[repr(transparent)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct CobaltDrmStatus(pub u32);

impl CobaltDrmStatus {
    pub const SUCCESS: Self = Self(0);
    pub const TYPE_ERROR: Self = Self(1);
    pub const NOT_SUPPORTED_ERROR: Self = Self(2);
    pub const INVALID_STATE_ERROR: Self = Self(3);
    pub const QUOTA_EXCEEDED_ERROR: Self = Self(4);
    // An error that is none of the others.
    pub const UNKNOWN_ERROR: Self = Self(5);
}

// The status of a media key. The values are those of MediaKeyStatus of
// Encrypted Media Extensions.
#[repr(transparent)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct CobaltDrmKeyStatus(pub u32);

impl CobaltDrmKeyStatus {
    pub const USABLE: Self = Self(0);
    pub const EXPIRED: Self = Self(1);
    pub const RELEASED: Self = Self(2);
    pub const RESTRICTED: Self = Self(3);
    pub const DOWNSCALED: Self = Self(4);
    pub const PENDING: Self = Self(5);
    pub const ERROR: Self = Self(6);
}

// The clear and the encrypted bytes of one subsample. In a sample, the clear
// bytes of a subsample come before its encrypted bytes. All subsamples of a
// sample use the same encryption parameters.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct CobaltDrmSubSampleMapping {
    // The number of clear bytes, which are not encrypted.
    pub clear_byte_count: i32,
    // The number of encrypted bytes.
    pub encrypted_byte_count: i32,
}

// A key of a session, and its status.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct CobaltDrmKeyInfo<'a> {
    pub key_id: &'a [u8],
    pub status: CobaltDrmKeyStatus,
}

// The encryption scheme of a sample, as ISO/IEC 23001 part 7 defines it.
#[repr(transparent)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct CobaltDrmEncryptionScheme(pub u32);

impl CobaltDrmEncryptionScheme {
    pub const AES_CTR: Self = Self(0);
    pub const AES_CBC: Self = Self(1);
}

// The encryption pattern of a sample, as ISO/IEC 23001 part 7 defines it.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct CobaltDrmEncryptionPattern {
    // Each is at most 2147483647.
    pub crypt_byte_block: u32,
    pub skip_byte_block: u32,
}

// What the player needs to know to decrypt one sample.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct CobaltDrmSampleInfo<'a> {
    pub encryption_scheme: CobaltDrmEncryptionScheme,
    pub encryption_pattern: CobaltDrmEncryptionPattern,
    // At most INITIALIZATION_VECTOR_MAX_SIZE bytes, and not empty. A shorter
    // one, as of 8 bytes, is filled with zeros to that size.
    pub initialization_vector: &'a [u8],
    // The key that decrypts the sample. It is not empty.
    pub key_id: &'a [u8],
    // The subsamples of the sample: at least one. Together they are all the
    // bytes of the sample.
    pub subsample_mapping: &'a [CobaltDrmSubSampleMapping],
}

// Gives a session update request that the DRM system has made.
// `ticket` is that of the call of generate_session_update_request() that
// asked for it, or TICKET_INVALID if the DRM system made the request by
// itself. `error_message` says more if `status` is not SUCCESS: it can be
// empty. `session_id` is not empty if `ticket` is TICKET_INVALID. `content`
// is the request, to be sent to the license server, and `url` is where to
// send it, if the DRM system knows: it can be empty.
// typedef void SessionUpdateRequestCallback(Handle drm_system, int32_t ticket,
//                                           Status status,
//                                           SessionRequestType request_type,
//                                           string error_message,
//                                           ARRAY(uint8_t) session_id,
//                                           ARRAY(uint8_t) content,
//                                           string url);
pub struct CobaltDrmSessionUpdateRequestCallback {
    pub(crate) id: u32,
}

impl CobaltDrmSessionUpdateRequestCallback {
    pub fn new(
        f: impl FnMut(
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
        drm_glue::new_cobalt_drm_session_update_request_callback(f)
    }
}

// Says how update_session() ended: with SUCCESS, the samples that the keys of
// the session decrypt can be decoded. `ticket` is that of the call.
// `error_message` says more if `status` is not SUCCESS: it can be empty.
// typedef void SessionUpdatedCallback(Handle drm_system, int32_t ticket,
//                                     Status status, string error_message,
//                                     ARRAY(uint8_t) session_id);
pub struct CobaltDrmSessionUpdatedCallback {
    pub(crate) id: u32,
}

impl CobaltDrmSessionUpdatedCallback {
    pub fn new(
        f: impl FnMut(CobaltRuntimeHandle, i32, CobaltDrmStatus, &str, &[u8]) + 'static,
    ) -> CobaltDrmSessionUpdatedCallback {
        drm_glue::new_cobalt_drm_session_updated_callback(f)
    }
}

// Says that the status of one or more keys of a session has changed. `keys`
// has every key of the session, with its status. A key that is not in it is
// gone.
// typedef void SessionKeyStatusesChangedCallback(Handle drm_system,
//                                                ARRAY(uint8_t) session_id,
//                                                ARRAY(KeyInfo) keys);
pub struct CobaltDrmSessionKeyStatusesChangedCallback {
    pub(crate) id: u32,
}

impl CobaltDrmSessionKeyStatusesChangedCallback {
    pub fn new(
        f: impl FnMut(CobaltRuntimeHandle, &[u8], &[CobaltDrmKeyInfo<'_>]) + 'static,
    ) -> CobaltDrmSessionKeyStatusesChangedCallback {
        drm_glue::new_cobalt_drm_session_key_statuses_changed_callback(f)
    }
}

// Says how update_server_certificate() ended. `ticket` is that of the call.
// typedef void ServerCertificateUpdatedCallback(Handle drm_system,
//                                               int32_t ticket, Status status,
//                                               string error_message);
pub struct CobaltDrmServerCertificateUpdatedCallback {
    pub(crate) id: u32,
}

impl CobaltDrmServerCertificateUpdatedCallback {
    pub fn new(
        f: impl FnMut(CobaltRuntimeHandle, i32, CobaltDrmStatus, &str) + 'static,
    ) -> CobaltDrmServerCertificateUpdatedCallback {
        drm_glue::new_cobalt_drm_server_certificate_updated_callback(f)
    }
}

// Says that the DRM system has closed a session.
// typedef void SessionClosedCallback(Handle drm_system,
//                                    ARRAY(uint8_t) session_id);
pub struct CobaltDrmSessionClosedCallback {
    pub(crate) id: u32,
}

impl CobaltDrmSessionClosedCallback {
    pub fn new(
        f: impl FnMut(CobaltRuntimeHandle, &[u8]) + 'static,
    ) -> CobaltDrmSessionClosedCallback {
        drm_glue::new_cobalt_drm_session_closed_callback(f)
    }
}

// Imports: app code calls these.

// Makes a DRM system, for a player or a decoder. `key_system` is such as
// "com.example.somesystem", in lower-case letters: it has to be a key system
// of the platform, exactly. The result is 0 if the platform does not have it.
// The callbacks are those of the DRM system for as long as it exists.
// MODULE_IMPORT Handle create_system(
//     string key_system, SessionUpdateRequestCallback update_request_callback,
//     SessionUpdatedCallback session_updated_callback,
//     SessionKeyStatusesChangedCallback key_statuses_changed_callback,
//     ServerCertificateUpdatedCallback server_certificate_updated_callback,
//     SessionClosedCallback session_closed_callback);
#[inline]
pub fn cobalt_drm_create_system(
    key_system: &str,
    update_request_callback: &CobaltDrmSessionUpdateRequestCallback,
    session_updated_callback: &CobaltDrmSessionUpdatedCallback,
    key_statuses_changed_callback: &CobaltDrmSessionKeyStatusesChangedCallback,
    server_certificate_updated_callback: &CobaltDrmServerCertificateUpdatedCallback,
    session_closed_callback: &CobaltDrmSessionClosedCallback,
) -> CobaltRuntimeHandle {
    drm_glue::cobalt_drm_create_system(
        key_system,
        update_request_callback,
        session_updated_callback,
        key_statuses_changed_callback,
        server_certificate_updated_callback,
        session_closed_callback,
    )
}

// Asks the DRM system for a session update request, for the initialization
// data of a media stream. `init_data_type` is the type of that data, such as
// "cenc": upper-case and lower-case letters are different in it. The result
// is the ticket of the call: the answer comes with the
// SessionUpdateRequestCallback, with that ticket. No two calls of a DRM
// system whose answers are still to come have the same ticket.
// MODULE_IMPORT int32_t generate_session_update_request(
//     Handle drm_system, string init_data_type,
//     ARRAY(uint8_t) initialization_data);
#[inline]
pub fn cobalt_drm_generate_session_update_request(
    drm_system: CobaltRuntimeHandle,
    init_data_type: &str,
    initialization_data: &[u8],
) -> i32 {
    drm_glue::cobalt_drm_generate_session_update_request(
        drm_system,
        init_data_type,
        initialization_data,
    )
}

// Gives the DRM system the answer of the license server, `key`, for the
// session `session_id`. The result is the ticket of the call: the answer
// comes with the SessionUpdatedCallback, with that ticket.
// MODULE_IMPORT int32_t update_session(Handle drm_system, ARRAY(uint8_t) key,
//                                      ARRAY(uint8_t) session_id);
#[inline]
pub fn cobalt_drm_update_session(
    drm_system: CobaltRuntimeHandle,
    key: &[u8],
    session_id: &[u8],
) -> i32 {
    drm_glue::cobalt_drm_update_session(drm_system, key, session_id)
}

// Closes a session: the DRM system frees what it has for it.
// MODULE_IMPORT void close_session(Handle drm_system,
//                                  ARRAY(uint8_t) session_id);
#[inline]
pub fn cobalt_drm_close_session(drm_system: CobaltRuntimeHandle, session_id: &[u8]) {
    drm_glue::cobalt_drm_close_session(drm_system, session_id)
}

// Says whether update_server_certificate() can be used with the DRM system.
// The answer is the same for as long as the DRM system exists.
// MODULE_IMPORT bool is_server_certificate_updatable(Handle drm_system);
#[inline]
pub fn cobalt_drm_is_server_certificate_updatable(drm_system: CobaltRuntimeHandle) -> bool {
    drm_glue::cobalt_drm_is_server_certificate_updatable(drm_system)
}

// Gives the DRM system the certificate of the license server. The result is
// the ticket of the call: the answer comes with the
// ServerCertificateUpdatedCallback, with that ticket. If
// is_server_certificate_updatable() is false, it does nothing, and the result
// is TICKET_INVALID.
// MODULE_IMPORT int32_t update_server_certificate(Handle drm_system,
//                                                 ARRAY(uint8_t) certificate);
#[inline]
pub fn cobalt_drm_update_server_certificate(
    drm_system: CobaltRuntimeHandle,
    certificate: &[u8],
) -> i32 {
    drm_glue::cobalt_drm_update_server_certificate(drm_system, certificate)
}

// Writes the metrics of the DRM system to `metrics`: bytes in URL-safe
// base64, with no padding and no line breaks. The result is the size of the
// metrics in bytes: 0 if there are none, or -1 if the DRM system has no
// metrics or can't get them. If the result is larger than `metrics`, nothing
// is written. So the app calls it twice: with an empty buffer, for the size,
// and then with a buffer of that size. The metrics can have grown between
// the two calls: the app then calls once more.
// MODULE_IMPORT int32_t get_metrics(Handle drm_system,
//                                   ARRAY(uint8_t)* metrics);
#[inline]
pub fn cobalt_drm_get_metrics(drm_system: CobaltRuntimeHandle, metrics: &mut [u8]) -> i32 {
    drm_glue::cobalt_drm_get_metrics(drm_system, metrics)
}

// Destroys a DRM system, with its keys: its callbacks do not run any more.
// Destroy the players and the decoders that use it first.
// MODULE_IMPORT void destroy_system(Handle drm_system);
#[inline]
pub fn cobalt_drm_destroy_system(drm_system: CobaltRuntimeHandle) {
    drm_glue::cobalt_drm_destroy_system(drm_system)
}
