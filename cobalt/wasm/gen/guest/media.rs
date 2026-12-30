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

//! Generated from media.widl. The API of the interface `media`, for app code.
//!
//! To change this file, change the IDL file and run
//! cobalt/wasm/tools/regen.py.

// Shared media types and device capability queries, following
// starboard/media.h.

use crate::media_glue;
use crate::wire::{Slice, Str};

// Sentinel for an unknown video resolution dimension.
pub const COBALT_MEDIA_VIDEO_RESOLUTION_DIMENSION_INVALID: i32 = 0;

// Sentinel for unknown video bits per pixel.
pub const COBALT_MEDIA_BITS_PER_PIXEL_INVALID: i32 = 0;

// Media elementary stream types.
#[repr(transparent)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct CobaltMediaType(pub(crate) u32);

impl CobaltMediaType {
    pub const AUDIO: Self = Self(0);
    pub const VIDEO: Self = Self(1);

    // The number of the value, as it is on the wire.
    #[inline]
    pub const fn raw(self) -> u32 {
        self.0
    }
}

// Supported video codecs.
#[repr(transparent)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct CobaltMediaVideoCodec(pub(crate) u32);

impl CobaltMediaVideoCodec {
    pub const NONE: Self = Self(0);
    pub const H264: Self = Self(1);
    pub const H265: Self = Self(2);
    pub const MPEG2: Self = Self(3);
    pub const THEORA: Self = Self(4);
    pub const VC1: Self = Self(5);
    pub const AV1: Self = Self(6);
    pub const VP8: Self = Self(7);
    pub const VP9: Self = Self(8);
    pub const AV2: Self = Self(9);

    // The number of the value, as it is on the wire.
    #[inline]
    pub const fn raw(self) -> u32 {
        self.0
    }
}

// Supported audio codecs.
#[repr(transparent)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct CobaltMediaAudioCodec(pub(crate) u32);

impl CobaltMediaAudioCodec {
    pub const NONE: Self = Self(0);
    pub const AAC: Self = Self(1);
    pub const AC3: Self = Self(2);
    pub const EAC3: Self = Self(3);
    pub const OPUS: Self = Self(4);
    pub const VORBIS: Self = Self(5);
    pub const MP3: Self = Self(6);
    pub const FLAC: Self = Self(7);
    pub const PCM: Self = Self(8);
    pub const IAMF: Self = Self(9);

    // The number of the value, as it is on the wire.
    #[inline]
    pub const fn raw(self) -> u32 {
        self.0
    }
}

// Possible audio connector types.
#[repr(transparent)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct CobaltMediaAudioConnector(pub(crate) u32);

impl CobaltMediaAudioConnector {
    pub const UNKNOWN: Self = Self(0);
    pub const ANALOG: Self = Self(1);
    pub const BLUETOOTH: Self = Self(2);
    pub const BUILT_IN: Self = Self(3);
    pub const HDMI: Self = Self(4);
    // Wired remote audio output (e.g., speaker over Ethernet).
    pub const REMOTE_WIRED: Self = Self(5);
    // Wireless remote audio output (e.g., speaker over Wi-Fi).
    pub const REMOTE_WIRELESS: Self = Self(6);
    // Other remote audio output.
    pub const REMOTE_OTHER: Self = Self(7);
    pub const SPDIF: Self = Self(8);
    pub const USB: Self = Self(9);

    // The number of the value, as it is on the wire.
    #[inline]
    pub const fn raw(self) -> u32 {
        self.0
    }
}

// Possible audio coding types.
#[repr(transparent)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct CobaltMediaAudioCodingType(pub(crate) u32);

impl CobaltMediaAudioCodingType {
    pub const NONE: Self = Self(0);
    pub const AAC: Self = Self(1);
    pub const AC3: Self = Self(2);
    pub const ATRAC: Self = Self(3);
    pub const BITSTREAM: Self = Self(4);
    pub const DOLBY_DIGITAL_PLUS: Self = Self(5);
    pub const DTS: Self = Self(6);
    pub const MPEG1: Self = Self(7);
    pub const MPEG2: Self = Self(8);
    pub const MPEG3: Self = Self(9);
    pub const PCM: Self = Self(10);

    // The number of the value, as it is on the wire.
    #[inline]
    pub const fn raw(self) -> u32 {
        self.0
    }
}

// Possible audio sample types.
#[repr(transparent)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct CobaltMediaAudioSampleType(pub(crate) u32);

impl CobaltMediaAudioSampleType {
    pub const INT16_DEPRECATED: Self = Self(0);
    pub const FLOAT32: Self = Self(1);

