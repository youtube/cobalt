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

//! Generated from drm.widl. The raw ABI of the interface `drm` (Part III):
//! Wasm values and layouts only.
//!
//! To change this file, change the IDL file and run
//! cobalt/wasm/tools/regen.py.

use core::mem::offset_of;

use crate::drm::{
    CobaltDrmEncryptionPattern, CobaltDrmEncryptionScheme, CobaltDrmKeyInfo, CobaltDrmKeyStatus,
    CobaltDrmSampleInfo, CobaltDrmSessionRequestType, CobaltDrmStatus, CobaltDrmSubSampleMapping,
};
use crate::wire::assert_slice_layout;

// Layouts of the structs: the size, the alignment, where each field is, and
// that an array of the struct is passed as an address and a count
// (`wire.rs`).
const _: () = {
    assert!(
        size_of::<CobaltDrmSubSampleMapping>() == 8 && align_of::<CobaltDrmSubSampleMapping>() == 4
    );
    assert!(offset_of!(CobaltDrmSubSampleMapping, clear_byte_count) == 0);
    assert!(offset_of!(CobaltDrmSubSampleMapping, encrypted_byte_count) == 4);
    assert_slice_layout::<CobaltDrmSubSampleMapping>(&[]);
};
const _: () = {
    assert!(size_of::<CobaltDrmKeyInfo>() == 12 && align_of::<CobaltDrmKeyInfo>() == 4);
    assert!(offset_of!(CobaltDrmKeyInfo, key_id) == 0);
    assert!(offset_of!(CobaltDrmKeyInfo, status) == 8);
    assert_slice_layout::<CobaltDrmKeyInfo>(&[]);
};
const _: () = {
    assert!(
        size_of::<CobaltDrmEncryptionPattern>() == 8
            && align_of::<CobaltDrmEncryptionPattern>() == 4
    );
    assert!(offset_of!(CobaltDrmEncryptionPattern, crypt_byte_block) == 0);
    assert!(offset_of!(CobaltDrmEncryptionPattern, skip_byte_block) == 4);
    assert_slice_layout::<CobaltDrmEncryptionPattern>(&[]);
};
const _: () = {
    assert!(size_of::<CobaltDrmSampleInfo>() == 36 && align_of::<CobaltDrmSampleInfo>() == 4);
    assert!(offset_of!(CobaltDrmSampleInfo, encryption_scheme) == 0);
    assert!(offset_of!(CobaltDrmSampleInfo, encryption_pattern) == 4);
    assert!(offset_of!(CobaltDrmSampleInfo, initialization_vector) == 12);
    assert!(offset_of!(CobaltDrmSampleInfo, key_id) == 20);
    assert!(offset_of!(CobaltDrmSampleInfo, subsample_mapping) == 28);
    assert_slice_layout::<CobaltDrmSampleInfo>(&[]);
};

// The enums: an array of the enum is passed as an address and a count too.
const _: () = assert_slice_layout::<CobaltDrmSessionRequestType>(&[]);
const _: () = assert_slice_layout::<CobaltDrmStatus>(&[]);
const _: () = assert_slice_layout::<CobaltDrmKeyStatus>(&[]);
const _: () = assert_slice_layout::<CobaltDrmEncryptionScheme>(&[]);

// Imports: the Wasm imports of the guest module.
#[link(wasm_import_module = "cobalt_drm")]
unsafe extern "C" {
    #[link_name = "create_system"]
    pub(crate) fn cobalt_drm_create_system(
        key_system: u32,
        key_system_len: u32,
        update_request_callback: u32,
        session_updated_callback: u32,
        key_statuses_changed_callback: u32,
        server_certificate_updated_callback: u32,
        session_closed_callback: u32,
    ) -> u32;
    #[link_name = "generate_session_update_request"]
    pub(crate) fn cobalt_drm_generate_session_update_request(
        drm_system: u32,
        init_data_type: u32,
        init_data_type_len: u32,
        initialization_data: u32,
        initialization_data_count: u32,
    ) -> u32;
    #[link_name = "update_session"]
    pub(crate) fn cobalt_drm_update_session(
        drm_system: u32,
        key: u32,
        key_count: u32,
        session_id: u32,
        session_id_count: u32,
    ) -> u32;
    #[link_name = "close_session"]
    pub(crate) fn cobalt_drm_close_session(drm_system: u32, session_id: u32, session_id_count: u32);
    #[link_name = "is_server_certificate_updatable"]
    pub(crate) fn cobalt_drm_is_server_certificate_updatable(drm_system: u32) -> u32;
    #[link_name = "update_server_certificate"]
    pub(crate) fn cobalt_drm_update_server_certificate(
        drm_system: u32,
        certificate: u32,
        certificate_count: u32,
    ) -> u32;
    #[link_name = "get_metrics"]
    pub(crate) fn cobalt_drm_get_metrics(drm_system: u32, metrics: u32, metrics_count: u32) -> u32;
    #[link_name = "destroy_system"]
    pub(crate) fn cobalt_drm_destroy_system(drm_system: u32);
}
