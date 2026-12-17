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

import dev.cobalt.media.VideoSurfaceWaitMetrics.Outcome;
import org.chromium.base.metrics.UmaRecorderHolder;
import org.chromium.base.test.util.HistogramWatcher;
import org.junit.Before;
import org.junit.Test;
import org.junit.runner.RunWith;
import org.robolectric.RobolectricTestRunner;
import org.robolectric.annotation.Config;

/** Unit tests for {@link VideoSurfaceWaitMetrics}. */
@RunWith(RobolectricTestRunner.class)
@Config(manifest = Config.NONE)
public class VideoSurfaceWaitMetricsTest {
  @Before
  public void setUp() {
    UmaRecorderHolder.resetForTesting();
  }

  @Test
  public void recordOutcome_availableAfterWait_recordsOutcomeAndTime() {
    try (HistogramWatcher watcher =
        HistogramWatcher.newBuilder()
            .expectIntRecord(
                VideoSurfaceWaitMetrics.OUTCOME_HISTOGRAM, Outcome.AVAILABLE_AFTER_WAIT)
            .expectIntRecord(VideoSurfaceWaitMetrics.TIME_HISTOGRAM, 1750)
            .build()) {
      VideoSurfaceWaitMetrics.recordOutcome(Outcome.AVAILABLE_AFTER_WAIT, /* waitMs= */ 1750);
    }
  }

  @Test
  public void recordOutcome_otherOutcomes_recordOnlyOutcome() {
    try (HistogramWatcher watcher =
        HistogramWatcher.newBuilder()
            .expectIntRecords(
                VideoSurfaceWaitMetrics.OUTCOME_HISTOGRAM,
                Outcome.REJECTED_WAIT_DISABLED,
                Outcome.WAIT_TIMED_OUT,
                Outcome.WAIT_CANCELLED)
            .expectNoRecords(VideoSurfaceWaitMetrics.TIME_HISTOGRAM)
            .build()) {
      VideoSurfaceWaitMetrics.recordOutcome(Outcome.REJECTED_WAIT_DISABLED, /* waitMs= */ 0);
      VideoSurfaceWaitMetrics.recordOutcome(Outcome.WAIT_TIMED_OUT, /* waitMs= */ 3000);
      VideoSurfaceWaitMetrics.recordOutcome(Outcome.WAIT_CANCELLED, /* waitMs= */ 20);
    }
  }
}
