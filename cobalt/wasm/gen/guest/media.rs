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

// The media definitions that the decoder and the player interfaces share, and
// what the device can play. It follows starboard/media.h.

use crate::media_glue;

// Value used when the resolution of a video is not known.
pub const COBALT_MEDIA_VIDEO_RESOLUTION_DIMENSION_INVALID: i32 = 0;

// Value used when the bits per pixel of a video are not known.
pub const COBALT_MEDIA_BITS_PER_PIXEL_INVALID: i32 = 0;

// Types of media component streams.
#[repr(transparent)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct CobaltMediaType(pub u32);

impl CobaltMediaType {
    pub const AUDIO: Self = Self(0);
    pub const VIDEO: Self = Self(1);
}

// Types of video elementary streams that could be supported.
#[repr(transparent)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct CobaltMediaVideoCodec(pub u32);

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
}

// Types of audio elementary streams that can be supported.
#[repr(transparent)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct CobaltMediaAudioCodec(pub u32);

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
}

// Possible audio connector types.
#[repr(transparent)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct CobaltMediaAudioConnector(pub u32);

impl CobaltMediaAudioConnector {
    pub const UNKNOWN: Self = Self(0);
    pub const ANALOG: Self = Self(1);
    pub const BLUETOOTH: Self = Self(2);
    pub const BUILT_IN: Self = Self(3);
    pub const HDMI: Self = Self(4);
    // A wired remote audio output, like a remote speaker via Ethernet.
    pub const REMOTE_WIRED: Self = Self(5);
    // A wireless remote audio output, like a remote speaker via Wi-Fi.
    pub const REMOTE_WIRELESS: Self = Self(6);
    // A remote audio output that is none of the other types.
    pub const REMOTE_OTHER: Self = Self(7);
    pub const SPDIF: Self = Self(8);
    pub const USB: Self = Self(9);
}

// Possible audio coding types.
#[repr(transparent)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct CobaltMediaAudioCodingType(pub u32);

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
}

// Possible audio sample types.
#[repr(transparent)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct CobaltMediaAudioSampleType(pub u32);

impl CobaltMediaAudioSampleType {
    pub const INT16_DEPRECATED: Self = Self(0);
    pub const FLOAT32: Self = Self(1);
}

// Possible audio frame storage types.
#[repr(transparent)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct CobaltMediaAudioFrameStorageType(pub u32);

impl CobaltMediaAudioFrameStorageType {
    // The samples of all channels are in one buffer, those of one timestamp
    // one after another: "L0 R0 L1 R1 L2 R2 ...".
    pub const INTERLEAVED: Self = Self(0);
    // The samples of each channel are in a buffer of their own:
    // "L0 L1 L2 ..." and "R0 R1 R2 ...".
    pub const PLANAR: Self = Self(1);
}

// SMPTE 2086 mastering data: the color volume of the display that was used
// to master the video. The chromaticity coordinates are those of CIE 1931,
// in the range [0, 1]. The luminances are in candelas per square meter, in
// the range [0, 9999.99].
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

// The values from 0 to 255 are those of Table E-3, Colour Primaries, of the
// H.264 specification. The values from 1000 are specific to Chrome.
#[repr(transparent)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct CobaltMediaPrimaryId(pub u32);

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
}

// The values from 0 to 255 are those of Table E-4, Transfer Characteristics,
// of the H.264 specification. The values from 1000 are specific to Chrome.
#[repr(transparent)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct CobaltMediaTransferId(pub u32);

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
    // Hybrid-log gamma, HLG.
    pub const ARIB_STD_B67: Self = Self(18);
    pub const UNKNOWN: Self = Self(1000);
    pub const GAMMA24: Self = Self(1001);
    // Decodes SMPTE 2084 content into a range from 0 to 1 that suits a display
    // without HDR, more or less.
    pub const SMPTE_ST2084_NON_HDR: Self = Self(1002);
    pub const CUSTOM: Self = Self(1003);
}

