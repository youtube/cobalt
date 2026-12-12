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
    CobaltMediaAudioStreamInfo, CobaltMediaMatrixId, CobaltMediaPrimaryId, CobaltMediaRangeId,
    CobaltMediaTransferId, CobaltMediaType, CobaltMediaVideoCodec, CobaltMediaVideoStreamInfo,
};
use crate::media_raw;
use crate::panics::undeclared_enum_value;
use crate::payload::Payload;

// ---- Enums: a value that the host sent (R17.12) ----

impl CobaltMediaType {
    pub(crate) fn from_raw(value_: u32) -> CobaltMediaType {
        match value_ {
            0 => CobaltMediaType::Audio,
            1 => CobaltMediaType::Video,
            _ => undeclared_enum_value("CobaltMediaType", value_),
        }
    }
}

impl CobaltMediaVideoCodec {
    #[allow(dead_code)]
    pub(crate) fn from_raw(value_: u32) -> CobaltMediaVideoCodec {
        match value_ {
            0 => CobaltMediaVideoCodec::None,
            1 => CobaltMediaVideoCodec::H264,
            2 => CobaltMediaVideoCodec::H265,
            3 => CobaltMediaVideoCodec::Mpeg2,
            4 => CobaltMediaVideoCodec::Theora,
            5 => CobaltMediaVideoCodec::Vc1,
            6 => CobaltMediaVideoCodec::Av1,
            7 => CobaltMediaVideoCodec::Vp8,
            8 => CobaltMediaVideoCodec::Vp9,
            9 => CobaltMediaVideoCodec::Av2,
            _ => undeclared_enum_value("CobaltMediaVideoCodec", value_),
        }
    }
}

impl CobaltMediaAudioCodec {
    #[allow(dead_code)]
    pub(crate) fn from_raw(value_: u32) -> CobaltMediaAudioCodec {
        match value_ {
            0 => CobaltMediaAudioCodec::None,
            1 => CobaltMediaAudioCodec::Aac,
            2 => CobaltMediaAudioCodec::Ac3,
            3 => CobaltMediaAudioCodec::Eac3,
            4 => CobaltMediaAudioCodec::Opus,
            5 => CobaltMediaAudioCodec::Vorbis,
            6 => CobaltMediaAudioCodec::Mp3,
            7 => CobaltMediaAudioCodec::Flac,
            8 => CobaltMediaAudioCodec::Pcm,
            9 => CobaltMediaAudioCodec::Iamf,
            _ => undeclared_enum_value("CobaltMediaAudioCodec", value_),
        }
    }
}

impl CobaltMediaAudioConnector {
    #[allow(dead_code)]
    pub(crate) fn from_raw(value_: u32) -> CobaltMediaAudioConnector {
        match value_ {
            0 => CobaltMediaAudioConnector::Unknown,
            1 => CobaltMediaAudioConnector::Analog,
            2 => CobaltMediaAudioConnector::Bluetooth,
            3 => CobaltMediaAudioConnector::BuiltIn,
            4 => CobaltMediaAudioConnector::Hdmi,
            5 => CobaltMediaAudioConnector::RemoteWired,
            6 => CobaltMediaAudioConnector::RemoteWireless,
            7 => CobaltMediaAudioConnector::RemoteOther,
            8 => CobaltMediaAudioConnector::Spdif,
            9 => CobaltMediaAudioConnector::Usb,
            _ => undeclared_enum_value("CobaltMediaAudioConnector", value_),
        }
    }
}

impl CobaltMediaAudioCodingType {
    #[allow(dead_code)]
    pub(crate) fn from_raw(value_: u32) -> CobaltMediaAudioCodingType {
        match value_ {
            0 => CobaltMediaAudioCodingType::None,
            1 => CobaltMediaAudioCodingType::Aac,
            2 => CobaltMediaAudioCodingType::Ac3,
            3 => CobaltMediaAudioCodingType::Atrac,
            4 => CobaltMediaAudioCodingType::Bitstream,
            5 => CobaltMediaAudioCodingType::DolbyDigitalPlus,
            6 => CobaltMediaAudioCodingType::Dts,
            7 => CobaltMediaAudioCodingType::Mpeg1,
            8 => CobaltMediaAudioCodingType::Mpeg2,
            9 => CobaltMediaAudioCodingType::Mpeg3,
            10 => CobaltMediaAudioCodingType::Pcm,
            _ => undeclared_enum_value("CobaltMediaAudioCodingType", value_),
        }
    }
}

