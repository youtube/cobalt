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

// DRM systems for media decryption, following starboard/drm.h.
//
// Callbacks run on the instance's thread after the triggering import returns.
// Imports with an invalid `drm_system` handle or an empty input byte array
// (except `metrics` in get_metrics()) are no-ops and return TICKET_INVALID,
// false, or -1.

use crate::drm_glue;
use crate::runtime::CobaltRuntimeHandle;
use crate::wire::Slice;

// Ticket used for unsolicited DRM callbacks, and returned when an async DRM
// call fails to start (in which case no callback will fire).
pub const COBALT_DRM_TICKET_INVALID: i32 = -2147483648;

// Maximum length in bytes of a key ID or initialization vector.
pub const COBALT_DRM_KEY_ID_MAX_SIZE: u32 = 16;
pub const COBALT_DRM_INITIALIZATION_VECTOR_MAX_SIZE: u32 = 16;

// Session request type, matching EME MediaKeyMessageType.
#[repr(transparent)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct CobaltDrmSessionRequestType(pub(crate) u32);

impl CobaltDrmSessionRequestType {
    pub const LICENSE_REQUEST: Self = Self(0);
    pub const LICENSE_RENEWAL: Self = Self(1);
    pub const LICENSE_RELEASE: Self = Self(2);
    pub const INDIVIDUALIZATION_REQUEST: Self = Self(3);

    // The number of the value, as it is on the wire.
    #[inline]
    pub const fn raw(self) -> u32 {
        self.0
    }
}

// Result of a DRM session operation, matching EME error names.
#[repr(transparent)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct CobaltDrmStatus(pub(crate) u32);

impl CobaltDrmStatus {
    pub const SUCCESS: Self = Self(0);
    pub const TYPE_ERROR: Self = Self(1);
    pub const NOT_SUPPORTED_ERROR: Self = Self(2);
    pub const INVALID_STATE_ERROR: Self = Self(3);
    pub const QUOTA_EXCEEDED_ERROR: Self = Self(4);
    // Unspecified error.
    pub const UNKNOWN_ERROR: Self = Self(5);

    // The number of the value, as it is on the wire.
    #[inline]
    pub const fn raw(self) -> u32 {
        self.0
    }
}

// Media key status, matching EME MediaKeyStatus.
#[repr(transparent)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct CobaltDrmKeyStatus(pub(crate) u32);

impl CobaltDrmKeyStatus {
    pub const USABLE: Self = Self(0);
    pub const EXPIRED: Self = Self(1);
    pub const RELEASED: Self = Self(2);
    pub const RESTRICTED: Self = Self(3);
    pub const DOWNSCALED: Self = Self(4);
    pub const PENDING: Self = Self(5);
    pub const ERROR: Self = Self(6);

    // The number of the value, as it is on the wire.
    #[inline]
    pub const fn raw(self) -> u32 {
        self.0
    }
}

// Clear and encrypted byte counts for a single subsample (clear bytes precede
// encrypted bytes). All subsamples in a sample share encryption parameters.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct CobaltDrmSubSampleMapping {
    // Number of unencrypted leading bytes.
    pub clear_byte_count: i32,
    // Number of encrypted bytes.
    pub encrypted_byte_count: i32,
}

// Key ID and its current status within a session.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct CobaltDrmKeyInfo<'a> {
    pub key_id: Slice<'a, u8>,
    pub status: CobaltDrmKeyStatus,
}

// Sample encryption scheme per ISO/IEC 23001-7.
#[repr(transparent)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct CobaltDrmEncryptionScheme(pub(crate) u32);

impl CobaltDrmEncryptionScheme {
    pub const AES_CTR: Self = Self(0);
    pub const AES_CBC: Self = Self(1);

    // The number of the value, as it is on the wire.
    #[inline]
    pub const fn raw(self) -> u32 {
        self.0
    }
}

// Sample encryption pattern per ISO/IEC 23001-7.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct CobaltDrmEncryptionPattern {
    pub crypt_byte_block: u32,
    pub skip_byte_block: u32,
}

