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
#[repr(u32)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum CobaltMediaType {
    Audio = 0,
    Video = 1,
}

// Types of video elementary streams that could be supported.
#[repr(u32)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum CobaltMediaVideoCodec {
    None = 0,
    H264 = 1,
    H265 = 2,
    Mpeg2 = 3,
    Theora = 4,
    Vc1 = 5,
    Av1 = 6,
    Vp8 = 7,
    Vp9 = 8,
    Av2 = 9,
}

// Types of audio elementary streams that can be supported.
#[repr(u32)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum CobaltMediaAudioCodec {
    None = 0,
    Aac = 1,
    Ac3 = 2,
    Eac3 = 3,
    Opus = 4,
    Vorbis = 5,
    Mp3 = 6,
    Flac = 7,
    Pcm = 8,
    Iamf = 9,
}

// Possible audio connector types.
#[repr(u32)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum CobaltMediaAudioConnector {
    Unknown = 0,
    Analog = 1,
    Bluetooth = 2,
    BuiltIn = 3,
    Hdmi = 4,
    // A wired remote audio output, like a remote speaker via Ethernet.
    RemoteWired = 5,
    // A wireless remote audio output, like a remote speaker via Wi-Fi.
    RemoteWireless = 6,
    // A remote audio output that is none of the other types.
    RemoteOther = 7,
    Spdif = 8,
    Usb = 9,
}

// Possible audio coding types.
#[repr(u32)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum CobaltMediaAudioCodingType {
    None = 0,
    Aac = 1,
    Ac3 = 2,
    Atrac = 3,
    Bitstream = 4,
    DolbyDigitalPlus = 5,
    Dts = 6,
    Mpeg1 = 7,
    Mpeg2 = 8,
    Mpeg3 = 9,
    Pcm = 10,
}

// Possible audio sample types.
#[repr(u32)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum CobaltMediaAudioSampleType {
    Int16Deprecated = 0,
    Float32 = 1,
}

// Possible audio frame storage types.
#[repr(u32)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum CobaltMediaAudioFrameStorageType {
    // The samples of all channels are in one buffer, those of one timestamp
    // one after another: "L0 R0 L1 R1 L2 R2 ...".
    Interleaved = 0,
    // The samples of each channel are in a buffer of their own:
    // "L0 L1 L2 ..." and "R0 R1 R2 ...".
    Planar = 1,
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
#[repr(u32)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum CobaltMediaPrimaryId {
    Reserved0 = 0,
    Bt709 = 1,
    Unspecified = 2,
    Reserved = 3,
    Bt470m = 4,
    Bt470bg = 5,
    Smpte170m = 6,
    Smpte240m = 7,
    Film = 8,
    Bt2020 = 9,
    SmpteSt4281 = 10,
    SmpteSt4312 = 11,
    SmpteSt4321 = 12,
    Unknown = 1000,
    XyzD50 = 1001,
    Custom = 1002,
}

// The values from 0 to 255 are those of Table E-4, Transfer Characteristics,
// of the H.264 specification. The values from 1000 are specific to Chrome.
#[repr(u32)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum CobaltMediaTransferId {
    Reserved0 = 0,
    Bt709 = 1,
    Unspecified = 2,
    Reserved = 3,
    Gamma22 = 4,
    Gamma28 = 5,
    Smpte170m = 6,
    Smpte240m = 7,
    Linear = 8,
    Log = 9,
    LogSqrt = 10,
    Iec6196624 = 11,
    Bt1361Ecg = 12,
    Iec6196621 = 13,
    Bt202010bit = 14,
    Bt202012bit = 15,
    SmpteSt2084 = 16,
    SmpteSt4281 = 17,
    // Hybrid-log gamma, HLG.
    AribStdB67 = 18,
    Unknown = 1000,
    Gamma24 = 1001,
    // Decodes SMPTE 2084 content into a range from 0 to 1 that suits a display
    // without HDR, more or less.
    SmpteSt2084NonHdr = 1002,
    Custom = 1003,
}

// The values from 0 to 255 are those of Table E-5, Matrix Coefficients, of
// the H.264 specification.
#[repr(u32)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum CobaltMediaMatrixId {
    Rgb = 0,
    Bt709 = 1,
    Unspecified = 2,
    Reserved = 3,
    Fcc = 4,
    Bt470bg = 5,
    Smpte170m = 6,
    Smpte240m = 7,
    Ycgco = 8,
    Bt2020NonconstantLuminance = 9,
    Bt2020ConstantLuminance = 10,
    Ydzdx = 11,
    Invalid = 255,
}

// The Range of the WebM color data.
#[repr(u32)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum CobaltMediaRangeId {
    // Not given, or not known.
    Unspecified = 0,
    // The limited range of Rec. 709: RGB values from 16 to 235.
    Limited = 1,
    // The full range: RGB values from 0 to 255.
    Full = 2,
    // Given by the transfer id and the matrix id.
    Derived = 3,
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
pub fn cobalt_media_can_play_mime_and_key_system(mime: &str, key_system: &str) -> bool {
    media_glue::cobalt_media_can_play_mime_and_key_system(mime, key_system)
}

// Says whether the player can go from a stream of `current_mime` to one of
// `new_mime` without being made again.
// MODULE_IMPORT bool can_change_type(string current_mime, string new_mime);
pub fn cobalt_media_can_change_type(current_mime: &str, new_mime: &str) -> bool {
    media_glue::cobalt_media_can_change_type(current_mime, new_mime)
}

// Gives the number of audio outputs of the device. It is at least 1.
// MODULE_IMPORT int32_t get_audio_output_count();
pub fn cobalt_media_get_audio_output_count() -> i32 {
    media_glue::cobalt_media_get_audio_output_count()
}

// Gives the audio configuration of the audio output `output_index`. The
// result is false if the device has no such output, or can't tell.
// MODULE_IMPORT bool get_audio_configuration(
//     int32_t output_index, AudioConfiguration* configuration);
pub fn cobalt_media_get_audio_configuration(
    output_index: i32,
    configuration: &mut CobaltMediaAudioConfiguration,
) -> bool {
    media_glue::cobalt_media_get_audio_configuration(output_index, configuration)
}

// The media stack allocates more memory for media buffers in units of this
// many bytes. 0: it allocates as much as it needs each time.
// MODULE_IMPORT int32_t get_buffer_allocation_unit();
pub fn cobalt_media_get_buffer_allocation_unit() -> i32 {
    media_glue::cobalt_media_get_buffer_allocation_unit()
}

// The most memory, in bytes, that the audio buffers of a media source use
// before buffers are evicted.
// MODULE_IMPORT int32_t get_audio_buffer_budget();
pub fn cobalt_media_get_audio_buffer_budget() -> i32 {
    media_glue::cobalt_media_get_audio_buffer_budget()
}

// When the buffers of a source buffer are longer than this, in microseconds,
// buffers are evicted.
// MODULE_IMPORT int64_t get_buffer_garbage_collection_duration_threshold();
pub fn cobalt_media_get_buffer_garbage_collection_duration_threshold() -> i64 {
    media_glue::cobalt_media_get_buffer_garbage_collection_duration_threshold()
}

// The memory for media buffers, in bytes, that is allocated when the system
// starts. It can be 0.
// MODULE_IMPORT int32_t get_initial_buffer_capacity();
pub fn cobalt_media_get_initial_buffer_capacity() -> i32 {
    media_glue::cobalt_media_get_initial_buffer_capacity()
}

// Whether the pool of media buffers is allocated when it is needed, and
// given back to the system when no media buffer is in use.
// MODULE_IMPORT bool is_buffer_pool_allocate_on_demand();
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
