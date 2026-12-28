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

#ifndef COBALT_WASM_HOST_COMMON_STARBOARD_CONVERSIONS_H_
#define COBALT_WASM_HOST_COMMON_STARBOARD_CONVERSIONS_H_

#include <stddef.h>
#include <stdint.h>

#include <string>
#include <string_view>
#include <vector>

#include "cobalt/wasm/gen/host/drm_host.h"
#include "cobalt/wasm/gen/host/media_host.h"
#include "cobalt/wasm/gen/host/player_host.h"
#include "cobalt/wasm/host/core/guest.h"
#include "starboard/drm.h"
#include "starboard/media.h"
#include "starboard/player.h"

// Conversions between Cobalt Wasm IDL types and Starboard types. IDL enums
// match their Starboard counterparts value-for-value and convert via
// static_cast (validated with IsValid() for `guest::` struct fields).

namespace cobalt::wasm {

// Returns a null-terminated copy for Starboard (embedded NULs truncate).
std::string ToCString(std::string_view text);

// Validates and copies a guest string; returns empty on fault.
std::string ToCString(guest::string_view text);

// Returns a UTF-8 copy of `text`, or empty if null or invalid UTF-8.
std::string FromSbString(const char* text);

// Copies `size` bytes from `data`, or returns empty if null or `size <= 0`.
std::vector<uint8_t> FromSbBytes(const void* data, int size);

// Map invalid codecs to NONE.
SbMediaVideoCodec ToSbMediaVideoCodec(CobaltMediaVideoCodec codec);
SbMediaAudioCodec ToSbMediaAudioCodec(CobaltMediaAudioCodec codec);

// Defaults `bits_per_channel` to 8 unless it is 10 or 12, and maps invalid
// color enum values to UNKNOWN/UNSPECIFIED.
void ToSbMediaColorMetadata(const CobaltMediaColorMetadata& from,
                            SbMediaColorMetadata* to);

// Converts DRM sample info for a sample of `sample_size` bytes. Populates
// `subsample_mapping` with non-empty subsamples referenced by `to` (which stays
// valid while `subsample_mapping` is unchanged) and zero-pads short IVs to 16
// bytes. Returns false if the encryption scheme is invalid, the IV or key
// ID is empty or > 16 bytes, any subsample count is negative, or the subsamples
// do not sum to `sample_size` (which must be > 0).
bool ToSbDrmSampleInfo(const guest::CobaltDrmSampleInfo& from,
                       size_t sample_size,
                       SbDrmSampleInfo* to,
                       std::vector<SbDrmSubSampleMapping>* subsample_mapping);

// Starboard to IDL.

void FromSbMediaAudioConfiguration(const SbMediaAudioConfiguration& from,
                                   CobaltMediaAudioConfiguration* to);
void FromSbPlayerInfo(const SbPlayerInfo& from, CobaltPlayerInfo* to);

}  // namespace cobalt::wasm

#endif  // COBALT_WASM_HOST_COMMON_STARBOARD_CONVERSIONS_H_
