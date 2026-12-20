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

import static org.junit.Assert.assertEquals;

import dev.cobalt.media.MediaCodecFrameRateEstimator.FrameRateEstimator;
import org.junit.Test;
import org.junit.runner.RunWith;
import org.robolectric.RobolectricTestRunner;
import org.robolectric.annotation.Config;

/** Unit tests for {@link MediaCodecFrameRateEstimator}. */
@RunWith(RobolectricTestRunner.class)
@Config(manifest = Config.NONE)
public class MediaCodecFrameRateEstimatorTest {
  private static final int FRAME_RATE = 30;
  private static final long FRAME_DURATION_US = 1_000_000 / FRAME_RATE;
  // One second of frames.
  private static final int FRAME_COUNT = FRAME_RATE;
  // One less than the estimator's minimum of 4 frames.
  private static final int TOO_FEW_FRAMES = 3;

  @Test
  public void testOutputEstimator_increasingTimestamps() {
    FrameRateEstimator estimator = MediaCodecFrameRateEstimator.create(/* useInput= */ false);
    for (int i = 0; i < FRAME_COUNT; i++) {
      estimator.onNewOutput(i * FRAME_DURATION_US);
    }
    assertEquals(FRAME_RATE, estimator.getEstimatedFrameRate());
  }

  @Test
  public void testOutputEstimator_needsMinimumFrames() {
    FrameRateEstimator estimator = MediaCodecFrameRateEstimator.create(/* useInput= */ false);
    for (int i = 0; i < TOO_FEW_FRAMES; i++) {
      estimator.onNewOutput(i * FRAME_DURATION_US);
    }
    assertEquals(FrameRateEstimator.INVALID_FRAME_RATE, estimator.getEstimatedFrameRate());
  }

  @Test
  public void testOutputEstimator_ignoresRepeatedTimestamps() {
    FrameRateEstimator estimator = MediaCodecFrameRateEstimator.create(/* useInput= */ false);
    for (int i = 0; i < FRAME_COUNT; i++) {
      estimator.onNewOutput(i * FRAME_DURATION_US);
      estimator.onNewOutput(i * FRAME_DURATION_US);
    }
    assertEquals(FRAME_RATE, estimator.getEstimatedFrameRate());
  }

  @Test
  public void testOutputEstimator_ignoresDecreasingTimestamps() {
    FrameRateEstimator estimator = MediaCodecFrameRateEstimator.create(/* useInput= */ false);
    for (int i = 0; i < FRAME_COUNT; i++) {
      estimator.onNewOutput(i * FRAME_DURATION_US);
      estimator.onNewOutput(0);
    }
    assertEquals(FRAME_RATE, estimator.getEstimatedFrameRate());
  }

  @Test
  public void testOutputEstimator_reset() {
    FrameRateEstimator estimator = MediaCodecFrameRateEstimator.create(/* useInput= */ false);
    for (int i = 0; i < FRAME_COUNT; i++) {
      estimator.onNewOutput(i * FRAME_DURATION_US);
    }
    estimator.reset();
    assertEquals(FrameRateEstimator.INVALID_FRAME_RATE, estimator.getEstimatedFrameRate());
  }
}
