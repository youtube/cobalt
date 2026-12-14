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

#include "starboard/android/shared/video_resolution_cap.h"

#include <atomic>

#include "starboard/common/check_op.h"
#include "starboard/common/log.h"
#include "starboard/common/time.h"
#include "starboard/shared/starboard/media/mime_supportability_cache.h"

namespace starboard {
namespace {

// The monotonic time at which the cap expires, in microseconds. 0 when the cap
// is inactive.
std::atomic<int64_t> g_expiry_time_us{0};

void ClearMimeSupportabilityCache() {
  MimeSupportabilityCache::GetInstance()->ClearCachedMimeSupportabilities();
}

}  // namespace

void ActivateVideoResolutionCap(int64_t duration_us) {
  SB_DCHECK_GT(duration_us, 0);

  SB_LOG(WARNING) << "Capping video resolution to " << kVideoResolutionCapSize
                  << " for " << duration_us / 1'000'000 << " seconds.";
  g_expiry_time_us.store(CurrentMonotonicTime() + duration_us);
  ClearMimeSupportabilityCache();
}

std::optional<Size> GetVideoResolutionCap() {
  int64_t expiry_time_us = g_expiry_time_us.load();
  if (expiry_time_us == 0) {
    return std::nullopt;
  }
  if (CurrentMonotonicTime() < expiry_time_us) {
    return kVideoResolutionCapSize;
  }
  // The cap has expired. Only the caller that deactivates it clears the cache.
  if (g_expiry_time_us.compare_exchange_strong(expiry_time_us, 0)) {
    SB_LOG(INFO) << "Video resolution cap has expired.";
    ClearMimeSupportabilityCache();
  }
  return std::nullopt;
}

void DeactivateVideoResolutionCapForTesting() {
  if (g_expiry_time_us.exchange(0) != 0) {
    ClearMimeSupportabilityCache();
  }
}

int64_t GetVideoResolutionCapExpiryTimeUsForTesting() {
  return g_expiry_time_us.load();
}

}  // namespace starboard
