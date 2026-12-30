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

#include "starboard/android/shared/device_quirks.h"

#include <android/api-level.h>

namespace starboard {
namespace {

struct ApiLevelQuirkRule {
  int api_level_threshold;
  bool match_at_or_above;
  bool DeviceQuirks::* field;
};

constexpr ApiLevelQuirkRule kApiLevelQuirkRules[] = {
    {DeviceQuirks::kApiLevelU, true, &DeviceQuirks::default_flush_during_seek},
    {DeviceQuirks::kApiLevelU, true,
     &DeviceQuirks::default_reset_audio_decoder},
    {DeviceQuirks::kApiLevelU, false,
     &DeviceQuirks::apply_pre_android_u_reset_flush_delays},
    {DeviceQuirks::kApiLevelU, true, &DeviceQuirks::supports_tunnel_mode},
    {DeviceQuirks::kApiLevelU, true,
     &DeviceQuirks::supports_tunneled_passthrough},
    {DeviceQuirks::kApiLevelU, true,
     &DeviceQuirks::supports_video_frame_tracker},
    {DeviceQuirks::kApiLevelU, true,
     &DeviceQuirks::supports_frame_rendered_callback},
    {DeviceQuirks::kApiLevelU, true,
     &DeviceQuirks::supports_surface_cleanup_transaction},
    {DeviceQuirks::kApiLevelP, true, &DeviceQuirks::supports_ndk_media_codec},
    {DeviceQuirks::kApiLevelP, true, &DeviceQuirks::supports_ndk_audio_track},
    {DeviceQuirks::kApiLevelP, true, &DeviceQuirks::supports_aaudio},
    {DeviceQuirks::kApiLevelS, false, &DeviceQuirks::needs_aaudio_close_delay},
};

}  // namespace

// static
DeviceQuirks DeviceQuirks::ForApiLevel(int api_level) {
  DeviceQuirks quirks;
  for (const auto& rule : kApiLevelQuirkRules) {
    quirks.*(rule.field) = rule.match_at_or_above
                               ? (api_level >= rule.api_level_threshold)
                               : (api_level < rule.api_level_threshold);
  }
  return quirks;
}

// static
DeviceQuirks DeviceQuirks::ForCurrentDevice() {
  return ForApiLevel(android_get_device_api_level());
}

}  // namespace starboard