    // The number of the value, as it is on the wire.
    #[inline]
    pub const fn raw(self) -> u32 {
        self.0
    }
}

// Possible audio frame storage layouts.
#[repr(transparent)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct CobaltMediaAudioFrameStorageType(pub(crate) u32);

impl CobaltMediaAudioFrameStorageType {
    // All channels interleaved in one buffer: "L0 R0 L1 R1 ...".
    pub const INTERLEAVED: Self = Self(0);
    // Each channel in its own buffer: "L0 L1 ..." and "R0 R1 ...".
    pub const PLANAR: Self = Self(1);

    // The number of the value, as it is on the wire.
    #[inline]
    pub const fn raw(self) -> u32 {
        self.0
    }
}

// SMPTE 2086 mastering display color volume. Chromaticities are CIE 1931 in
// [0, 1]; luminances are in cd/m^2 in [0, 9999.99].
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct CobaltMediaMasteringMetadata {
    pub primary_r_chromaticity_x: f32,
    pub primary_r_chromaticity_y: f32,
    pub primary_g_chromaticity_x: f32,
    pub primary_g_chromaticity_y: f32,
    pub primary_b_chromaticity_x: f32,
    pub primary_b_chromaticity_y: f32,
    pub white_point_chromaticity_x: f32,
    pub white_point_chromaticity_y: f32,
    pub luminance_max: f32,
    pub luminance_min: f32,
}

// Values 0..255 follow H.264 Table E-3 (Colour Primaries); 1000+ are
// Chrome-specific.
#[repr(transparent)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct CobaltMediaPrimaryId(pub(crate) u32);

impl CobaltMediaPrimaryId {
    pub const RESERVED0: Self = Self(0);
    pub const BT709: Self = Self(1);
    pub const UNSPECIFIED: Self = Self(2);
    pub const RESERVED: Self = Self(3);
    pub const BT470M: Self = Self(4);
    pub const BT470BG: Self = Self(5);
    pub const SMPTE170M: Self = Self(6);
    pub const SMPTE240M: Self = Self(7);
    pub const FILM: Self = Self(8);
    pub const BT2020: Self = Self(9);
    pub const SMPTE_ST428_1: Self = Self(10);
    pub const SMPTE_ST431_2: Self = Self(11);
    pub const SMPTE_ST432_1: Self = Self(12);
    pub const UNKNOWN: Self = Self(1000);
    pub const XYZ_D50: Self = Self(1001);
    pub const CUSTOM: Self = Self(1002);

    // The number of the value, as it is on the wire.
    #[inline]
    pub const fn raw(self) -> u32 {
        self.0
    }
}

// Values 0..255 follow H.264 Table E-4 (Transfer Characteristics); 1000+ are
// Chrome-specific.
#[repr(transparent)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct CobaltMediaTransferId(pub(crate) u32);

impl CobaltMediaTransferId {
    pub const RESERVED0: Self = Self(0);
    pub const BT709: Self = Self(1);
    pub const UNSPECIFIED: Self = Self(2);
    pub const RESERVED: Self = Self(3);
    pub const GAMMA22: Self = Self(4);
    pub const GAMMA28: Self = Self(5);
    pub const SMPTE170M: Self = Self(6);
    pub const SMPTE240M: Self = Self(7);
    pub const LINEAR: Self = Self(8);
    pub const LOG: Self = Self(9);
    pub const LOG_SQRT: Self = Self(10);
    pub const IEC61966_2_4: Self = Self(11);
    pub const BT1361_ECG: Self = Self(12);
    pub const IEC61966_2_1: Self = Self(13);
    pub const BT2020_10BIT: Self = Self(14);
    pub const BT2020_12BIT: Self = Self(15);
    pub const SMPTE_ST2084: Self = Self(16);
    pub const SMPTE_ST428_1: Self = Self(17);
    // Hybrid-Log Gamma (HLG).
    pub const ARIB_STD_B67: Self = Self(18);
    pub const UNKNOWN: Self = Self(1000);
    pub const GAMMA24: Self = Self(1001);
    // Decodes SMPTE 2084 into [0, 1] for non-HDR displays.
    pub const SMPTE_ST2084_NON_HDR: Self = Self(1002);
    pub const CUSTOM: Self = Self(1003);

    // The number of the value, as it is on the wire.
    #[inline]
    pub const fn raw(self) -> u32 {
        self.0
    }
}

// Values 0..255 follow H.264 Table E-5 (Matrix Coefficients).
#[repr(transparent)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct CobaltMediaMatrixId(pub(crate) u32);