// The values from 0 to 255 are those of Table E-5, Matrix Coefficients, of
// the H.264 specification.
#[repr(transparent)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct CobaltMediaMatrixId(pub u32);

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
}

// The Range of the WebM color data.
#[repr(transparent)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct CobaltMediaRangeId(pub u32);

impl CobaltMediaRangeId {
    // Not given, or not known.
    pub const UNSPECIFIED: Self = Self(0);
    // The limited range of Rec. 709: RGB values from 16 to 235.
    pub const LIMITED: Self = Self(1);
    // The full range: RGB values from 0 to 255.
    pub const FULL: Self = Self(2);
    // Given by the transfer id and the matrix id.
    pub const DERIVED: Self = Self(3);
}

// The HDR metadata that HDR10 and the HDR formats of WebM and VP9 share, and
// the color space.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct CobaltMediaColorMetadata {
    // The decoded bits of a channel. 0: not given.
    pub bits_per_channel: u32,
    // How many pixels are removed in the Cr and Cb channels for each pixel
    // that is kept, horizontally and vertically. For 4:2:0 both are 1.
    pub chroma_subsampling_horizontal: u32,
    pub chroma_subsampling_vertical: u32,
    // The same for the Cb channel alone, in addition to the two above.
    pub cb_subsampling_horizontal: u32,
    pub cb_subsampling_vertical: u32,
    // How chroma is sited. 0: unspecified, 1: left or top collocated, 2: half.
    pub chroma_siting_horizontal: u32,
    pub chroma_siting_vertical: u32,
    // HDR metadata: the SMPTE 2086 mastering data.
    pub mastering_metadata: CobaltMediaMasteringMetadata,
    // HDR metadata: the most light of one pixel (maximum content light level),
    // and of one whole frame (maximum frame-average light level), in candelas
    // per square meter.
    pub max_cll: u32,
    pub max_fall: u32,
    // Color space.
    pub primaries: CobaltMediaPrimaryId,
    pub transfer: CobaltMediaTransferId,
    pub matrix: CobaltMediaMatrixId,
    pub range: CobaltMediaRangeId,
    // Color space: used only if `primaries` is CUSTOM. The first three rows of
    // the 4 x 4 transform matrix, row by row. Its last row is (0, 0, 0, 1).
    pub custom_primary_matrix: [f32; 12],
}

// What the decoder or the player needs to know of a video stream.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct CobaltMediaVideoStreamInfo<'a> {
    pub codec: CobaltMediaVideoCodec,
    // The mime of the stream. Empty if it is not known, or if `codec` is NONE.
    pub mime: &'a str,
    // The most that the app will ask for, in the form of the mime parameters
    // of can_play_mime_and_key_system(): "width=1920; height=1080;
    // framerate=15;". The app gives no stream beyond it, so the platform can
    // set up a cheaper pipeline. Empty if it is not known.
    pub max_video_capabilities: &'a str,
    // The size of a frame, in pixels. It changes only on a key frame.
    pub frame_width: i32,
    pub frame_height: i32,
    // Given on the frames where it can have changed, such as key frames.
    pub color_metadata: CobaltMediaColorMetadata,
}

// The audio configuration of one audio output.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct CobaltMediaAudioConfiguration {
    // UNKNOWN if the device can't tell.
    pub connector: CobaltMediaAudioConnector,
    // The latency of audio over this output that is to be expected, in
    // microseconds. 0 if the device can't tell.
    pub latency: i64,
    // The audio coding that this connection uses.
    pub coding_type: CobaltMediaAudioCodingType,
    // How many audio channels this output supports now. 0 if the device can't
    // tell: the caller can then assume stereo.
    pub number_of_channels: i32,
}

// What the decoder or the player needs to know of an audio stream.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct CobaltMediaAudioStreamInfo<'a> {
    pub codec: CobaltMediaAudioCodec,
    // The mime of the stream. Empty if it is not known, or if `codec` is NONE.
    pub mime: &'a str,
    // 1 for mono, 2 for stereo.
    pub number_of_channels: u32,
    pub samples_per_second: u32,
    // The bit depth, such as 8 or 16.
    pub bits_per_sample: u32,
    // The AudioSpecificConfig of ISO/IEC 14496-3, section 1.6.2.1.
    pub audio_specific_config: &'a [u8],
}

