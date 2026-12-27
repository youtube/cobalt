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
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertTrue;
import static org.mockito.ArgumentMatchers.any;
import static org.mockito.Mockito.mock;
import static org.mockito.Mockito.never;
import static org.mockito.Mockito.verify;

import android.media.MediaCodec;
import android.media.MediaFormat;
import android.os.Bundle;
import dev.cobalt.media.MediaCodecBridge.DecoderFramework;
import org.junit.After;
import org.junit.Before;
import org.junit.Test;
import org.junit.runner.RunWith;
import org.mockito.ArgumentCaptor;
import org.robolectric.RobolectricTestRunner;
import org.robolectric.annotation.Config;

/**
 * Unit tests for {@link MediaCodecBridge}.
 *
 * <p>This test suite verifies decoder framework detection logic (Codec2 vs OpenMAX vs unknown) used
 * for UMA telemetry, video frame-size upper-bound validation, and operating-rate estimation gating.
 *
 * <p>Lifetime and ownership: Instantiated and owned by the JUnit test runner for the duration of
 * test execution.
 *
 * <p>Threading model: All tests execute sequentially on the main test runner thread.
 */
@RunWith(RobolectricTestRunner.class)
@Config(manifest = Config.NONE)
public class MediaCodecBridgeTest {

  @Before
  public void setUp() {
    MediaCodecBridgeJni.setInstanceForTesting(mock(MediaCodecBridge.Natives.class));
  }

  @After
  public void tearDown() {
    MediaCodecBridgeJni.setInstanceForTesting(null);
  }

  private static MediaCodec.Callback createBridgeAndCaptureCallback(
      MediaCodec mockCodec, String decoderName, boolean enableFrameRateEstimator) {
    new MediaCodecBridge(
        /* nativeMediaCodecBridge= */ 1L,
        mockCodec,
        decoderName,
        TunnelModeAudioSessionId.NONE,
        /* enableFrameRendererListener= */ false,
        enableFrameRateEstimator);
    ArgumentCaptor<MediaCodec.Callback> callbackCaptor =
        ArgumentCaptor.forClass(MediaCodec.Callback.class);
    verify(mockCodec).setCallback(callbackCaptor.capture(), any());
    return callbackCaptor.getValue();
  }

  private static void dispatchOutputBuffers(
      MediaCodec mockCodec, MediaCodec.Callback callback, long[] presentationTimesUs) {
    for (int i = 0; i < presentationTimesUs.length; i++) {
      MediaCodec.BufferInfo info = new MediaCodec.BufferInfo();
      info.set(0, 1024, presentationTimesUs[i], 0);
      callback.onOutputBufferAvailable(mockCodec, i, info);
    }
  }

  @Test
  public void testGetDecoderFramework_c2Decoders() {
    assertEquals(
        DecoderFramework.CODEC2, MediaCodecBridge.getDecoderFramework("c2.android.av1.decoder"));
    assertEquals(
        DecoderFramework.CODEC2,
        MediaCodecBridge.getDecoderFramework("c2.amlogic.av1.decoder.awesome"));
    assertEquals(
        DecoderFramework.CODEC2, MediaCodecBridge.getDecoderFramework("C2.qti.vp9.decoder"));
  }

  @Test
  public void testGetDecoderFramework_omxDecoders() {
    assertEquals(
        DecoderFramework.OMX,
        MediaCodecBridge.getDecoderFramework("OMX.amlogic.av1.decoder.awesome2"));
    assertEquals(
        DecoderFramework.OMX, MediaCodecBridge.getDecoderFramework("OMX.google.h264.decoder"));
    assertEquals(
        DecoderFramework.OMX, MediaCodecBridge.getDecoderFramework("omx.broadcom.video_decoder"));
  }

  @Test
  public void testGetDecoderFramework_unknownDecoders() {
    assertEquals(
        DecoderFramework.UNKNOWN, MediaCodecBridge.getDecoderFramework("unknown.video.decoder"));
    assertEquals(DecoderFramework.UNKNOWN, MediaCodecBridge.getDecoderFramework(""));
    assertEquals(DecoderFramework.UNKNOWN, MediaCodecBridge.getDecoderFramework(null));
  }

  @Test
  public void testFrameRateEstimator_disabledDoesNotSetOperatingRate() {
    MediaCodec mockCodec = mock(MediaCodec.class);
    MediaCodec.Callback callback =
        createBridgeAndCaptureCallback(
            mockCodec, "OMX.google.aac.decoder", /* enableFrameRateEstimator= */ false);

    dispatchOutputBuffers(mockCodec, callback, new long[] {0L, 23219L, 46438L, 69658L, 92878L});

    verify(mockCodec, never()).setParameters(any());
  }

