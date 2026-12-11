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

#include "starboard/android/shared/player_metrics.h"

#include "starboard/common/log.h"
#include "starboard/extension/experimental/player_metrics.h"
#include "starboard/shared/starboard/player/player_internal.h"
#include "starboard/shared/starboard/player/player_metrics_state.h"

namespace starboard {
namespace {

static_assert(PlayerMetricsState::kMaxPresentedFramesAccuracy ==
                  kStarboardExtensionPresentedFramesAccuracyLowerBound,
              "PlayerMetricsState accuracy upper bound must match C ABI enum");

void ZeroOutputs(uint64_t* out_decoded_video_frames,
                 bool* out_has_decoded_video_frames,
                 uint64_t* out_presented_video_frames,
                 bool* out_has_presented_video_frames,
                 uint8_t* out_presented_video_frames_accuracy) {
  if (out_decoded_video_frames) {
    *out_decoded_video_frames = 0;
  }
  if (out_has_decoded_video_frames) {
    *out_has_decoded_video_frames = false;
  }
  if (out_presented_video_frames) {
    *out_presented_video_frames = 0;
  }
  if (out_has_presented_video_frames) {
    *out_has_presented_video_frames = false;
  }
  if (out_presented_video_frames_accuracy) {
    *out_presented_video_frames_accuracy =
        kStarboardExtensionPresentedFramesAccuracyUnknown;
  }
}

bool GetVideoFrameMetrics(SbPlayer player,
                          uint64_t* out_decoded_video_frames,
                          bool* out_has_decoded_video_frames,
                          uint64_t* out_presented_video_frames,
                          bool* out_has_presented_video_frames,
                          uint8_t* out_presented_video_frames_accuracy) {
  if (!SbPlayerIsValid(player)) {
    ZeroOutputs(out_decoded_video_frames, out_has_decoded_video_frames,
                out_presented_video_frames, out_has_presented_video_frames,
                out_presented_video_frames_accuracy);
    SB_DLOG(WARNING) << "player is invalid.";
    return false;
  }
  if (!out_decoded_video_frames || !out_has_decoded_video_frames ||
      !out_presented_video_frames || !out_has_presented_video_frames ||
      !out_presented_video_frames_accuracy) {
    ZeroOutputs(out_decoded_video_frames, out_has_decoded_video_frames,
                out_presented_video_frames, out_has_presented_video_frames,
                out_presented_video_frames_accuracy);
    SB_DLOG(WARNING) << "GetVideoFrameMetrics output pointer is null.";
    return false;
  }
  if (!player->GetVideoFrameMetrics(
          out_decoded_video_frames, out_has_decoded_video_frames,
          out_presented_video_frames, out_has_presented_video_frames,
          out_presented_video_frames_accuracy)) {
    ZeroOutputs(out_decoded_video_frames, out_has_decoded_video_frames,
                out_presented_video_frames, out_has_presented_video_frames,
                out_presented_video_frames_accuracy);
    return false;
  }
  return true;
}

const StarboardExtensionPlayerMetricsApi kPlayerMetricsApi = {
    kStarboardExtensionPlayerMetricsName,
    1,
    &GetVideoFrameMetrics,
};

}  // namespace

const void* GetPlayerMetricsApi() {
  return &kPlayerMetricsApi;
}

}  // namespace starboard
