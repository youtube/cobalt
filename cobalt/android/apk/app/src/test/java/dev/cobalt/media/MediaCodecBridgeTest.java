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
import static org.mockito.ArgumentMatchers.any;
import static org.mockito.Mockito.mock;
import static org.mockito.Mockito.never;
import static org.mockito.Mockito.verify;

<<<<<<< ours
import android.util.Size;
=======
import android.media.MediaCodec;
import android.media.MediaFormat;
import android.os.Bundle;
>>>>>>> theirs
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
 * for UMA telemetry, and operating-rate estimation gating.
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
<<<<<<< ours
  public void testLimitMaxVideoSizeTo1080p_landscapeCappedTo1080p() {
    assertEquals(
        new Size(1920, 1080),
        MediaCodecBridge.limitMaxVideoSizeTo1080p(3840, 2160, 1280, 720, 2, 2));
    assertEquals(
        new Size(1920, 1088),
        MediaCodecBridge.limitMaxVideoSizeTo1080p(3840, 2160, 1280, 720, 16, 16));
  }

  @Test
  public void testLimitMaxVideoSizeTo1080p_portraitCappedAndAligned() {
    assertEquals(
        new Size(1080, 1920),
        MediaCodecBridge.limitMaxVideoSizeTo1080p(3840, 2160, 360, 640, 2, 2));
    assertEquals(
        new Size(1088, 1920),
        MediaCodecBridge.limitMaxVideoSizeTo1080p(3840, 2160, 360, 640, 16, 16));
    assertEquals(
        new Size(1088, 1920),
        MediaCodecBridge.limitMaxVideoSizeTo1080p(1920, 1920, 1080, 1920, 16, 16));
  }

  @Test
  public void testLimitMaxVideoSizeTo1080p_preservesHintAbove1080p() {
    assertEquals(
        new Size(2560, 1440),
        MediaCodecBridge.limitMaxVideoSizeTo1080p(3840, 2160, 2560, 1440, 16, 16));
    assertEquals(
        new Size(1440, 2560),
        MediaCodecBridge.limitMaxVideoSizeTo1080p(4096, 4096, 1440, 2560, 16, 16));
  }

  @Test
  public void testLimitMaxVideoSizeTo1080p_clampsToDecoderMax() {
    assertEquals(
        new Size(1280, 720),
        MediaCodecBridge.limitMaxVideoSizeTo1080p(1280, 720, 1280, 720, 16, 16));
    assertEquals(
        new Size(1088, 720),
        MediaCodecBridge.limitMaxVideoSizeTo1080p(1280, 720, 360, 640, 16, 16));
    assertEquals(
        new Size(1920, 1080),
        MediaCodecBridge.limitMaxVideoSizeTo1080p(1920, 1080, 1920, 1080, 16, 16));
  }

  @Test
  public void testLimitMaxVideoSizeTo1080p_squareAndNonPositiveAlignment() {
    assertEquals(
        new Size(1920, 1080),
        MediaCodecBridge.limitMaxVideoSizeTo1080p(3840, 2160, 1080, 1080, 2, 2));
    assertEquals(
        new Size(1080, 1920),
        MediaCodecBridge.limitMaxVideoSizeTo1080p(3840, 2160, 720, 1280, 0, -1));
=======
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
>>>>>>> theirs
  }
}
