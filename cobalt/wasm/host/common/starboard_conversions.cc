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

#include "cobalt/wasm/host/common/starboard_conversions.h"

#include <stddef.h>

#include "base/compiler_specific.h"
#include "base/containers/span.h"
#include "base/strings/string_util.h"

namespace cobalt::wasm {

std::string ToCString(std::string_view text) {
  return std::string(text);
}

std::string ToCString(guest::string_view text) {
  return ToCString(text.get());
}

std::string FromSbString(const char* text) {
  if (!text || !base::IsStringUTF8AllowingNoncharacters(text)) {
    return std::string();
  }
  return text;
}

std::vector<uint8_t> FromSbBytes(const void* data, int size) {
  if (!data || size <= 0) {
    return {};
  }
  // SAFETY: Starboard guarantees `size` readable bytes at `data`.
  const base::span<const uint8_t> bytes = UNSAFE_BUFFERS(
      base::span(static_cast<const uint8_t*>(data), static_cast<size_t>(size)));
  return std::vector<uint8_t>(bytes.begin(), bytes.end());
}

SbMediaVideoCodec ToSbMediaVideoCodec(CobaltMediaVideoCodec codec) {
  return IsValid(codec) ? static_cast<SbMediaVideoCodec>(codec)
                        : kSbMediaVideoCodecNone;
}

SbMediaAudioCodec ToSbMediaAudioCodec(CobaltMediaAudioCodec codec) {
  return IsValid(codec) ? static_cast<SbMediaAudioCodec>(codec)
                        : kSbMediaAudioCodecNone;
}

void ToSbMediaColorMetadata(const CobaltMediaColorMetadata& from,
                            SbMediaColorMetadata* to) {
  *to = {};
  // Starboard on Android aborts on bit depths other than 8, 10, or 12.
  to->bits_per_channel =
      from.bits_per_channel == 10 || from.bits_per_channel == 12
          ? from.bits_per_channel
          : 8;
  to->chroma_subsampling_horizontal = from.chroma_subsampling_horizontal;
  to->chroma_subsampling_vertical = from.chroma_subsampling_vertical;
  to->cb_subsampling_horizontal = from.cb_subsampling_horizontal;
  to->cb_subsampling_vertical = from.cb_subsampling_vertical;
  to->chroma_siting_horizontal = from.chroma_siting_horizontal;
  to->chroma_siting_vertical = from.chroma_siting_vertical;

  const CobaltMediaMasteringMetadata& mastering = from.mastering_metadata;
  to->mastering_metadata.primary_r_chromaticity_x =
      mastering.primary_r_chromaticity_x;
  to->mastering_metadata.primary_r_chromaticity_y =
      mastering.primary_r_chromaticity_y;
  to->mastering_metadata.primary_g_chromaticity_x =
      mastering.primary_g_chromaticity_x;
  to->mastering_metadata.primary_g_chromaticity_y =
      mastering.primary_g_chromaticity_y;
  to->mastering_metadata.primary_b_chromaticity_x =
      mastering.primary_b_chromaticity_x;
  to->mastering_metadata.primary_b_chromaticity_y =
      mastering.primary_b_chromaticity_y;
  to->mastering_metadata.white_point_chromaticity_x =
      mastering.white_point_chromaticity_x;
  to->mastering_metadata.white_point_chromaticity_y =
      mastering.white_point_chromaticity_y;
  to->mastering_metadata.luminance_max = mastering.luminance_max;
  to->mastering_metadata.luminance_min = mastering.luminance_min;

  to->max_cll = from.max_cll;
  to->max_fall = from.max_fall;

  // Each id is read once: the struct is in the guest's memory.
  const CobaltMediaPrimaryId primaries = from.primaries;
  const CobaltMediaTransferId transfer = from.transfer;
  const CobaltMediaMatrixId matrix = from.matrix;
  const CobaltMediaRangeId range = from.range;
  to->primaries = IsValid(primaries) ? static_cast<SbMediaPrimaryId>(primaries)
                                     : kSbMediaPrimaryIdUnknown;
  to->transfer = IsValid(transfer) ? static_cast<SbMediaTransferId>(transfer)
                                   : kSbMediaTransferIdUnknown;
  to->matrix = IsValid(matrix) ? static_cast<SbMediaMatrixId>(matrix)
                               : kSbMediaMatrixIdUnspecified;
  to->range = IsValid(range) ? static_cast<SbMediaRangeId>(range)
                             : kSbMediaRangeIdUnspecified;

  base::span(to->custom_primary_matrix).copy_from(from.custom_primary_matrix);
}

bool ToSbDrmSampleInfo(const guest::CobaltDrmSampleInfo& from,
                       size_t sample_size,
                       SbDrmSampleInfo* to,
                       std::vector<SbDrmSubSampleMapping>* subsample_mapping) {
  const base::span<const uint8_t> initialization_vector =
      from.initialization_vector.get();
  const base::span<const uint8_t> key_id = from.key_id.get();
  const CobaltDrmEncryptionScheme encryption_scheme = from.encryption_scheme;
  if (!IsValid(encryption_scheme) || initialization_vector.empty() ||
      initialization_vector.size() > sizeof(to->initialization_vector) ||
      key_id.empty() || key_id.size() > sizeof(to->identifier)) {
    return false;
  }
  // Starboard trusts subsample byte counts without bounds-checking them, so
  // verify they sum to `sample_size`.
  subsample_mapping->clear();
  size_t bytes_left = sample_size;
  for (const CobaltDrmSubSampleMapping& mapping :
       from.subsample_mapping.get()) {
    if (mapping.clear_byte_count < 0 || mapping.encrypted_byte_count < 0) {
      return false;
    }
    const size_t subsample_size =
        static_cast<size_t>(mapping.clear_byte_count) +
        static_cast<size_t>(mapping.encrypted_byte_count);
    if (subsample_size > bytes_left) {
      return false;
    }
    bytes_left -= subsample_size;
    if (subsample_size > 0) {
      subsample_mapping->push_back(
          {mapping.clear_byte_count, mapping.encrypted_byte_count});
    }
  }
  if (bytes_left != 0 || subsample_mapping->empty()) {
    return false;
  }

  *to = {};
  to->encryption_scheme = static_cast<SbDrmEncryptionScheme>(encryption_scheme);
  to->encryption_pattern.crypt_byte_block =
      from.encryption_pattern.crypt_byte_block;
  to->encryption_pattern.skip_byte_block =
      from.encryption_pattern.skip_byte_block;
  // Starboard expects a 16-byte IV; shorter IVs remain zero-padded in `*to`.
  base::span(to->initialization_vector).copy_prefix_from(initialization_vector);
  to->initialization_vector_size =
      static_cast<int>(sizeof(to->initialization_vector));
  base::span(to->identifier).copy_prefix_from(key_id);
  to->identifier_size = static_cast<int>(key_id.size());
  to->subsample_count = static_cast<int32_t>(subsample_mapping->size());
  to->subsample_mapping = subsample_mapping->data();
  return true;
}

void FromSbMediaAudioConfiguration(const SbMediaAudioConfiguration& from,
                                   CobaltMediaAudioConfiguration* to) {
  to->connector = static_cast<CobaltMediaAudioConnector>(from.connector);
  to->latency = from.latency;
  to->coding_type = static_cast<CobaltMediaAudioCodingType>(from.coding_type);
  to->number_of_channels = from.number_of_channels;
}

void FromSbPlayerInfo(const SbPlayerInfo& from, CobaltPlayerInfo* to) {
  to->current_media_timestamp = from.current_media_timestamp;
  to->duration = from.duration;
  to->start_date = from.start_date;
  to->frame_width = from.frame_width;
  to->frame_height = from.frame_height;
  to->is_paused = from.is_paused;
  to->volume = from.volume;
  to->total_video_frames = from.total_video_frames;
  to->dropped_video_frames = from.dropped_video_frames;
  to->corrupted_video_frames = from.corrupted_video_frames;
  to->playback_rate = from.playback_rate;
}

}  // namespace cobalt::wasm