impl CobaltMediaAudioSampleType {
    #[allow(dead_code)]
    pub(crate) fn from_raw(value_: u32) -> CobaltMediaAudioSampleType {
        match value_ {
            0 => CobaltMediaAudioSampleType::Int16Deprecated,
            1 => CobaltMediaAudioSampleType::Float32,
            _ => undeclared_enum_value("CobaltMediaAudioSampleType", value_),
        }
    }
}

impl CobaltMediaAudioFrameStorageType {
    #[allow(dead_code)]
    pub(crate) fn from_raw(value_: u32) -> CobaltMediaAudioFrameStorageType {
        match value_ {
            0 => CobaltMediaAudioFrameStorageType::Interleaved,
            1 => CobaltMediaAudioFrameStorageType::Planar,
            _ => undeclared_enum_value("CobaltMediaAudioFrameStorageType", value_),
        }
    }
}

impl CobaltMediaPrimaryId {
    #[allow(dead_code)]
    pub(crate) fn from_raw(value_: u32) -> CobaltMediaPrimaryId {
        match value_ {
            0 => CobaltMediaPrimaryId::Reserved0,
            1 => CobaltMediaPrimaryId::Bt709,
            2 => CobaltMediaPrimaryId::Unspecified,
            3 => CobaltMediaPrimaryId::Reserved,
            4 => CobaltMediaPrimaryId::Bt470m,
            5 => CobaltMediaPrimaryId::Bt470bg,
            6 => CobaltMediaPrimaryId::Smpte170m,
            7 => CobaltMediaPrimaryId::Smpte240m,
            8 => CobaltMediaPrimaryId::Film,
            9 => CobaltMediaPrimaryId::Bt2020,
            10 => CobaltMediaPrimaryId::SmpteSt4281,
            11 => CobaltMediaPrimaryId::SmpteSt4312,
            12 => CobaltMediaPrimaryId::SmpteSt4321,
            1000 => CobaltMediaPrimaryId::Unknown,
            1001 => CobaltMediaPrimaryId::XyzD50,
            1002 => CobaltMediaPrimaryId::Custom,
            _ => undeclared_enum_value("CobaltMediaPrimaryId", value_),
        }
    }
}

impl CobaltMediaTransferId {
    #[allow(dead_code)]
    pub(crate) fn from_raw(value_: u32) -> CobaltMediaTransferId {
        match value_ {
            0 => CobaltMediaTransferId::Reserved0,
            1 => CobaltMediaTransferId::Bt709,
            2 => CobaltMediaTransferId::Unspecified,
            3 => CobaltMediaTransferId::Reserved,
            4 => CobaltMediaTransferId::Gamma22,
            5 => CobaltMediaTransferId::Gamma28,
            6 => CobaltMediaTransferId::Smpte170m,
            7 => CobaltMediaTransferId::Smpte240m,
            8 => CobaltMediaTransferId::Linear,
            9 => CobaltMediaTransferId::Log,
            10 => CobaltMediaTransferId::LogSqrt,
            11 => CobaltMediaTransferId::Iec6196624,
            12 => CobaltMediaTransferId::Bt1361Ecg,
            13 => CobaltMediaTransferId::Iec6196621,
            14 => CobaltMediaTransferId::Bt202010bit,
            15 => CobaltMediaTransferId::Bt202012bit,
            16 => CobaltMediaTransferId::SmpteSt2084,
            17 => CobaltMediaTransferId::SmpteSt4281,
            18 => CobaltMediaTransferId::AribStdB67,
            1000 => CobaltMediaTransferId::Unknown,
            1001 => CobaltMediaTransferId::Gamma24,
            1002 => CobaltMediaTransferId::SmpteSt2084NonHdr,
            1003 => CobaltMediaTransferId::Custom,
            _ => undeclared_enum_value("CobaltMediaTransferId", value_),
        }
    }
}

impl CobaltMediaMatrixId {
    #[allow(dead_code)]
    pub(crate) fn from_raw(value_: u32) -> CobaltMediaMatrixId {
        match value_ {
            0 => CobaltMediaMatrixId::Rgb,
            1 => CobaltMediaMatrixId::Bt709,
            2 => CobaltMediaMatrixId::Unspecified,
            3 => CobaltMediaMatrixId::Reserved,
            4 => CobaltMediaMatrixId::Fcc,
            5 => CobaltMediaMatrixId::Bt470bg,
            6 => CobaltMediaMatrixId::Smpte170m,
            7 => CobaltMediaMatrixId::Smpte240m,
            8 => CobaltMediaMatrixId::Ycgco,
            9 => CobaltMediaMatrixId::Bt2020NonconstantLuminance,
            10 => CobaltMediaMatrixId::Bt2020ConstantLuminance,
            11 => CobaltMediaMatrixId::Ydzdx,
            255 => CobaltMediaMatrixId::Invalid,
            _ => undeclared_enum_value("CobaltMediaMatrixId", value_),
        }
    }
}

