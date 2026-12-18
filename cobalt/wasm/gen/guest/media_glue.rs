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

//! Generated from media.widl. The glue of the interface `media`: the code
//! between the API (`media.rs`) and the raw ABI (`media_raw.rs`).
//!
//! To change this file, change the IDL file and run
//! cobalt/wasm/tools/regen.py.

use crate::media::{
    CobaltMediaAudioCodec, CobaltMediaAudioCodingType, CobaltMediaAudioConfiguration,
    CobaltMediaAudioConnector, CobaltMediaAudioFrameStorageType, CobaltMediaAudioSampleType,
    CobaltMediaAudioStreamInfo, CobaltMediaColorMetadata, CobaltMediaMasteringMetadata,
    CobaltMediaMatrixId, CobaltMediaPrimaryId, CobaltMediaRangeId, CobaltMediaTransferId,
    CobaltMediaType, CobaltMediaVideoCodec, CobaltMediaVideoStreamInfo,
};
use crate::media_raw;
use crate::payload::{plain, Payload, Resolve};

// ---- Plain types: nothing to resolve in a payload ----

plain!(
    CobaltMediaType,
    CobaltMediaVideoCodec,
    CobaltMediaAudioCodec,
    CobaltMediaAudioConnector,
    CobaltMediaAudioCodingType,
    CobaltMediaAudioSampleType,
    CobaltMediaAudioFrameStorageType,
    CobaltMediaMasteringMetadata,
    CobaltMediaPrimaryId,
    CobaltMediaTransferId,
    CobaltMediaMatrixId,
    CobaltMediaRangeId,
    CobaltMediaColorMetadata,
    CobaltMediaAudioConfiguration,
);

// ---- Indirect structs: resolved in a payload ----

impl Resolve for CobaltMediaVideoStreamInfo<'_> {
    const PLAIN: bool = false;

    unsafe fn resolve(at_: *mut Self, payload_: &mut Payload) {
        // SAFETY: the caller's condition: each field is in the payload.
        unsafe {
            payload_.resolve_field(&raw mut (*at_).mime);
            payload_.resolve_field(&raw mut (*at_).max_video_capabilities);
        }
    }
}

impl Resolve for CobaltMediaAudioStreamInfo<'_> {
    const PLAIN: bool = false;

    unsafe fn resolve(at_: *mut Self, payload_: &mut Payload) {
        // SAFETY: the caller's condition: each field is in the payload.
        unsafe {
            payload_.resolve_field(&raw mut (*at_).mime);
            payload_.resolve_field(&raw mut (*at_).audio_specific_config);
        }
    }
}

// ---- Imports ----

// MODULE_IMPORT bool can_play_mime_and_key_system(string mime,
//                                                 string key_system);
#[inline]
pub(crate) fn cobalt_media_can_play_mime_and_key_system(mime: &str, key_system: &str) -> bool {
    // SAFETY: the addresses are valid for the call (R12.4, R12.5).
    let result_ = unsafe {
        media_raw::cobalt_media_can_play_mime_and_key_system(
            mime.as_ptr() as u32,
            mime.len() as u32,
            key_system.as_ptr() as u32,
            key_system.len() as u32,
        )
    };
    result_ != 0
}

// MODULE_IMPORT bool can_change_type(string current_mime, string new_mime);
#[inline]
pub(crate) fn cobalt_media_can_change_type(current_mime: &str, new_mime: &str) -> bool {
    // SAFETY: the addresses are valid for the call (R12.4, R12.5).
    let result_ = unsafe {
        media_raw::cobalt_media_can_change_type(
            current_mime.as_ptr() as u32,
            current_mime.len() as u32,
            new_mime.as_ptr() as u32,
            new_mime.len() as u32,
        )
    };
    result_ != 0
}

// MODULE_IMPORT int32_t get_audio_output_count();
#[inline]
pub(crate) fn cobalt_media_get_audio_output_count() -> i32 {
    let result_ = unsafe { media_raw::cobalt_media_get_audio_output_count() };
    result_ as i32
}

// MODULE_IMPORT bool get_audio_configuration(
//     int32_t output_index, AudioConfiguration* configuration);
#[inline]
pub(crate) fn cobalt_media_get_audio_configuration(
    output_index: i32,
    configuration: &mut CobaltMediaAudioConfiguration,
) -> bool {
    // SAFETY: the addresses are valid for the call (R12.5, R12.6).
    let result_ = unsafe {
        media_raw::cobalt_media_get_audio_configuration(
            output_index as u32,
            configuration as *mut CobaltMediaAudioConfiguration as u32,
        )
    };
    result_ != 0
}

// MODULE_IMPORT int32_t get_buffer_allocation_unit();
#[inline]
pub(crate) fn cobalt_media_get_buffer_allocation_unit() -> i32 {
    let result_ = unsafe { media_raw::cobalt_media_get_buffer_allocation_unit() };
    result_ as i32
}

// MODULE_IMPORT int32_t get_audio_buffer_budget();
#[inline]
pub(crate) fn cobalt_media_get_audio_buffer_budget() -> i32 {
    let result_ = unsafe { media_raw::cobalt_media_get_audio_buffer_budget() };
    result_ as i32
}

// MODULE_IMPORT int64_t get_buffer_garbage_collection_duration_threshold();
#[inline]
pub(crate) fn cobalt_media_get_buffer_garbage_collection_duration_threshold() -> i64 {
    let result_ =
        unsafe { media_raw::cobalt_media_get_buffer_garbage_collection_duration_threshold() };
    result_ as i64
}

// MODULE_IMPORT int32_t get_initial_buffer_capacity();
#[inline]
pub(crate) fn cobalt_media_get_initial_buffer_capacity() -> i32 {
    let result_ = unsafe { media_raw::cobalt_media_get_initial_buffer_capacity() };
    result_ as i32
}

// MODULE_IMPORT bool is_buffer_pool_allocate_on_demand();
#[inline]
pub(crate) fn cobalt_media_is_buffer_pool_allocate_on_demand() -> bool {
    let result_ = unsafe { media_raw::cobalt_media_is_buffer_pool_allocate_on_demand() };
    result_ != 0
}

// MODULE_IMPORT int32_t get_video_buffer_budget(VideoCodec codec,
//                                               int32_t resolution_width,
//                                               int32_t resolution_height,
//                                               int32_t bits_per_pixel);
#[inline]
pub(crate) fn cobalt_media_get_video_buffer_budget(
    codec: CobaltMediaVideoCodec,
    resolution_width: i32,
    resolution_height: i32,
    bits_per_pixel: i32,
) -> i32 {
    let result_ = unsafe {
        media_raw::cobalt_media_get_video_buffer_budget(
            codec.0,
            resolution_width as u32,
            resolution_height as u32,
            bits_per_pixel as u32,
        )
    };
    result_ as i32
}