impl CobaltMediaMatrixId {
    pub const RGB: Self = Self(0);
    pub const BT709: Self = Self(1);
    pub const UNSPECIFIED: Self = Self(2);
    pub const RESERVED: Self = Self(3);
    pub const FCC: Self = Self(4);
    pub const BT470BG: Self = Self(5);
    pub const SMPTE170M: Self = Self(6);
    pub const SMPTE240M: Self = Self(7);
    pub const YCGCO: Self = Self(8);
    pub const BT2020_NONCONSTANT_LUMINANCE: Self = Self(9);
    pub const BT2020_CONSTANT_LUMINANCE: Self = Self(10);
    pub const YDZDX: Self = Self(11);
    pub const INVALID: Self = Self(255);

    // The number of the value, as it is on the wire.
    #[inline]
    pub const fn raw(self) -> u32 {
        self.0
    }
}

// WebM color value range.
#[repr(transparent)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct CobaltMediaRangeId(pub(crate) u32);

impl CobaltMediaRangeId {
    // Unspecified or unknown.
    pub const UNSPECIFIED: Self = Self(0);
    // Limited Rec. 709 range (RGB 16..235).
    pub const LIMITED: Self = Self(1);
    // Full range (RGB 0..255).
    pub const FULL: Self = Self(2);
    // Derived from transfer and matrix IDs.
    pub const DERIVED: Self = Self(3);

    // The number of the value, as it is on the wire.
    #[inline]
    pub const fn raw(self) -> u32 {
        self.0
    }
}

// Color space and HDR metadata (HDR10, WebM/VP9 HDR).
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct CobaltMediaColorMetadata {
    // Decoded bits per channel (0 if unspecified).
    pub bits_per_channel: u32,
    // Cr/Cb chroma subsampling factors (pixels removed per kept pixel); both
    // are 1 for 4:2:0.
    pub chroma_subsampling_horizontal: u32,
    pub chroma_subsampling_vertical: u32,
    // Additional Cb-only subsampling on top of chroma_subsampling_*.
    pub cb_subsampling_horizontal: u32,
    pub cb_subsampling_vertical: u32,
    // Chroma siting: 0 = unspecified, 1 = left/top collocated, 2 = half.
    pub chroma_siting_horizontal: u32,
    pub chroma_siting_vertical: u32,
    // SMPTE 2086 mastering display metadata.
    pub mastering_metadata: CobaltMediaMasteringMetadata,
    // Max content light level and max frame-average light level (cd/m^2).
    pub max_cll: u32,
    pub max_fall: u32,
    // Color space.
    pub primaries: CobaltMediaPrimaryId,
    pub transfer: CobaltMediaTransferId,
    pub matrix: CobaltMediaMatrixId,
    pub range: CobaltMediaRangeId,
    // Used only when `primaries` is CUSTOM: first three rows of the 4x4
    // row-major transform matrix (implicit last row is [0, 0, 0, 1]).
    pub custom_primary_matrix: [f32; 12],
}

// Video stream configuration for a player or decoder.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct CobaltMediaVideoStreamInfo<'a> {
    pub codec: CobaltMediaVideoCodec,
    // Stream MIME type, or empty if unknown or `codec` is NONE.
    pub mime: Str<'a>,
    // Upper bound on stream parameters in can_play_mime_and_key_system() syntax
    // (e.g., "width=1920; height=1080; framerate=15;") to let the platform pick
    // a lighter pipeline. Empty if unknown.
    pub max_video_capabilities: Str<'a>,
    // Frame dimensions in pixels; only changes on key frames.
    pub frame_width: i32,
    pub frame_height: i32,
    // Updated on frames where it may change (e.g., key frames).
    pub color_metadata: CobaltMediaColorMetadata,
}

// Configuration of a single audio output.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct CobaltMediaAudioConfiguration {
    // UNKNOWN if unavailable.
    pub connector: CobaltMediaAudioConnector,
    // Expected output latency in microseconds, or 0 if unknown.
    pub latency: i64,
    // Audio coding used on this output.
    pub coding_type: CobaltMediaAudioCodingType,
    // Currently supported channel count; 0 if unknown (assume stereo).
    pub number_of_channels: i32,
}

