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

//! Generated from media.widl. The raw ABI of the interface `media`
//! (Part III): Wasm values and layouts only.
//!
//! To change this file, change the IDL file and run
//! cobalt/wasm/tools/regen.py.

use core::mem::offset_of;

use crate::media::{
    CobaltMediaAudioCodec, CobaltMediaAudioCodingType, CobaltMediaAudioConfiguration,
    CobaltMediaAudioConnector, CobaltMediaAudioFrameStorageType, CobaltMediaAudioSampleType,
    CobaltMediaAudioStreamInfo, CobaltMediaColorMetadata, CobaltMediaMasteringMetadata,
    CobaltMediaMatrixId, CobaltMediaPrimaryId, CobaltMediaRangeId, CobaltMediaTransferId,
    CobaltMediaType, CobaltMediaVideoCodec, CobaltMediaVideoStreamInfo,
};
use crate::wire::assert_slice_layout;

// Layouts of the structs: the size, the alignment, where each field is, and
// that an array of the struct is passed as an address and a count
// (`wire.rs`).
const _: () = {
    assert!(
        size_of::<CobaltMediaMasteringMetadata>() == 40
            && align_of::<CobaltMediaMasteringMetadata>() == 4
    );
    assert!(offset_of!(CobaltMediaMasteringMetadata, primary_r_chromaticity_x) == 0);
    assert!(offset_of!(CobaltMediaMasteringMetadata, primary_r_chromaticity_y) == 4);
    assert!(offset_of!(CobaltMediaMasteringMetadata, primary_g_chromaticity_x) == 8);
    assert!(offset_of!(CobaltMediaMasteringMetadata, primary_g_chromaticity_y) == 12);
    assert!(offset_of!(CobaltMediaMasteringMetadata, primary_b_chromaticity_x) == 16);
    assert!(offset_of!(CobaltMediaMasteringMetadata, primary_b_chromaticity_y) == 20);
    assert!(offset_of!(CobaltMediaMasteringMetadata, white_point_chromaticity_x) == 24);
    assert!(offset_of!(CobaltMediaMasteringMetadata, white_point_chromaticity_y) == 28);
    assert!(offset_of!(CobaltMediaMasteringMetadata, luminance_max) == 32);
    assert!(offset_of!(CobaltMediaMasteringMetadata, luminance_min) == 36);
    assert_slice_layout::<CobaltMediaMasteringMetadata>(&[]);
};
const _: () = {
    assert!(
        size_of::<CobaltMediaColorMetadata>() == 140 && align_of::<CobaltMediaColorMetadata>() == 4
    );
    assert!(offset_of!(CobaltMediaColorMetadata, bits_per_channel) == 0);
    assert!(offset_of!(CobaltMediaColorMetadata, chroma_subsampling_horizontal) == 4);
    assert!(offset_of!(CobaltMediaColorMetadata, chroma_subsampling_vertical) == 8);
    assert!(offset_of!(CobaltMediaColorMetadata, cb_subsampling_horizontal) == 12);
    assert!(offset_of!(CobaltMediaColorMetadata, cb_subsampling_vertical) == 16);
    assert!(offset_of!(CobaltMediaColorMetadata, chroma_siting_horizontal) == 20);
    assert!(offset_of!(CobaltMediaColorMetadata, chroma_siting_vertical) == 24);
    assert!(offset_of!(CobaltMediaColorMetadata, mastering_metadata) == 28);
    assert!(offset_of!(CobaltMediaColorMetadata, max_cll) == 68);
    assert!(offset_of!(CobaltMediaColorMetadata, max_fall) == 72);
    assert!(offset_of!(CobaltMediaColorMetadata, primaries) == 76);
    assert!(offset_of!(CobaltMediaColorMetadata, transfer) == 80);
    assert!(offset_of!(CobaltMediaColorMetadata, matrix) == 84);
    assert!(offset_of!(CobaltMediaColorMetadata, range) == 88);
    assert!(offset_of!(CobaltMediaColorMetadata, custom_primary_matrix) == 92);
    assert_slice_layout::<CobaltMediaColorMetadata>(&[]);
};
const _: () = {
    assert!(
        size_of::<CobaltMediaVideoStreamInfo>() == 168
            && align_of::<CobaltMediaVideoStreamInfo>() == 4
    );
    assert!(offset_of!(CobaltMediaVideoStreamInfo, codec) == 0);
    assert!(offset_of!(CobaltMediaVideoStreamInfo, mime) == 4);
    assert!(offset_of!(CobaltMediaVideoStreamInfo, max_video_capabilities) == 12);
    assert!(offset_of!(CobaltMediaVideoStreamInfo, frame_width) == 20);
    assert!(offset_of!(CobaltMediaVideoStreamInfo, frame_height) == 24);
    assert!(offset_of!(CobaltMediaVideoStreamInfo, color_metadata) == 28);
    assert_slice_layout::<CobaltMediaVideoStreamInfo>(&[]);
};
const _: () = {
    assert!(
        size_of::<CobaltMediaAudioConfiguration>() == 24
            && align_of::<CobaltMediaAudioConfiguration>() == 8
    );
    assert!(offset_of!(CobaltMediaAudioConfiguration, connector) == 0);
    assert!(offset_of!(CobaltMediaAudioConfiguration, latency) == 8);
    assert!(offset_of!(CobaltMediaAudioConfiguration, coding_type) == 16);
    assert!(offset_of!(CobaltMediaAudioConfiguration, number_of_channels) == 20);
    assert_slice_layout::<CobaltMediaAudioConfiguration>(&[]);
};
const _: () = {
    assert!(
        size_of::<CobaltMediaAudioStreamInfo>() == 32
            && align_of::<CobaltMediaAudioStreamInfo>() == 4
    );
    assert!(offset_of!(CobaltMediaAudioStreamInfo, codec) == 0);
    assert!(offset_of!(CobaltMediaAudioStreamInfo, mime) == 4);
    assert!(offset_of!(CobaltMediaAudioStreamInfo, number_of_channels) == 12);
    assert!(offset_of!(CobaltMediaAudioStreamInfo, samples_per_second) == 16);
    assert!(offset_of!(CobaltMediaAudioStreamInfo, bits_per_sample) == 20);
    assert!(offset_of!(CobaltMediaAudioStreamInfo, audio_specific_config) == 24);
    assert_slice_layout::<CobaltMediaAudioStreamInfo>(&[]);
};

