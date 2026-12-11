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

typedef struct StarboardExtensionPlayerMetricsApi {
  // Name should be the string kStarboardExtensionPlayerMetricsName.
  const char* name;

  // Version of the API (1; internal experimental interface).
  uint32_t version;

  // Reads monotonic video frame decode and presentation counters for |player|.
  // |out_presented_video_frames_accuracy| receives a
  // StarboardExtensionPresentedFramesAccuracy value (Unknown whenever
  // |*out_has_presented_video_frames| is false).
  // Returns true if metrics are available for |player|, and false for invalid
  // handles, null output pointers, or audio-only players. When returning false,
  // implementations must zero all non-null output pointers
  // (0 / false / kStarboardExtensionPresentedFramesAccuracyUnknown).
  bool (*GetVideoFrameMetrics)(SbPlayer player,
                               uint64_t* out_decoded_video_frames,
                               bool* out_has_decoded_video_frames,
                               uint64_t* out_presented_video_frames,
                               bool* out_has_presented_video_frames,
                               uint8_t* out_presented_video_frames_accuracy);
} StarboardExtensionPlayerMetricsApi;

#ifdef __cplusplus
}  // extern "C"
#endif

#endif  // STARBOARD_EXTENSION_EXPERIMENTAL_PLAYER_METRICS_H_