// Audio stream configuration for a player or decoder.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct CobaltMediaAudioStreamInfo<'a> {
    pub codec: CobaltMediaAudioCodec,
    // Stream MIME type, or empty if unknown or `codec` is NONE.
    pub mime: Str<'a>,
    // Channel count (1 = mono, 2 = stereo).
    pub number_of_channels: u32,
    pub samples_per_second: u32,
    // Bit depth (e.g., 8 or 16).
    pub bits_per_sample: u32,
    // ISO/IEC 14496-3 section 1.6.2.1 AudioSpecificConfig.
    pub audio_specific_config: Slice<'a, u8>,
}

// Imports: app code calls these.

// Returns whether `mime` (e.g., "video/mp4; codecs=\"avc1.42001E\"") encrypted
// with `key_system` (lowercase, e.g., "com.example.somesystem", with optional
// ';'-separated attributes; empty for clear media) is playable. Also returns
// true when playability cannot be determined without trying (e.g., no codec
// specified).
// MODULE_IMPORT bool can_play_mime_and_key_system(string mime,
//                                                 string key_system);
#[inline]
pub fn cobalt_media_can_play_mime_and_key_system(mime: &str, key_system: &str) -> bool {
    media_glue::cobalt_media_can_play_mime_and_key_system(mime, key_system)
}

// Returns whether a player can switch from `current_mime` to `new_mime`
// without being recreated.
// MODULE_IMPORT bool can_change_type(string current_mime, string new_mime);
#[inline]
pub fn cobalt_media_can_change_type(current_mime: &str, new_mime: &str) -> bool {
    media_glue::cobalt_media_can_change_type(current_mime, new_mime)
}

// Returns the number of audio outputs on the device (at least 1).
// MODULE_IMPORT int32_t get_audio_output_count();
#[inline]
pub fn cobalt_media_get_audio_output_count() -> i32 {
    media_glue::cobalt_media_get_audio_output_count()
}

// Writes the configuration of audio output `output_index` into
// `configuration`. Returns false if the index is invalid or unavailable.
// MODULE_IMPORT bool get_audio_configuration(
//     int32_t output_index, AudioConfiguration* configuration);
#[inline]
pub fn cobalt_media_get_audio_configuration(
    output_index: i32,
    configuration: &mut CobaltMediaAudioConfiguration,
) -> bool {
    media_glue::cobalt_media_get_audio_configuration(output_index, configuration)
}

// Returns the allocation granularity in bytes for media buffers, or 0 if
// buffers are allocated to exact requested sizes.
// MODULE_IMPORT int32_t get_buffer_allocation_unit();
#[inline]
pub fn cobalt_media_get_buffer_allocation_unit() -> i32 {
    media_glue::cobalt_media_get_buffer_allocation_unit()
}

// Returns the audio buffer memory budget (in bytes) before eviction begins.
// MODULE_IMPORT int32_t get_audio_buffer_budget();
#[inline]
pub fn cobalt_media_get_audio_buffer_budget() -> i32 {
    media_glue::cobalt_media_get_audio_buffer_budget()
}

// Returns the buffered duration threshold (in microseconds) above which source
// buffers evict data.
// MODULE_IMPORT int64_t get_buffer_garbage_collection_duration_threshold();
#[inline]
pub fn cobalt_media_get_buffer_garbage_collection_duration_threshold() -> i64 {
    media_glue::cobalt_media_get_buffer_garbage_collection_duration_threshold()
}

// Returns the media buffer memory (in bytes) pre-allocated at startup (may be
// 0).
// MODULE_IMPORT int32_t get_initial_buffer_capacity();
#[inline]
pub fn cobalt_media_get_initial_buffer_capacity() -> i32 {
    media_glue::cobalt_media_get_initial_buffer_capacity()
}

// Returns whether the media buffer pool is allocated on demand and released
// when no buffers are in use.
// MODULE_IMPORT bool is_buffer_pool_allocate_on_demand();
#[inline]
pub fn cobalt_media_is_buffer_pool_allocate_on_demand() -> bool {
    media_glue::cobalt_media_is_buffer_pool_allocate_on_demand()
}

// Returns the video buffer memory budget (in bytes) before eviction begins for
// the given codec, resolution, and `bits_per_pixel` (higher for HDR).
// MODULE_IMPORT int32_t get_video_buffer_budget(VideoCodec codec,
//                                               int32_t resolution_width,
//                                               int32_t resolution_height,
//                                               int32_t bits_per_pixel);
#[inline]
pub fn cobalt_media_get_video_buffer_budget(
    codec: CobaltMediaVideoCodec,
    resolution_width: i32,
    resolution_height: i32,
    bits_per_pixel: i32,
) -> i32 {
    media_glue::cobalt_media_get_video_buffer_budget(
        codec,
        resolution_width,
        resolution_height,
        bits_per_pixel,
    )
}
