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

// Generated from media.widl. The host API of the interface `media`: its
// constants and types, and the functions that host code implements (imports)
// and calls (exports). Do not edit.
//
// Shared media types and device capability queries, following
// starboard/media.h.
//
// To change this file, change the IDL file and run
// cobalt/wasm/tools/regen.py.

#ifndef COBALT_WASM_GEN_HOST_MEDIA_HOST_H_
#define COBALT_WASM_GEN_HOST_MEDIA_HOST_H_

#include <stddef.h>
#include <stdint.h>

#include <array>
#include <string_view>

#include "base/containers/span.h"
#include "cobalt/wasm/host/core/guest.h"
#include "cobalt/wasm/host/core/wasm_env.h"

namespace cobalt::wasm {

// Sentinel for an unknown video resolution dimension.
inline constexpr int32_t COBALT_MEDIA_VIDEO_RESOLUTION_DIMENSION_INVALID = 0;

// Sentinel for unknown video bits per pixel.
inline constexpr int32_t COBALT_MEDIA_BITS_PER_PIXEL_INVALID = 0;

// Media elementary stream types.
enum CobaltMediaType : uint32_t {
  COBALT_MEDIA_TYPE_AUDIO = 0,
  COBALT_MEDIA_TYPE_VIDEO = 1,
};

// True for the values that the enum declares.
inline constexpr bool IsValid(CobaltMediaType value) {
  switch (value) {
    case COBALT_MEDIA_TYPE_AUDIO:
    case COBALT_MEDIA_TYPE_VIDEO:
      return true;
  }
  return false;
}

// Supported video codecs.
enum CobaltMediaVideoCodec : uint32_t {
  COBALT_MEDIA_VIDEO_CODEC_NONE = 0,
  COBALT_MEDIA_VIDEO_CODEC_H264 = 1,
  COBALT_MEDIA_VIDEO_CODEC_H265 = 2,
  COBALT_MEDIA_VIDEO_CODEC_MPEG2 = 3,
  COBALT_MEDIA_VIDEO_CODEC_THEORA = 4,
  COBALT_MEDIA_VIDEO_CODEC_VC1 = 5,
  COBALT_MEDIA_VIDEO_CODEC_AV1 = 6,
  COBALT_MEDIA_VIDEO_CODEC_VP8 = 7,
  COBALT_MEDIA_VIDEO_CODEC_VP9 = 8,
  COBALT_MEDIA_VIDEO_CODEC_AV2 = 9,
};

// True for the values that the enum declares.
inline constexpr bool IsValid(CobaltMediaVideoCodec value) {
  switch (value) {
    case COBALT_MEDIA_VIDEO_CODEC_NONE:
    case COBALT_MEDIA_VIDEO_CODEC_H264:
    case COBALT_MEDIA_VIDEO_CODEC_H265:
    case COBALT_MEDIA_VIDEO_CODEC_MPEG2:
    case COBALT_MEDIA_VIDEO_CODEC_THEORA:
    case COBALT_MEDIA_VIDEO_CODEC_VC1:
    case COBALT_MEDIA_VIDEO_CODEC_AV1:
    case COBALT_MEDIA_VIDEO_CODEC_VP8:
    case COBALT_MEDIA_VIDEO_CODEC_VP9:
    case COBALT_MEDIA_VIDEO_CODEC_AV2:
      return true;
  }
  return false;
}

// Supported audio codecs.
enum CobaltMediaAudioCodec : uint32_t {
  COBALT_MEDIA_AUDIO_CODEC_NONE = 0,
  COBALT_MEDIA_AUDIO_CODEC_AAC = 1,
  COBALT_MEDIA_AUDIO_CODEC_AC3 = 2,
  COBALT_MEDIA_AUDIO_CODEC_EAC3 = 3,
  COBALT_MEDIA_AUDIO_CODEC_OPUS = 4,
  COBALT_MEDIA_AUDIO_CODEC_VORBIS = 5,
  COBALT_MEDIA_AUDIO_CODEC_MP3 = 6,
  COBALT_MEDIA_AUDIO_CODEC_FLAC = 7,
  COBALT_MEDIA_AUDIO_CODEC_PCM = 8,
  COBALT_MEDIA_AUDIO_CODEC_IAMF = 9,
};

// True for the values that the enum declares.
inline constexpr bool IsValid(CobaltMediaAudioCodec value) {
  switch (value) {
    case COBALT_MEDIA_AUDIO_CODEC_NONE:
    case COBALT_MEDIA_AUDIO_CODEC_AAC:
    case COBALT_MEDIA_AUDIO_CODEC_AC3:
    case COBALT_MEDIA_AUDIO_CODEC_EAC3:
    case COBALT_MEDIA_AUDIO_CODEC_OPUS:
    case COBALT_MEDIA_AUDIO_CODEC_VORBIS:
    case COBALT_MEDIA_AUDIO_CODEC_MP3:
    case COBALT_MEDIA_AUDIO_CODEC_FLAC:
    case COBALT_MEDIA_AUDIO_CODEC_PCM:
    case COBALT_MEDIA_AUDIO_CODEC_IAMF:
      return true;
  }
  return false;
}

// Possible audio connector types.
enum CobaltMediaAudioConnector : uint32_t {
  COBALT_MEDIA_AUDIO_CONNECTOR_UNKNOWN = 0,
  COBALT_MEDIA_AUDIO_CONNECTOR_ANALOG = 1,
  COBALT_MEDIA_AUDIO_CONNECTOR_BLUETOOTH = 2,
  COBALT_MEDIA_AUDIO_CONNECTOR_BUILT_IN = 3,
  COBALT_MEDIA_AUDIO_CONNECTOR_HDMI = 4,
  // Wired remote audio output (e.g., speaker over Ethernet).
  COBALT_MEDIA_AUDIO_CONNECTOR_REMOTE_WIRED = 5,
  // Wireless remote audio output (e.g., speaker over Wi-Fi).
  COBALT_MEDIA_AUDIO_CONNECTOR_REMOTE_WIRELESS = 6,
  // Other remote audio output.
  COBALT_MEDIA_AUDIO_CONNECTOR_REMOTE_OTHER = 7,
  COBALT_MEDIA_AUDIO_CONNECTOR_SPDIF = 8,
  COBALT_MEDIA_AUDIO_CONNECTOR_USB = 9,
};

// True for the values that the enum declares.
inline constexpr bool IsValid(CobaltMediaAudioConnector value) {
  switch (value) {
    case COBALT_MEDIA_AUDIO_CONNECTOR_UNKNOWN:
    case COBALT_MEDIA_AUDIO_CONNECTOR_ANALOG:
    case COBALT_MEDIA_AUDIO_CONNECTOR_BLUETOOTH:
    case COBALT_MEDIA_AUDIO_CONNECTOR_BUILT_IN:
    case COBALT_MEDIA_AUDIO_CONNECTOR_HDMI:
    case COBALT_MEDIA_AUDIO_CONNECTOR_REMOTE_WIRED:
    case COBALT_MEDIA_AUDIO_CONNECTOR_REMOTE_WIRELESS:
    case COBALT_MEDIA_AUDIO_CONNECTOR_REMOTE_OTHER:
    case COBALT_MEDIA_AUDIO_CONNECTOR_SPDIF:
    case COBALT_MEDIA_AUDIO_CONNECTOR_USB:
      return true;
  }
  return false;
}

// Possible audio coding types.
enum CobaltMediaAudioCodingType : uint32_t {
  COBALT_MEDIA_AUDIO_CODING_TYPE_NONE = 0,
  COBALT_MEDIA_AUDIO_CODING_TYPE_AAC = 1,
  COBALT_MEDIA_AUDIO_CODING_TYPE_AC3 = 2,
  COBALT_MEDIA_AUDIO_CODING_TYPE_ATRAC = 3,
  COBALT_MEDIA_AUDIO_CODING_TYPE_BITSTREAM = 4,
  COBALT_MEDIA_AUDIO_CODING_TYPE_DOLBY_DIGITAL_PLUS = 5,
  COBALT_MEDIA_AUDIO_CODING_TYPE_DTS = 6,
  COBALT_MEDIA_AUDIO_CODING_TYPE_MPEG1 = 7,
  COBALT_MEDIA_AUDIO_CODING_TYPE_MPEG2 = 8,
  COBALT_MEDIA_AUDIO_CODING_TYPE_MPEG3 = 9,
  COBALT_MEDIA_AUDIO_CODING_TYPE_PCM = 10,
};

// True for the values that the enum declares.
inline constexpr bool IsValid(CobaltMediaAudioCodingType value) {
  switch (value) {
    case COBALT_MEDIA_AUDIO_CODING_TYPE_NONE:
    case COBALT_MEDIA_AUDIO_CODING_TYPE_AAC:
    case COBALT_MEDIA_AUDIO_CODING_TYPE_AC3:
    case COBALT_MEDIA_AUDIO_CODING_TYPE_ATRAC:
    case COBALT_MEDIA_AUDIO_CODING_TYPE_BITSTREAM:
    case COBALT_MEDIA_AUDIO_CODING_TYPE_DOLBY_DIGITAL_PLUS:
    case COBALT_MEDIA_AUDIO_CODING_TYPE_DTS:
    case COBALT_MEDIA_AUDIO_CODING_TYPE_MPEG1:
    case COBALT_MEDIA_AUDIO_CODING_TYPE_MPEG2:
    case COBALT_MEDIA_AUDIO_CODING_TYPE_MPEG3:
    case COBALT_MEDIA_AUDIO_CODING_TYPE_PCM:
      return true;
  }
  return false;
}

// Possible audio sample types.
enum CobaltMediaAudioSampleType : uint32_t {
  COBALT_MEDIA_AUDIO_SAMPLE_TYPE_INT16_DEPRECATED = 0,
  COBALT_MEDIA_AUDIO_SAMPLE_TYPE_FLOAT32 = 1,
};

// True for the values that the enum declares.
inline constexpr bool IsValid(CobaltMediaAudioSampleType value) {
  switch (value) {
    case COBALT_MEDIA_AUDIO_SAMPLE_TYPE_INT16_DEPRECATED:
    case COBALT_MEDIA_AUDIO_SAMPLE_TYPE_FLOAT32:
      return true;
  }
  return false;
}

// Possible audio frame storage layouts.
enum CobaltMediaAudioFrameStorageType : uint32_t {
  // All channels interleaved in one buffer: "L0 R0 L1 R1 ...".
  COBALT_MEDIA_AUDIO_FRAME_STORAGE_TYPE_INTERLEAVED = 0,
  // Each channel in its own buffer: "L0 L1 ..." and "R0 R1 ...".
  COBALT_MEDIA_AUDIO_FRAME_STORAGE_TYPE_PLANAR = 1,
};

// True for the values that the enum declares.
inline constexpr bool IsValid(CobaltMediaAudioFrameStorageType value) {
  switch (value) {
    case COBALT_MEDIA_AUDIO_FRAME_STORAGE_TYPE_INTERLEAVED:
    case COBALT_MEDIA_AUDIO_FRAME_STORAGE_TYPE_PLANAR:
      return true;
  }
  return false;
}

// SMPTE 2086 mastering display color volume. Chromaticities are CIE 1931 in
// [0, 1]; luminances are in cd/m^2 in [0, 9999.99].
struct CobaltMediaMasteringMetadata {
  float primary_r_chromaticity_x;
  float primary_r_chromaticity_y;
  float primary_g_chromaticity_x;
  float primary_g_chromaticity_y;
  float primary_b_chromaticity_x;
  float primary_b_chromaticity_y;
  float white_point_chromaticity_x;
  float white_point_chromaticity_y;
  float luminance_max;
  float luminance_min;
};
static_assert(sizeof(CobaltMediaMasteringMetadata) == 40 &&
              alignof(CobaltMediaMasteringMetadata) == 4);
static_assert(offsetof(CobaltMediaMasteringMetadata,
                       primary_r_chromaticity_x) == 0);
static_assert(offsetof(CobaltMediaMasteringMetadata,
                       primary_r_chromaticity_y) == 4);
static_assert(offsetof(CobaltMediaMasteringMetadata,
                       primary_g_chromaticity_x) == 8);
static_assert(offsetof(CobaltMediaMasteringMetadata,
                       primary_g_chromaticity_y) == 12);
static_assert(offsetof(CobaltMediaMasteringMetadata,
                       primary_b_chromaticity_x) == 16);
static_assert(offsetof(CobaltMediaMasteringMetadata,
                       primary_b_chromaticity_y) == 20);
static_assert(offsetof(CobaltMediaMasteringMetadata,
                       white_point_chromaticity_x) == 24);
static_assert(offsetof(CobaltMediaMasteringMetadata,
                       white_point_chromaticity_y) == 28);
static_assert(offsetof(CobaltMediaMasteringMetadata, luminance_max) == 32);
static_assert(offsetof(CobaltMediaMasteringMetadata, luminance_min) == 36);

// Values 0..255 follow H.264 Table E-3 (Colour Primaries); 1000+ are
// Chrome-specific.
enum CobaltMediaPrimaryId : uint32_t {
  COBALT_MEDIA_PRIMARY_ID_RESERVED0 = 0,
  COBALT_MEDIA_PRIMARY_ID_BT709 = 1,
  COBALT_MEDIA_PRIMARY_ID_UNSPECIFIED = 2,
  COBALT_MEDIA_PRIMARY_ID_RESERVED = 3,
  COBALT_MEDIA_PRIMARY_ID_BT470M = 4,
  COBALT_MEDIA_PRIMARY_ID_BT470BG = 5,
  COBALT_MEDIA_PRIMARY_ID_SMPTE170M = 6,
  COBALT_MEDIA_PRIMARY_ID_SMPTE240M = 7,
  COBALT_MEDIA_PRIMARY_ID_FILM = 8,
  COBALT_MEDIA_PRIMARY_ID_BT2020 = 9,
  COBALT_MEDIA_PRIMARY_ID_SMPTE_ST428_1 = 10,
  COBALT_MEDIA_PRIMARY_ID_SMPTE_ST431_2 = 11,
  COBALT_MEDIA_PRIMARY_ID_SMPTE_ST432_1 = 12,
  COBALT_MEDIA_PRIMARY_ID_UNKNOWN = 1000,
  COBALT_MEDIA_PRIMARY_ID_XYZ_D50 = 1001,
  COBALT_MEDIA_PRIMARY_ID_CUSTOM = 1002,
};

// True for the values that the enum declares.
inline constexpr bool IsValid(CobaltMediaPrimaryId value) {
  switch (value) {
    case COBALT_MEDIA_PRIMARY_ID_RESERVED0:
    case COBALT_MEDIA_PRIMARY_ID_BT709:
    case COBALT_MEDIA_PRIMARY_ID_UNSPECIFIED:
    case COBALT_MEDIA_PRIMARY_ID_RESERVED:
    case COBALT_MEDIA_PRIMARY_ID_BT470M:
    case COBALT_MEDIA_PRIMARY_ID_BT470BG:
    case COBALT_MEDIA_PRIMARY_ID_SMPTE170M:
    case COBALT_MEDIA_PRIMARY_ID_SMPTE240M:
    case COBALT_MEDIA_PRIMARY_ID_FILM:
    case COBALT_MEDIA_PRIMARY_ID_BT2020:
    case COBALT_MEDIA_PRIMARY_ID_SMPTE_ST428_1:
    case COBALT_MEDIA_PRIMARY_ID_SMPTE_ST431_2:
    case COBALT_MEDIA_PRIMARY_ID_SMPTE_ST432_1:
    case COBALT_MEDIA_PRIMARY_ID_UNKNOWN:
    case COBALT_MEDIA_PRIMARY_ID_XYZ_D50:
    case COBALT_MEDIA_PRIMARY_ID_CUSTOM:
      return true;
  }
  return false;
}

// Values 0..255 follow H.264 Table E-4 (Transfer Characteristics); 1000+ are
// Chrome-specific.
enum CobaltMediaTransferId : uint32_t {
  COBALT_MEDIA_TRANSFER_ID_RESERVED0 = 0,
  COBALT_MEDIA_TRANSFER_ID_BT709 = 1,
  COBALT_MEDIA_TRANSFER_ID_UNSPECIFIED = 2,
  COBALT_MEDIA_TRANSFER_ID_RESERVED = 3,
  COBALT_MEDIA_TRANSFER_ID_GAMMA22 = 4,
  COBALT_MEDIA_TRANSFER_ID_GAMMA28 = 5,
  COBALT_MEDIA_TRANSFER_ID_SMPTE170M = 6,
  COBALT_MEDIA_TRANSFER_ID_SMPTE240M = 7,
  COBALT_MEDIA_TRANSFER_ID_LINEAR = 8,
  COBALT_MEDIA_TRANSFER_ID_LOG = 9,
  COBALT_MEDIA_TRANSFER_ID_LOG_SQRT = 10,
  COBALT_MEDIA_TRANSFER_ID_IEC61966_2_4 = 11,
  COBALT_MEDIA_TRANSFER_ID_BT1361_ECG = 12,
  COBALT_MEDIA_TRANSFER_ID_IEC61966_2_1 = 13,
  COBALT_MEDIA_TRANSFER_ID_BT2020_10BIT = 14,
  COBALT_MEDIA_TRANSFER_ID_BT2020_12BIT = 15,
  COBALT_MEDIA_TRANSFER_ID_SMPTE_ST2084 = 16,
  COBALT_MEDIA_TRANSFER_ID_SMPTE_ST428_1 = 17,
  // Hybrid-Log Gamma (HLG).
  COBALT_MEDIA_TRANSFER_ID_ARIB_STD_B67 = 18,
  COBALT_MEDIA_TRANSFER_ID_UNKNOWN = 1000,
  COBALT_MEDIA_TRANSFER_ID_GAMMA24 = 1001,
  // Decodes SMPTE 2084 into [0, 1] for non-HDR displays.
  COBALT_MEDIA_TRANSFER_ID_SMPTE_ST2084_NON_HDR = 1002,
  COBALT_MEDIA_TRANSFER_ID_CUSTOM = 1003,
};

// True for the values that the enum declares.
inline constexpr bool IsValid(CobaltMediaTransferId value) {
  switch (value) {
    case COBALT_MEDIA_TRANSFER_ID_RESERVED0:
    case COBALT_MEDIA_TRANSFER_ID_BT709:
    case COBALT_MEDIA_TRANSFER_ID_UNSPECIFIED:
    case COBALT_MEDIA_TRANSFER_ID_RESERVED:
    case COBALT_MEDIA_TRANSFER_ID_GAMMA22:
    case COBALT_MEDIA_TRANSFER_ID_GAMMA28:
    case COBALT_MEDIA_TRANSFER_ID_SMPTE170M:
    case COBALT_MEDIA_TRANSFER_ID_SMPTE240M:
    case COBALT_MEDIA_TRANSFER_ID_LINEAR:
    case COBALT_MEDIA_TRANSFER_ID_LOG:
    case COBALT_MEDIA_TRANSFER_ID_LOG_SQRT:
    case COBALT_MEDIA_TRANSFER_ID_IEC61966_2_4:
    case COBALT_MEDIA_TRANSFER_ID_BT1361_ECG:
    case COBALT_MEDIA_TRANSFER_ID_IEC61966_2_1:
    case COBALT_MEDIA_TRANSFER_ID_BT2020_10BIT:
    case COBALT_MEDIA_TRANSFER_ID_BT2020_12BIT:
    case COBALT_MEDIA_TRANSFER_ID_SMPTE_ST2084:
    case COBALT_MEDIA_TRANSFER_ID_SMPTE_ST428_1:
    case COBALT_MEDIA_TRANSFER_ID_ARIB_STD_B67:
    case COBALT_MEDIA_TRANSFER_ID_UNKNOWN:
    case COBALT_MEDIA_TRANSFER_ID_GAMMA24:
    case COBALT_MEDIA_TRANSFER_ID_SMPTE_ST2084_NON_HDR:
    case COBALT_MEDIA_TRANSFER_ID_CUSTOM:
      return true;
  }
  return false;
}

// Values 0..255 follow H.264 Table E-5 (Matrix Coefficients).
enum CobaltMediaMatrixId : uint32_t {
  COBALT_MEDIA_MATRIX_ID_RGB = 0,
  COBALT_MEDIA_MATRIX_ID_BT709 = 1,
  COBALT_MEDIA_MATRIX_ID_UNSPECIFIED = 2,
  COBALT_MEDIA_MATRIX_ID_RESERVED = 3,
  COBALT_MEDIA_MATRIX_ID_FCC = 4,
  COBALT_MEDIA_MATRIX_ID_BT470BG = 5,
  COBALT_MEDIA_MATRIX_ID_SMPTE170M = 6,
  COBALT_MEDIA_MATRIX_ID_SMPTE240M = 7,
  COBALT_MEDIA_MATRIX_ID_YCGCO = 8,
  COBALT_MEDIA_MATRIX_ID_BT2020_NONCONSTANT_LUMINANCE = 9,
  COBALT_MEDIA_MATRIX_ID_BT2020_CONSTANT_LUMINANCE = 10,
  COBALT_MEDIA_MATRIX_ID_YDZDX = 11,
  COBALT_MEDIA_MATRIX_ID_INVALID = 255,
};

// True for the values that the enum declares.
inline constexpr bool IsValid(CobaltMediaMatrixId value) {
  switch (value) {
    case COBALT_MEDIA_MATRIX_ID_RGB:
    case COBALT_MEDIA_MATRIX_ID_BT709:
    case COBALT_MEDIA_MATRIX_ID_UNSPECIFIED:
    case COBALT_MEDIA_MATRIX_ID_RESERVED:
    case COBALT_MEDIA_MATRIX_ID_FCC:
    case COBALT_MEDIA_MATRIX_ID_BT470BG:
    case COBALT_MEDIA_MATRIX_ID_SMPTE170M:
    case COBALT_MEDIA_MATRIX_ID_SMPTE240M:
    case COBALT_MEDIA_MATRIX_ID_YCGCO:
    case COBALT_MEDIA_MATRIX_ID_BT2020_NONCONSTANT_LUMINANCE:
    case COBALT_MEDIA_MATRIX_ID_BT2020_CONSTANT_LUMINANCE:
    case COBALT_MEDIA_MATRIX_ID_YDZDX:
    case COBALT_MEDIA_MATRIX_ID_INVALID:
      return true;
  }
  return false;
}

// WebM color value range.
enum CobaltMediaRangeId : uint32_t {
  // Unspecified or unknown.
  COBALT_MEDIA_RANGE_ID_UNSPECIFIED = 0,
  // Limited Rec. 709 range (RGB 16..235).
  COBALT_MEDIA_RANGE_ID_LIMITED = 1,
  // Full range (RGB 0..255).
  COBALT_MEDIA_RANGE_ID_FULL = 2,
  // Derived from transfer and matrix IDs.
  COBALT_MEDIA_RANGE_ID_DERIVED = 3,
};

// True for the values that the enum declares.
inline constexpr bool IsValid(CobaltMediaRangeId value) {
  switch (value) {
    case COBALT_MEDIA_RANGE_ID_UNSPECIFIED:
    case COBALT_MEDIA_RANGE_ID_LIMITED:
    case COBALT_MEDIA_RANGE_ID_FULL:
    case COBALT_MEDIA_RANGE_ID_DERIVED:
      return true;
  }
  return false;
}

// Color space and HDR metadata (HDR10, WebM/VP9 HDR).
struct CobaltMediaColorMetadata {
  // Decoded bits per channel (0 if unspecified).
  uint32_t bits_per_channel;
  // Cr/Cb chroma subsampling factors (pixels removed per kept pixel); both
  // are 1 for 4:2:0.
  uint32_t chroma_subsampling_horizontal;
  uint32_t chroma_subsampling_vertical;
  // Additional Cb-only subsampling on top of chroma_subsampling_*.
  uint32_t cb_subsampling_horizontal;
  uint32_t cb_subsampling_vertical;
  // Chroma siting: 0 = unspecified, 1 = left/top collocated, 2 = half.
  uint32_t chroma_siting_horizontal;
  uint32_t chroma_siting_vertical;
  // SMPTE 2086 mastering display metadata.
  CobaltMediaMasteringMetadata mastering_metadata;
  // Max content light level and max frame-average light level (cd/m^2).
  uint32_t max_cll;
  uint32_t max_fall;
  // Color space.
  CobaltMediaPrimaryId primaries;
  CobaltMediaTransferId transfer;
  CobaltMediaMatrixId matrix;
  CobaltMediaRangeId range;
  // Used only when `primaries` is CUSTOM: first three rows of the 4x4
  // row-major transform matrix (implicit last row is [0, 0, 0, 1]).
  std::array<float, 12> custom_primary_matrix;
};
static_assert(sizeof(CobaltMediaColorMetadata) == 140 &&
              alignof(CobaltMediaColorMetadata) == 4);
static_assert(offsetof(CobaltMediaColorMetadata, bits_per_channel) == 0);
static_assert(offsetof(CobaltMediaColorMetadata,
                       chroma_subsampling_horizontal) == 4);
static_assert(offsetof(CobaltMediaColorMetadata, chroma_subsampling_vertical) ==
              8);
static_assert(offsetof(CobaltMediaColorMetadata, cb_subsampling_horizontal) ==
              12);
static_assert(offsetof(CobaltMediaColorMetadata, cb_subsampling_vertical) ==
              16);
static_assert(offsetof(CobaltMediaColorMetadata, chroma_siting_horizontal) ==
              20);
static_assert(offsetof(CobaltMediaColorMetadata, chroma_siting_vertical) == 24);
static_assert(offsetof(CobaltMediaColorMetadata, mastering_metadata) == 28);
static_assert(offsetof(CobaltMediaColorMetadata, max_cll) == 68);
static_assert(offsetof(CobaltMediaColorMetadata, max_fall) == 72);
static_assert(offsetof(CobaltMediaColorMetadata, primaries) == 76);
static_assert(offsetof(CobaltMediaColorMetadata, transfer) == 80);
static_assert(offsetof(CobaltMediaColorMetadata, matrix) == 84);
static_assert(offsetof(CobaltMediaColorMetadata, range) == 88);
static_assert(offsetof(CobaltMediaColorMetadata, custom_primary_matrix) == 92);

// True if all of its enums are declared.
inline constexpr bool IsValid(const CobaltMediaColorMetadata& value) {
  return IsValid(value.primaries) && IsValid(value.transfer) &&
         IsValid(value.matrix) && IsValid(value.range);
}

// Video stream configuration for a player or decoder.
struct CobaltMediaVideoStreamInfo {
  CobaltMediaVideoCodec codec;
  // Stream MIME type, or empty if unknown or `codec` is NONE.
  std::string_view mime;
  // Upper bound on stream parameters in can_play_mime_and_key_system() syntax
  // (e.g., "width=1920; height=1080; framerate=15;") to let the platform pick
  // a lighter pipeline. Empty if unknown.
  std::string_view max_video_capabilities;
  // Frame dimensions in pixels; only changes on key frames.
  int32_t frame_width;
  int32_t frame_height;
  // Updated on frames where it may change (e.g., key frames).
  CobaltMediaColorMetadata color_metadata;
};

namespace guest {

// `CobaltMediaVideoStreamInfo` as it is in the guest's memory and in a payload.
struct CobaltMediaVideoStreamInfo {
  CobaltMediaVideoCodec codec;
  guest::string_view mime;
  guest::string_view max_video_capabilities;
  int32_t frame_width;
  int32_t frame_height;
  CobaltMediaColorMetadata color_metadata;
};
static_assert(sizeof(CobaltMediaVideoStreamInfo) == 168 &&
              alignof(CobaltMediaVideoStreamInfo) == 4);
static_assert(offsetof(CobaltMediaVideoStreamInfo, codec) == 0);
static_assert(offsetof(CobaltMediaVideoStreamInfo, mime) == 4);
static_assert(offsetof(CobaltMediaVideoStreamInfo, max_video_capabilities) ==
              12);
static_assert(offsetof(CobaltMediaVideoStreamInfo, frame_width) == 20);
static_assert(offsetof(CobaltMediaVideoStreamInfo, frame_height) == 24);
static_assert(offsetof(CobaltMediaVideoStreamInfo, color_metadata) == 28);

}  // namespace guest

// Configuration of a single audio output.
struct CobaltMediaAudioConfiguration {
  // UNKNOWN if unavailable.
  CobaltMediaAudioConnector connector;
  // Expected output latency in microseconds, or 0 if unknown.
  alignas(8) int64_t latency;
  // Audio coding used on this output.
  CobaltMediaAudioCodingType coding_type;
  // Currently supported channel count; 0 if unknown (assume stereo).
  int32_t number_of_channels;
};
static_assert(sizeof(CobaltMediaAudioConfiguration) == 24 &&
              alignof(CobaltMediaAudioConfiguration) == 8);
static_assert(offsetof(CobaltMediaAudioConfiguration, connector) == 0);
static_assert(offsetof(CobaltMediaAudioConfiguration, latency) == 8);
static_assert(offsetof(CobaltMediaAudioConfiguration, coding_type) == 16);
static_assert(offsetof(CobaltMediaAudioConfiguration, number_of_channels) ==
              20);

// True if all of its enums are declared.
inline constexpr bool IsValid(const CobaltMediaAudioConfiguration& value) {
  return IsValid(value.connector) && IsValid(value.coding_type);
}

// Audio stream configuration for a player or decoder.
struct CobaltMediaAudioStreamInfo {
  CobaltMediaAudioCodec codec;
  // Stream MIME type, or empty if unknown or `codec` is NONE.
  std::string_view mime;
  // Channel count (1 = mono, 2 = stereo).
  uint32_t number_of_channels;
  uint32_t samples_per_second;
  // Bit depth (e.g., 8 or 16).
  uint32_t bits_per_sample;
  // ISO/IEC 14496-3 section 1.6.2.1 AudioSpecificConfig.
  base::span<const uint8_t> audio_specific_config;
};

namespace guest {

// `CobaltMediaAudioStreamInfo` as it is in the guest's memory and in a payload.
struct CobaltMediaAudioStreamInfo {
  CobaltMediaAudioCodec codec;
  guest::string_view mime;
  uint32_t number_of_channels;
  uint32_t samples_per_second;
  uint32_t bits_per_sample;
  guest::span<const uint8_t> audio_specific_config;
};
static_assert(sizeof(CobaltMediaAudioStreamInfo) == 32 &&
              alignof(CobaltMediaAudioStreamInfo) == 4);
static_assert(offsetof(CobaltMediaAudioStreamInfo, codec) == 0);
static_assert(offsetof(CobaltMediaAudioStreamInfo, mime) == 4);
static_assert(offsetof(CobaltMediaAudioStreamInfo, number_of_channels) == 12);
static_assert(offsetof(CobaltMediaAudioStreamInfo, samples_per_second) == 16);
static_assert(offsetof(CobaltMediaAudioStreamInfo, bits_per_sample) == 20);
static_assert(offsetof(CobaltMediaAudioStreamInfo, audio_specific_config) ==
              24);

}  // namespace guest

// Imports: the host implements these.

// Returns whether `mime` (e.g., "video/mp4; codecs=\"avc1.42001E\"") encrypted
// with `key_system` (lowercase, e.g., "com.example.somesystem", with optional
// ';'-separated attributes; empty for clear media) is playable. Also returns
// true when playability cannot be determined without trying (e.g., no codec
// specified).
// MODULE_IMPORT bool can_play_mime_and_key_system(string mime,
//                                                 string key_system);
bool cobalt_media_can_play_mime_and_key_system(const WasmEnvPtr& env,
                                               std::string_view mime,
                                               std::string_view key_system);

// Returns whether a player can switch from `current_mime` to `new_mime`
// without being recreated.
// MODULE_IMPORT bool can_change_type(string current_mime, string new_mime);
bool cobalt_media_can_change_type(const WasmEnvPtr& env,
                                  std::string_view current_mime,
                                  std::string_view new_mime);

// Returns the number of audio outputs on the device (at least 1).
// MODULE_IMPORT int32_t get_audio_output_count();
int32_t cobalt_media_get_audio_output_count(const WasmEnvPtr& env);

// Writes the configuration of audio output `output_index` into
// `configuration`. Returns false if the index is invalid or unavailable.
// MODULE_IMPORT bool get_audio_configuration(
//     int32_t output_index, AudioConfiguration* configuration);
bool cobalt_media_get_audio_configuration(
    const WasmEnvPtr& env,
    int32_t output_index,
    CobaltMediaAudioConfiguration* configuration);

// Returns the allocation granularity in bytes for media buffers, or 0 if
// buffers are allocated to exact requested sizes.
// MODULE_IMPORT int32_t get_buffer_allocation_unit();
int32_t cobalt_media_get_buffer_allocation_unit(const WasmEnvPtr& env);

// Returns the audio buffer memory budget (in bytes) before eviction begins.
// MODULE_IMPORT int32_t get_audio_buffer_budget();
int32_t cobalt_media_get_audio_buffer_budget(const WasmEnvPtr& env);

// Returns the buffered duration threshold (in microseconds) above which source
// buffers evict data.
// MODULE_IMPORT int64_t get_buffer_garbage_collection_duration_threshold();
int64_t cobalt_media_get_buffer_garbage_collection_duration_threshold(
    const WasmEnvPtr& env);

// Returns the media buffer memory (in bytes) pre-allocated at startup (may be
// 0).
// MODULE_IMPORT int32_t get_initial_buffer_capacity();
int32_t cobalt_media_get_initial_buffer_capacity(const WasmEnvPtr& env);

// Returns whether the media buffer pool is allocated on demand and released
// when no buffers are in use.
// MODULE_IMPORT bool is_buffer_pool_allocate_on_demand();
bool cobalt_media_is_buffer_pool_allocate_on_demand(const WasmEnvPtr& env);

// Returns the video buffer memory budget (in bytes) before eviction begins for
// the given codec, resolution, and `bits_per_pixel` (higher for HDR).
// MODULE_IMPORT int32_t get_video_buffer_budget(VideoCodec codec,
//                                               int32_t resolution_width,
//                                               int32_t resolution_height,
//                                               int32_t bits_per_pixel);
int32_t cobalt_media_get_video_buffer_budget(const WasmEnvPtr& env,
                                             CobaltMediaVideoCodec codec,
                                             int32_t resolution_width,
                                             int32_t resolution_height,
                                             int32_t bits_per_pixel);

}  // namespace cobalt::wasm

#endif  // COBALT_WASM_GEN_HOST_MEDIA_HOST_H_