// The enums: an array of the enum is passed as an address and a count too.
const _: () = assert_slice_layout::<CobaltMediaType>(&[]);
const _: () = assert_slice_layout::<CobaltMediaVideoCodec>(&[]);
const _: () = assert_slice_layout::<CobaltMediaAudioCodec>(&[]);
const _: () = assert_slice_layout::<CobaltMediaAudioConnector>(&[]);
const _: () = assert_slice_layout::<CobaltMediaAudioCodingType>(&[]);
const _: () = assert_slice_layout::<CobaltMediaAudioSampleType>(&[]);
const _: () = assert_slice_layout::<CobaltMediaAudioFrameStorageType>(&[]);
const _: () = assert_slice_layout::<CobaltMediaPrimaryId>(&[]);
const _: () = assert_slice_layout::<CobaltMediaTransferId>(&[]);
const _: () = assert_slice_layout::<CobaltMediaMatrixId>(&[]);
const _: () = assert_slice_layout::<CobaltMediaRangeId>(&[]);

// Imports: the Wasm imports of the guest module.
#[link(wasm_import_module = "cobalt_media")]
unsafe extern "C" {
    #[link_name = "can_play_mime_and_key_system"]
    pub(crate) fn cobalt_media_can_play_mime_and_key_system(
        mime: u32,
        mime_len: u32,
        key_system: u32,
        key_system_len: u32,
    ) -> u32;
    #[link_name = "can_change_type"]
    pub(crate) fn cobalt_media_can_change_type(
        current_mime: u32,
        current_mime_len: u32,
        new_mime: u32,
        new_mime_len: u32,
    ) -> u32;
    #[link_name = "get_audio_output_count"]
    pub(crate) fn cobalt_media_get_audio_output_count() -> u32;
    #[link_name = "get_audio_configuration"]
    pub(crate) fn cobalt_media_get_audio_configuration(
        output_index: u32,
        configuration: u32,
    ) -> u32;
    #[link_name = "get_buffer_allocation_unit"]
    pub(crate) fn cobalt_media_get_buffer_allocation_unit() -> u32;
    #[link_name = "get_audio_buffer_budget"]
    pub(crate) fn cobalt_media_get_audio_buffer_budget() -> u32;
    #[link_name = "get_buffer_garbage_collection_duration_threshold"]
    pub(crate) fn cobalt_media_get_buffer_garbage_collection_duration_threshold() -> u64;
    #[link_name = "get_initial_buffer_capacity"]
    pub(crate) fn cobalt_media_get_initial_buffer_capacity() -> u32;
    #[link_name = "is_buffer_pool_allocate_on_demand"]
    pub(crate) fn cobalt_media_is_buffer_pool_allocate_on_demand() -> u32;
    #[link_name = "get_video_buffer_budget"]
    pub(crate) fn cobalt_media_get_video_buffer_budget(
        codec: u32,
        resolution_width: u32,
        resolution_height: u32,
        bits_per_pixel: u32,
    ) -> u32;
}
