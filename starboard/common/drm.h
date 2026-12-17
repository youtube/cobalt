// Copyright 2025 The Cobalt Authors. All Rights Reserved.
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

#ifndef STARBOARD_COMMON_DRM_H_
#define STARBOARD_COMMON_DRM_H_

#include <ostream>
#include <string_view>

#include "starboard/drm.h"

namespace starboard {

// Key system names passed to SbDrmCreateSystem() and
// SbMediaCanPlayMimeAndKeySystem().

// Widevine, under its two interchangeable names.
inline constexpr char kWidevineKeySystem[] = "com.widevine.alpha";
inline constexpr char kWidevineAliasKeySystem[] = "com.widevine";

// Widevine restricted to security level L3.
inline constexpr char kWidevineL3KeySystem[] = "com.youtube.widevine.l3";

// Widevine with output protection always enforced. Only tvOS supports it.
inline constexpr char kWidevineForceHdcpKeySystem[] =
    "com.youtube.widevine.forcehdcp";

// The predicates below take the bare key system name, without attributes such
// as `; encryptionscheme="cenc"`.

// Returns true for `kWidevineKeySystem` and `kWidevineAliasKeySystem`.
constexpr bool IsWidevineDefaultKeySystem(std::string_view key_system) {
  return key_system == kWidevineKeySystem ||
         key_system == kWidevineAliasKeySystem;
}

constexpr bool IsWidevineL3KeySystem(std::string_view key_system) {
  return key_system == kWidevineL3KeySystem;
}

const char* GetSbDrmSessionRequestTypeName(
    SbDrmSessionRequestType request_type);

const char* GetSbDrmStatusName(SbDrmStatus status);

}  // namespace starboard

std::ostream& operator<<(std::ostream& os, SbDrmSessionRequestType type);

std::ostream& operator<<(std::ostream& os, SbDrmStatus status);

#endif  // STARBOARD_COMMON_DRM_H_
