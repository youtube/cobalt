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
// The media definitions that the decoder and the player interfaces share, and
// what the device can play. It follows starboard/media.h.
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

// Value used when the resolution of a video is not known.
inline constexpr int32_t COBALT_MEDIA_VIDEO_RESOLUTION_DIMENSION_INVALID = 0;

// Value used when the bits per pixel of a video are not known.
inline constexpr int32_t COBALT_MEDIA_BITS_PER_PIXEL_INVALID = 0;

// Types of media component streams.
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

// Types of video elementary streams that could be supported.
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

// Types of audio elementary streams that can be supported.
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
  // A wired remote audio output, like a remote speaker via Ethernet.
  COBALT_MEDIA_AUDIO_CONNECTOR_REMOTE_WIRED = 5,
  // A wireless remote audio output, like a remote speaker via Wi-Fi.
  COBALT_MEDIA_AUDIO_CONNECTOR_REMOTE_WIRELESS = 6,
  // A remote audio output that is none of the other types.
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

// Possible audio frame storage types.
enum CobaltMediaAudioFrameStorageType : uint32_t {
  // The samples of all channels are in one buffer, those of one timestamp
  // one after another: "L0 R0 L1 R1 L2 R2 ...".
  COBALT_MEDIA_AUDIO_FRAME_STORAGE_TYPE_INTERLEAVED = 0,
  // The samples of each channel are in a buffer of their own:
  // "L0 L1 L2 ..." and "R0 R1 R2 ...".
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

// SMPTE 2086 mastering data: the color volume of the display that was used
// to master the video. The chromaticity coordinates are those of CIE 1931,
// in the range [0, 1]. The luminances are in candelas per square meter, in
// the range [0, 9999.99].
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

// The values from 0 to 255 are those of Table E-3, Colour Primaries, of the
// H.264 specification. The values from 1000 are specific to Chrome.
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

// The values from 0 to 255 are those of Table E-4, Transfer Characteristics,
// of the H.264 specification. The values from 1000 are specific to Chrome.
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
  // Hybrid-log gamma, HLG.
  COBALT_MEDIA_TRANSFER_ID_ARIB_STD_B67 = 18,
  COBALT_MEDIA_TRANSFER_ID_UNKNOWN = 1000,
  COBALT_MEDIA_TRANSFER_ID_GAMMA24 = 1001,
  // Decodes SMPTE 2084 content into a range from 0 to 1 that suits a display
  // without HDR, more or less.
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

// The values from 0 to 255 are those of Table E-5, Matrix Coefficients, of
// the H.264 specification.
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

// The Range of the WebM color data.
enum CobaltMediaRangeId : uint32_t {
  // Not given, or not known.
  COBALT_MEDIA_RANGE_ID_UNSPECIFIED = 0,
  // The limited range of Rec. 709: RGB values from 16 to 235.
  COBALT_MEDIA_RANGE_ID_LIMITED = 1,
  // The full range: RGB values from 0 to 255.
  COBALT_MEDIA_RANGE_ID_FULL = 2,
  // Given by the transfer id and the matrix id.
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

// The HDR metadata that HDR10 and the HDR formats of WebM and VP9 share, and
// the color space.
struct CobaltMediaColorMetadata {
  // The decoded bits of a channel. 0: not given.
  uint32_t bits_per_channel;
  // How many pixels are removed in the Cr and Cb channels for each pixel
  // that is kept, horizontally and vertically. For 4:2:0 both are 1.
  uint32_t chroma_subsampling_horizontal;
  uint32_t chroma_subsampling_vertical;
  // The same for the Cb channel alone, in addition to the two above.
  uint32_t cb_subsampling_horizontal;
  uint32_t cb_subsampling_vertical;
  // How chroma is sited. 0: unspecified, 1: left or top collocated, 2: half.
  uint32_t chroma_siting_horizontal;
  uint32_t chroma_siting_vertical;
  // HDR metadata: the SMPTE 2086 mastering data.
  CobaltMediaMasteringMetadata mastering_metadata;
  // HDR metadata: the most light of one pixel (maximum content light level),
  // and of one whole frame (maximum frame-average light level), in candelas
  // per square meter.
  uint32_t max_cll;
  uint32_t max_fall;
  // Color space.
  CobaltMediaPrimaryId primaries;
  CobaltMediaTransferId transfer;
  CobaltMediaMatrixId matrix;
  CobaltMediaRangeId range;
  // Color space: used only if `primaries` is CUSTOM. The first three rows of
  // the 4 x 4 transform matrix, row by row. Its last row is (0, 0, 0, 1).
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

// What the decoder or the player needs to know of a video stream.
struct CobaltMediaVideoStreamInfo {
  CobaltMediaVideoCodec codec;
  // The mime of the stream. Empty if it is not known, or if `codec` is NONE.
  std::string_view mime;
  // The most that the app will ask for, in the form of the mime parameters
  // of can_play_mime_and_key_system(): "width=1920; height=1080;
  // framerate=15;". The app gives no stream beyond it, so the platform can
  // set up a cheaper pipeline. Empty if it is not known.
  std::string_view max_video_capabilities;
  // The size of a frame, in pixels. It changes only on a key frame.
  int32_t frame_width;
  int32_t frame_height;
  // Given on the frames where it can have changed, such as key frames.
  CobaltMediaColorMetadata color_metadata;
};

namespace guest {

// `CobaltMediaVideoStreamInfo` as it is in the guest's memory and in a payload.
struct CobaltMediaVideoStreamInfo {
  CobaltMediaVideoCodec codec;
  string_view mime;
  string_view max_video_capabilities;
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

// The audio configuration of one audio output.
struct CobaltMediaAudioConfiguration {
  // UNKNOWN if the device can't tell.
  CobaltMediaAudioConnector connector;
  // The latency of audio over this output that is to be expected, in
  // microseconds. 0 if the device can't tell.
  alignas(8) int64_t latency;
  // The audio coding that this connection uses.
  CobaltMediaAudioCodingType coding_type;
  // How many audio channels this output supports now. 0 if the device can't
  // tell: the caller can then assume stereo.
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

// What the decoder or the player needs to know of an audio stream.
struct CobaltMediaAudioStreamInfo {
  CobaltMediaAudioCodec codec;
  // The mime of the stream. Empty if it is not known, or if `codec` is NONE.
  std::string_view mime;
  // 1 for mono, 2 for stereo.
  uint32_t number_of_channels;
  uint32_t samples_per_second;
  // The bit depth, such as 8 or 16.
  uint32_t bits_per_sample;
  // The AudioSpecificConfig of ISO/IEC 14496-3, section 1.6.2.1.
  base::span<const uint8_t> audio_specific_config;
};

namespace guest {

// `CobaltMediaAudioStreamInfo` as it is in the guest's memory and in a payload.
struct CobaltMediaAudioStreamInfo {
  CobaltMediaAudioCodec codec;
  string_view mime;
  uint32_t number_of_channels;
  uint32_t samples_per_second;
  uint32_t bits_per_sample;
  span<const uint8_t> audio_specific_config;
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

// Says whether media of `mime`, encrypted with `key_system`, can be played.
// `mime` is such as "video/webm" or "video/mp4; codecs=\"avc1.42001E\"", with
// any parameters. `key_system` is a lower-case name such as
// "com.example.somesystem", which can have attributes after a ';'. If it is
// empty, the answer is for media that is not encrypted. The result is true
// also if the device can't tell without playing the media, as for a mime
// that names no codec.
// MODULE_IMPORT bool can_play_mime_and_key_system(string mime,
//                                                 string key_system);
bool cobalt_media_can_play_mime_and_key_system(const WasmEnvPtr& env,
                                               std::string_view mime,
                                               std::string_view key_system);

// Says whether the player can go from a stream of `current_mime` to one of
// `new_mime` without being made again.
// MODULE_IMPORT bool can_change_type(string current_mime, string new_mime);
bool cobalt_media_can_change_type(const WasmEnvPtr& env,
                                  std::string_view current_mime,
                                  std::string_view new_mime);

// Gives the number of audio outputs of the device. It is at least 1.
// MODULE_IMPORT int32_t get_audio_output_count();
int32_t cobalt_media_get_audio_output_count(const WasmEnvPtr& env);

// Gives the audio configuration of the audio output `output_index`. The
// result is false if the device has no such output, or can't tell.
// MODULE_IMPORT bool get_audio_configuration(
//     int32_t output_index, AudioConfiguration* configuration);
bool cobalt_media_get_audio_configuration(
    const WasmEnvPtr& env,
    int32_t output_index,
    CobaltMediaAudioConfiguration* configuration);

// The media stack allocates more memory for media buffers in units of this
// many bytes. 0: it allocates as much as it needs each time.
// MODULE_IMPORT int32_t get_buffer_allocation_unit();
int32_t cobalt_media_get_buffer_allocation_unit(const WasmEnvPtr& env);

// The most memory, in bytes, that the audio buffers of a media source use
// before buffers are evicted.
// MODULE_IMPORT int32_t get_audio_buffer_budget();
int32_t cobalt_media_get_audio_buffer_budget(const WasmEnvPtr& env);

// When the buffers of a source buffer are longer than this, in microseconds,
// buffers are evicted.
// MODULE_IMPORT int64_t get_buffer_garbage_collection_duration_threshold();
int64_t cobalt_media_get_buffer_garbage_collection_duration_threshold(
    const WasmEnvPtr& env);

// The memory for media buffers, in bytes, that is allocated when the system
// starts. It can be 0.
// MODULE_IMPORT int32_t get_initial_buffer_capacity();
int32_t cobalt_media_get_initial_buffer_capacity(const WasmEnvPtr& env);

// Whether the pool of media buffers is allocated when it is needed, and
// given back to the system when no media buffer is in use.
// MODULE_IMPORT bool is_buffer_pool_allocate_on_demand();
bool cobalt_media_is_buffer_pool_allocate_on_demand(const WasmEnvPtr& env);

// The most memory, in bytes, that the video buffers of a media source use
// before buffers are evicted, for a video of this codec and resolution.
// `bits_per_pixel` is larger for HDR video.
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
