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

#ifndef STARBOARD_ANDROID_SHARED_VIDEO_SURFACE_WAIT_METRICS_H_
#define STARBOARD_ANDROID_SHARED_VIDEO_SURFACE_WAIT_METRICS_H_

#include <cstdint>

namespace starboard {

// How a punch-out player that found the video surface unavailable ended up,
// see kMediaVideoSurfaceWaitTimeoutMs. Recorded as the
// Cobalt.Media.Android.VideoSurfaceWait.Outcome UMA histogram.
// Keep in sync with VideoSurfaceWaitMetrics.Outcome in
// VideoSurfaceWaitMetrics.java and AndroidVideoSurfaceWaitOutcome in
// tools/metrics/histograms/metadata/cobalt/enums.xml. Don't renumber.
enum class VideoSurfaceWaitOutcome {
  // SbPlayerCreate() failed right away, as waiting is disabled.
  kRejectedWaitDisabled = 0,
  // The video decoder waited and then acquired the surface.
  kAvailableAfterWait = 1,
  // The video decoder gave up waiting and reported a decode error.
  kWaitTimedOut = 2,
  // The wait ended without a result, e.g. on seek or player destruction.
  kWaitCancelled = 3,
};

// Records |outcome| to UMA via Java. |wait_us| is the time waited for the
// surface, and is only recorded for kAvailableAfterWait. May be called on any
// thread that can be attached to the JVM.
void RecordVideoSurfaceWaitOutcome(VideoSurfaceWaitOutcome outcome,
                                   int64_t wait_us);

}  // namespace starboard

#endif  // STARBOARD_ANDROID_SHARED_VIDEO_SURFACE_WAIT_METRICS_H_
