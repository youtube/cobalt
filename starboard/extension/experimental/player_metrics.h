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

#ifndef STARBOARD_EXTENSION_EXPERIMENTAL_PLAYER_METRICS_H_
#define STARBOARD_EXTENSION_EXPERIMENTAL_PLAYER_METRICS_H_

#include <stdbool.h>
#include <stdint.h>

#include "starboard/player.h"

#ifdef __cplusplus
extern "C" {
#endif

// INTERNAL USE ONLY
//
// WARNING: Please DO NOT implement or make use of this extension. The
//          extension could be changed or removed at any time, even within the
//          same Cobalt/Starboard version.

#define kStarboardExtensionPlayerMetricsName \
  "dev.starboard.extension.experimental.PlayerMetrics"

// How far presented-frame counts can be trusted for this player.
// Numeric values are ordered for monotonic latching
// (Unknown=0 < Exact=1 < LowerBound=2): once a player observes a lower-bound
// source it must not upgrade back to Exact.
typedef enum StarboardExtensionPresentedFramesAccuracy {
  kStarboardExtensionPresentedFramesAccuracyUnknown = 0,
  // Every displayed frame produces a callback (e.g., Android 14+ / API >= 34,
  // including tunnel mode).
  kStarboardExtensionPresentedFramesAccuracyExact = 1,
  // Some displayed frames may be dropped from reporting (e.g., legacy Android
  // `OMX.*` decoders via ACodec on API < 34), so the count is a lower bound
  // suitable for liveness detection but not exact counts or rates.
  kStarboardExtensionPresentedFramesAccuracyLowerBound = 2,
} StarboardExtensionPresentedFramesAccuracy;

// Video frame counters for a player. Both counters are monotonic for the
// lifetime of the player.
typedef struct StarboardExtensionVideoFrameMetrics {
  // Only meaningful when |has_decoded_video_frames| is true.
  uint64_t decoded_video_frames;
  // Only meaningful when |has_presented_video_frames| is true.
  uint64_t presented_video_frames;
  bool has_decoded_video_frames;
  bool has_presented_video_frames;
  // A StarboardExtensionPresentedFramesAccuracy value. Only meaningful when
  // |has_presented_video_frames| is true.
  uint8_t presented_video_frames_accuracy;
} StarboardExtensionVideoFrameMetrics;

typedef struct StarboardExtensionPlayerMetricsApi {
  // Name should be the string kStarboardExtensionPlayerMetricsName.
  const char* name;

  // Version of the API (1; internal experimental interface).
  uint32_t version;

  // Returns true and fills |out_metrics| if metrics are available for
  // |player|. Returns false for invalid handles, a null |out_metrics|, or
  // players without video metrics (for example, audio-only players);
  // |out_metrics| must not be read in that case.
  bool (*GetVideoFrameMetrics)(
      SbPlayer player,
      StarboardExtensionVideoFrameMetrics* out_metrics);
} StarboardExtensionPlayerMetricsApi;

#ifdef __cplusplus
}  // extern "C"
#endif

#endif  // STARBOARD_EXTENSION_EXPERIMENTAL_PLAYER_METRICS_H_
