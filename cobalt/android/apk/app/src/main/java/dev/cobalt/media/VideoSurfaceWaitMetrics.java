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

package dev.cobalt.media;

import androidx.annotation.IntDef;
import androidx.annotation.VisibleForTesting;
import java.lang.annotation.Retention;
import java.lang.annotation.RetentionPolicy;
import org.chromium.base.metrics.RecordHistogram;
import org.jni_zero.CalledByNative;
import org.jni_zero.JNINamespace;

/**
 * Records UMA about punch-out players that found the video surface unavailable, e.g. while the app
 * is brought back to the foreground, and about waiting for it (see the
 * Media.VideoSurfaceWaitTimeoutMs H5VCC setting). Called from native code in
 * starboard/android/shared/video_surface_wait_metrics.cc.
 *
 * <p>Lifetime and ownership: Non-instantiable utility class with static methods only.
 *
 * <p>Threading model: {@link #recordOutcome(int, long)} may be called from any thread.
 */
@JNINamespace("starboard")
public final class VideoSurfaceWaitMetrics {
  @VisibleForTesting
  static final String OUTCOME_HISTOGRAM = "Cobalt.Media.Android.VideoSurfaceWait.Outcome";

  @VisibleForTesting
  static final String TIME_HISTOGRAM = "Cobalt.Media.Android.VideoSurfaceWait.Time";

  // These values are persisted to logs. Entries should not be renumbered and numeric values should
  // never be reused. Keep in sync with VideoSurfaceWaitOutcome in
  // starboard/android/shared/video_surface_wait_metrics.h and AndroidVideoSurfaceWaitOutcome in
  // tools/metrics/histograms/metadata/cobalt/enums.xml.
  @IntDef({
    Outcome.REJECTED_WAIT_DISABLED,
    Outcome.AVAILABLE_AFTER_WAIT,
    Outcome.WAIT_TIMED_OUT,
    Outcome.WAIT_CANCELLED
  })
  @Retention(RetentionPolicy.SOURCE)
  @VisibleForTesting
  @interface Outcome {
    int REJECTED_WAIT_DISABLED = 0;
    int AVAILABLE_AFTER_WAIT = 1;
    int WAIT_TIMED_OUT = 2;
    int WAIT_CANCELLED = 3;
    int NUM_ENTRIES = 4;
  }

  private VideoSurfaceWaitMetrics() {}

  /**
   * Records {@code outcome}, and {@code waitMs} as the time waited for the surface if the surface
   * became available.
   */
  @CalledByNative
  @VisibleForTesting
  static void recordOutcome(@Outcome int outcome, long waitMs) {
    RecordHistogram.recordEnumeratedHistogram(OUTCOME_HISTOGRAM, outcome, Outcome.NUM_ENTRIES);
    if (outcome == Outcome.AVAILABLE_AFTER_WAIT) {
      RecordHistogram.recordCustomTimesHistogram(
          TIME_HISTOGRAM, waitMs, /* min= */ 1, /* max= */ 10_000, /* numBuckets= */ 50);
    }
  }
}
