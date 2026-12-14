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

#ifndef STARBOARD_ANDROID_SHARED_VIDEO_RESOLUTION_CAP_H_
#define STARBOARD_ANDROID_SHARED_VIDEO_RESOLUTION_CAP_H_

#include <cstdint>
#include <optional>

#include "starboard/common/size.h"

namespace starboard {

// A temporary, process-wide cap on the resolution of the videos to play.
//
// On some devices, a hardware video decoder fails with an insufficient
// resources error right after it starts decoding, when another hardware video
// decoder (usually of another app) is alive and either of the two is configured
// for a resolution above 1080p (b/581505988). MediaCodecVideoDecoder activates
// the cap on such an error. While the cap is active:
// - MediaCodecVideoDecoder configures new decoders for the cap at most, so that
//   the web app's retry of the failed playback may work.
// - MediaIsVideoSupported() rejects videos larger than the cap, so that the web
//   app only selects formats within it when it queries the capabilities again.
//
// The cap is a 1920x1080 box in both orientations of the video, like the
// other max resolutions of MediaCodecVideoDecoder, so a portrait video has to
// fit within 1080 rows.
//
// The cap is lifted once it expires, so that higher resolutions are tried
// again. The expiry is only noticed by GetVideoResolutionCap(), which
// capability queries answered from MimeSupportabilityCache don't call, so the
// capability results of the cap can outlive it until the next decoder is
// created. As with other capability changes, a capability query racing with
// the activation or the expiry may leave a stale result in that cache until it
// is cleared next.
//
// These functions are thread-safe.

inline constexpr Size kVideoResolutionCapSize{1920, 1080};

// Activates the cap for |duration_us| from now, and clears
// MimeSupportabilityCache so that capability queries are evaluated again.
void ActivateVideoResolutionCap(int64_t duration_us);

// Returns the cap if it's active. Once the cap has expired, the first call
// deactivates it and clears MimeSupportabilityCache.
std::optional<Size> GetVideoResolutionCap();

void DeactivateVideoResolutionCapForTesting();

// Returns the monotonic time at which the cap expires, in microseconds, or 0
// if it's inactive. Doesn't deactivate an expired cap.
int64_t GetVideoResolutionCapExpiryTimeUsForTesting();

}  // namespace starboard

#endif  // STARBOARD_ANDROID_SHARED_VIDEO_RESOLUTION_CAP_H_
