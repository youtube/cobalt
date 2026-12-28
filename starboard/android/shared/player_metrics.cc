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

#include <optional>

#include "starboard/common/log.h"
#include "starboard/extension/experimental/player_metrics.h"
#include "starboard/shared/starboard/player/player_internal.h"
#include "starboard/shared/starboard/player/player_metrics_state.h"

namespace starboard {
namespace {

static_assert(PlayerMetricsState::kMaxPresentedFramesAccuracy ==
                  kStarboardExtensionPresentedFramesAccuracyLowerBound,
              "PlayerMetricsState accuracy upper bound must match C ABI enum");

bool GetVideoFrameMetrics(SbPlayer player,
                          StarboardExtensionVideoFrameMetrics* out_metrics) {
  if (!SbPlayerIsValid(player) || !out_metrics) {
    SB_DLOG(WARNING) << "Invalid player or null out_metrics.";
    return false;
  }
  const std::optional<PlayerMetricsState::Snapshot> metrics =
      player->GetVideoFrameMetrics();
  if (!metrics) {
    return false;
  }
  out_metrics->decoded_video_frames = metrics->decoded_video_frames;
  out_metrics->presented_video_frames = metrics->presented_video_frames;
  out_metrics->has_decoded_video_frames = metrics->has_decoded_video_frames;
  out_metrics->has_presented_video_frames = metrics->has_presented_video_frames;
  out_metrics->presented_video_frames_accuracy =
      metrics->presented_video_frames_accuracy;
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