// Imports: app code calls these.

// Says whether media of `mime`, encrypted with `key_system`, can be played.
// `mime` is such as "video/webm" or "video/mp4; codecs=\"avc1.42001E\"", with
// any parameters. `key_system` is a lower-case name such as
// "com.example.somesystem", which can have attributes after a ';'. If it is
// empty, the answer is for media that is not encrypted. The result is true
// also if the device can't tell without playing the media, as for a mime
// that names no codec.
// MODULE_IMPORT bool can_play_mime_and_key_system(string mime,
//                                                 string key_system);
#[inline]
pub fn cobalt_media_can_play_mime_and_key_system(mime: &str, key_system: &str) -> bool {
    media_glue::cobalt_media_can_play_mime_and_key_system(mime, key_system)
}

// Says whether the player can go from a stream of `current_mime` to one of
// `new_mime` without being made again.
// MODULE_IMPORT bool can_change_type(string current_mime, string new_mime);
#[inline]
pub fn cobalt_media_can_change_type(current_mime: &str, new_mime: &str) -> bool {
    media_glue::cobalt_media_can_change_type(current_mime, new_mime)
}

// Gives the number of audio outputs of the device. It is at least 1.
// MODULE_IMPORT int32_t get_audio_output_count();
#[inline]
pub fn cobalt_media_get_audio_output_count() -> i32 {
    media_glue::cobalt_media_get_audio_output_count()
}

// Gives the audio configuration of the audio output `output_index`. The
// result is false if the device has no such output, or can't tell.
// MODULE_IMPORT bool get_audio_configuration(
//     int32_t output_index, AudioConfiguration* configuration);
#[inline]
pub fn cobalt_media_get_audio_configuration(
    output_index: i32,
    configuration: &mut CobaltMediaAudioConfiguration,
) -> bool {
    media_glue::cobalt_media_get_audio_configuration(output_index, configuration)
}

// The media stack allocates more memory for media buffers in units of this
// many bytes. 0: it allocates as much as it needs each time.
// MODULE_IMPORT int32_t get_buffer_allocation_unit();
#[inline]
pub fn cobalt_media_get_buffer_allocation_unit() -> i32 {
    media_glue::cobalt_media_get_buffer_allocation_unit()
}

// The most memory, in bytes, that the audio buffers of a media source use
// before buffers are evicted.
// MODULE_IMPORT int32_t get_audio_buffer_budget();
#[inline]
pub fn cobalt_media_get_audio_buffer_budget() -> i32 {
    media_glue::cobalt_media_get_audio_buffer_budget()
}

// When the buffers of a source buffer are longer than this, in microseconds,
// buffers are evicted.
// MODULE_IMPORT int64_t get_buffer_garbage_collection_duration_threshold();
#[inline]
pub fn cobalt_media_get_buffer_garbage_collection_duration_threshold() -> i64 {
    media_glue::cobalt_media_get_buffer_garbage_collection_duration_threshold()
}

// The memory for media buffers, in bytes, that is allocated when the system
// starts. It can be 0.
// MODULE_IMPORT int32_t get_initial_buffer_capacity();
#[inline]
pub fn cobalt_media_get_initial_buffer_capacity() -> i32 {
    media_glue::cobalt_media_get_initial_buffer_capacity()
}

// Whether the pool of media buffers is allocated when it is needed, and
// given back to the system when no media buffer is in use.
// MODULE_IMPORT bool is_buffer_pool_allocate_on_demand();
#[inline]
pub fn cobalt_media_is_buffer_pool_allocate_on_demand() -> bool {
    media_glue::cobalt_media_is_buffer_pool_allocate_on_demand()
}

// The most memory, in bytes, that the video buffers of a media source use
// before buffers are evicted, for a video of this codec and resolution.
// `bits_per_pixel` is larger for HDR video.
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