  @Test
  public void testFrameRateEstimator_enabledSetsOperatingRate() {
    MediaCodec mockCodec = mock(MediaCodec.class);
    MediaCodec.Callback callback =
        createBridgeAndCaptureCallback(
            mockCodec, "OMX.google.h264.decoder", /* enableFrameRateEstimator= */ true);

    // Use 60 fps (different from the default mFps=30) so updateOperatingRate() triggers.
    dispatchOutputBuffers(mockCodec, callback, new long[] {0L, 16667L, 33333L, 50000L});

    ArgumentCaptor<Bundle> bundleCaptor = ArgumentCaptor.forClass(Bundle.class);
    verify(mockCodec).setParameters(bundleCaptor.capture());
    assertEquals(60.0f, bundleCaptor.getValue().getFloat(MediaFormat.KEY_OPERATING_RATE), 0.01f);
  }

  // Verifies that standard landscape playback (up to 1080p, odd heights, and unspecified hints)
  // passes decoder upper-bound validation.
  @Test
  public void testIsFrameSizeWithinBounds_acceptsLandscapeWithinLimits() {
    assertTrue(MediaCodecBridge.isFrameSizeWithinBounds(1920, 1080, 1920, 1080));
    assertTrue(MediaCodecBridge.isFrameSizeWithinBounds(1280, 720, 1920, 1080));
    assertTrue(MediaCodecBridge.isFrameSizeWithinBounds(1920, 1079, 1920, 1080));
    assertTrue(MediaCodecBridge.isFrameSizeWithinBounds(0, 0, 1920, 1080));
  }

  // Verifies that portrait Shorts playback succeeds on TVs whose decoders advertise landscape-only
  // upper bounds, and that landscape playback succeeds on portrait-advertised upper bounds.
  @Test
  public void testIsFrameSizeWithinBounds_acceptsSwappedOrientation() {
    assertTrue(MediaCodecBridge.isFrameSizeWithinBounds(1080, 1920, 1920, 1080));
    assertTrue(MediaCodecBridge.isFrameSizeWithinBounds(720, 1280, 1920, 1080));
    assertTrue(MediaCodecBridge.isFrameSizeWithinBounds(1079, 1920, 1920, 1080));
    assertTrue(MediaCodecBridge.isFrameSizeWithinBounds(2160, 3840, 3840, 2160));
    assertTrue(MediaCodecBridge.isFrameSizeWithinBounds(1920, 1080, 1080, 1920));
  }

  // Verifies that genuinely oversized streams (such as 8K on a 4K decoder or 4K on a 1080p
  // decoder) are still rejected in both landscape and portrait orientations.
  @Test
  public void testIsFrameSizeWithinBounds_rejectsOversizedStreamsInBothOrientations() {
    assertFalse(MediaCodecBridge.isFrameSizeWithinBounds(7680, 4320, 3840, 2160));
    assertFalse(MediaCodecBridge.isFrameSizeWithinBounds(4320, 7680, 3840, 2160));
    assertFalse(MediaCodecBridge.isFrameSizeWithinBounds(3840, 2160, 1920, 1080));
    assertFalse(MediaCodecBridge.isFrameSizeWithinBounds(2160, 3840, 1920, 1080));
  }

  // Verifies that square streams within the shorter decoder bound pass, while square and
  // off-by-one streams exceeding either bound in both orientations are rejected.
  @Test
  public void testIsFrameSizeWithinBounds_rejectsBoundaryAndSquareOverflows() {
    assertTrue(MediaCodecBridge.isFrameSizeWithinBounds(1080, 1080, 1920, 1080));
    assertFalse(MediaCodecBridge.isFrameSizeWithinBounds(1200, 1200, 1920, 1080));
    assertFalse(MediaCodecBridge.isFrameSizeWithinBounds(1921, 1080, 1920, 1080));
    assertFalse(MediaCodecBridge.isFrameSizeWithinBounds(1080, 1921, 1920, 1080));
    assertFalse(MediaCodecBridge.isFrameSizeWithinBounds(1920, 1081, 1920, 1080));
    assertFalse(MediaCodecBridge.isFrameSizeWithinBounds(1081, 1920, 1920, 1080));
  }
}