// Decryption parameters for a single media sample.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct CobaltDrmSampleInfo<'a> {
    pub encryption_scheme: CobaltDrmEncryptionScheme,
    pub encryption_pattern: CobaltDrmEncryptionPattern,
    // Non-empty, at most INITIALIZATION_VECTOR_MAX_SIZE bytes. Shorter IVs
    // (e.g., 8 bytes) are zero-padded to that size.
    pub initialization_vector: Slice<'a, u8>,
    // Non-empty key ID used to decrypt this sample.
    pub key_id: Slice<'a, u8>,
    // Non-empty list of subsamples covering all bytes of the sample.
    pub subsample_mapping: Slice<'a, CobaltDrmSubSampleMapping>,
}

// Delivers a session update request generated by the DRM system.
// `ticket` matches generate_session_update_request(), or is TICKET_INVALID
// for unsolicited requests (in which case `session_id` is non-empty).
// `error_message` provides details on failure (may be empty). `content` is
// the request payload for the license server; `url` is the optional target.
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

// Reports completion of update_session() for `ticket`. On SUCCESS, the
// session's keys are ready for decryption. `error_message` may be empty.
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

// Reports updated key statuses for `session_id`. `keys` contains the full set
// of active keys; any previously known key omitted here has been removed.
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

// Reports completion of update_server_certificate() for `ticket`.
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

// Notifies that the DRM system has closed `session_id`.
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

// Creates a DRM system for `key_system` (exact lowercase platform name, e.g.,
// "com.example.somesystem"). Returns 0 if unsupported. The provided callbacks
// remain active for the lifetime of the DRM system.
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

// Requests a session update message for `initialization_data` of type
// `init_data_type` (case-sensitive, e.g., "cenc"). Returns a ticket unique
// among pending calls on this DRM system, echoed to
// SessionUpdateRequestCallback.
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

// Supplies license server response `key` for `session_id`. Returns a ticket
// echoed to SessionUpdatedCallback.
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

// Closes `session_id` and releases its resources.
// MODULE_IMPORT void close_session(Handle drm_system,
//                                  ARRAY(uint8_t) session_id);
#[inline]
pub fn cobalt_drm_close_session(drm_system: CobaltRuntimeHandle, session_id: &[u8]) {
    drm_glue::cobalt_drm_close_session(drm_system, session_id)
}

// Returns whether update_server_certificate() is supported (constant for the
// lifetime of the DRM system).
// MODULE_IMPORT bool is_server_certificate_updatable(Handle drm_system);
#[inline]
pub fn cobalt_drm_is_server_certificate_updatable(drm_system: CobaltRuntimeHandle) -> bool {
    drm_glue::cobalt_drm_is_server_certificate_updatable(drm_system)
}

// Installs the license server `certificate`. Returns a ticket echoed to
// ServerCertificateUpdatedCallback, or TICKET_INVALID if unsupported.
// MODULE_IMPORT int32_t update_server_certificate(Handle drm_system,
//                                                 ARRAY(uint8_t) certificate);
#[inline]
pub fn cobalt_drm_update_server_certificate(
    drm_system: CobaltRuntimeHandle,
    certificate: &[u8],
) -> i32 {
    drm_glue::cobalt_drm_update_server_certificate(drm_system, certificate)
}

// Writes unpadded URL-safe base64 DRM metrics (no line breaks) into `metrics`.
// Returns the required byte length (0 if none, -1 if unavailable). Writes
// nothing if `metrics` is too small; call with an empty buffer to query the
// size, then retry with a buffer of at least that size (retrying again if
// metrics grew in between).
// MODULE_IMPORT int32_t get_metrics(Handle drm_system,
//                                   ARRAY(uint8_t)* metrics);
#[inline]
pub fn cobalt_drm_get_metrics(drm_system: CobaltRuntimeHandle, metrics: &mut [u8]) -> i32 {
    drm_glue::cobalt_drm_get_metrics(drm_system, metrics)
}

// Destroys `drm_system` and its keys; no further callbacks will run. Destroy
// any players or decoders using it first: destroying a DRM system that a player
// still uses is a fault.
// MODULE_IMPORT void destroy_system(Handle drm_system);
#[inline]
pub fn cobalt_drm_destroy_system(drm_system: CobaltRuntimeHandle) {
    drm_glue::cobalt_drm_destroy_system(drm_system)
}