impl CobaltMediaRangeId {
    #[allow(dead_code)]
    pub(crate) fn from_raw(value_: u32) -> CobaltMediaRangeId {
        match value_ {
            0 => CobaltMediaRangeId::Unspecified,
            1 => CobaltMediaRangeId::Limited,
            2 => CobaltMediaRangeId::Full,
            3 => CobaltMediaRangeId::Derived,
            _ => undeclared_enum_value("CobaltMediaRangeId", value_),
        }
    }
}

// ---- Indirect structs: resolved in a payload ----

impl CobaltMediaVideoStreamInfo<'_> {
    /// Resolves the struct at `at_`, in place.
    ///
    /// # Safety
    /// `at_` is in `payload_`, and holds the struct as the host wrote it
    /// (R13.11): it is not resolved yet.
    #[allow(dead_code)]
    pub(crate) unsafe fn resolve(at_: *mut Self, payload_: &mut Payload) {
        // SAFETY: the caller's condition: each field is in the payload.
        unsafe {
            payload_.resolve_str(&raw mut (*at_).mime);
            payload_.resolve_str(&raw mut (*at_).max_video_capabilities);
        }
    }
}

impl CobaltMediaAudioStreamInfo<'_> {
    /// Resolves the struct at `at_`, in place.
    ///
    /// # Safety
    /// `at_` is in `payload_`, and holds the struct as the host wrote it
    /// (R13.11): it is not resolved yet.
    #[allow(dead_code)]
    pub(crate) unsafe fn resolve(at_: *mut Self, payload_: &mut Payload) {
        // SAFETY: the caller's condition: each field is in the payload.
        unsafe {
            payload_.resolve_str(&raw mut (*at_).mime);
            payload_.resolve_slice(&raw mut (*at_).audio_specific_config);
        }
    }
}

// ---- Imports ----

// MODULE_IMPORT bool can_play_mime_and_key_system(string mime,
//                                                 string key_system);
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
pub(crate) fn cobalt_media_get_audio_output_count() -> i32 {
    let result_ = unsafe { media_raw::cobalt_media_get_audio_output_count() };
    result_ as i32
}

// MODULE_IMPORT bool get_audio_configuration(
//     int32_t output_index, AudioConfiguration* configuration);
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
pub(crate) fn cobalt_media_get_buffer_allocation_unit() -> i32 {
    let result_ = unsafe { media_raw::cobalt_media_get_buffer_allocation_unit() };
    result_ as i32
}

// MODULE_IMPORT int32_t get_audio_buffer_budget();
pub(crate) fn cobalt_media_get_audio_buffer_budget() -> i32 {
    let result_ = unsafe { media_raw::cobalt_media_get_audio_buffer_budget() };
    result_ as i32
}

// MODULE_IMPORT int64_t get_buffer_garbage_collection_duration_threshold();
pub(crate) fn cobalt_media_get_buffer_garbage_collection_duration_threshold() -> i64 {
    let result_ =
        unsafe { media_raw::cobalt_media_get_buffer_garbage_collection_duration_threshold() };
    result_ as i64
}

// MODULE_IMPORT int32_t get_initial_buffer_capacity();
pub(crate) fn cobalt_media_get_initial_buffer_capacity() -> i32 {
    let result_ = unsafe { media_raw::cobalt_media_get_initial_buffer_capacity() };
    result_ as i32
}

// MODULE_IMPORT bool is_buffer_pool_allocate_on_demand();
pub(crate) fn cobalt_media_is_buffer_pool_allocate_on_demand() -> bool {
    let result_ = unsafe { media_raw::cobalt_media_is_buffer_pool_allocate_on_demand() };
    result_ != 0
}

// MODULE_IMPORT int32_t get_video_buffer_budget(VideoCodec codec,
//                                               int32_t resolution_width,
//                                               int32_t resolution_height,
//                                               int32_t bits_per_pixel);
pub(crate) fn cobalt_media_get_video_buffer_budget(
    codec: CobaltMediaVideoCodec,
    resolution_width: i32,
    resolution_height: i32,
    bits_per_pixel: i32,
) -> i32 {
    let result_ = unsafe {
        media_raw::cobalt_media_get_video_buffer_budget(
            codec as u32,
            resolution_width as u32,
            resolution_height as u32,
            bits_per_pixel as u32,
        )
    };
    result_ as i32
}
