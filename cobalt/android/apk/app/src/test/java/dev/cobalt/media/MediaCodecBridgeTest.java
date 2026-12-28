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

import android.media.MediaCodec;
import android.media.MediaFormat;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import dev.cobalt.media.MediaCodecBridge.DecoderFramework;
import dev.cobalt.media.MediaCodecBridge.PresentedFrameCoalescer;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.List;
import java.util.concurrent.TimeUnit;
import org.junit.After;
import org.junit.Before;
import org.junit.Test;
import org.junit.runner.RunWith;
import org.mockito.ArgumentCaptor;
import org.robolectric.RobolectricTestRunner;
import org.robolectric.Shadows;
import org.robolectric.annotation.Config;

/**
 * Unit tests for {@link MediaCodecBridge}.
 *
 * <p>This test suite verifies decoder framework detection (Codec2 vs OpenMAX vs unknown) used for
 * UMA telemetry, operating-rate estimation gating, and the coalescing of counter-only
 * presented-frame callbacks.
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
        FrameRenderedCallbackMode.DISABLED,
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

  @Test
  public void testPresentedFrameCoalescer_firstFramePushesImmediatelyWithNoExtraTimer() {
    Handler handler = new Handler(Looper.getMainLooper());
    List<Integer> pushed = new ArrayList<>();
    PresentedFrameCoalescer[] ref = new PresentedFrameCoalescer[1];
    ref[0] =
        new PresentedFrameCoalescer(
            handler,
            () -> {
              int frames = ref[0].takePendingFramesLocked();
              if (frames > 0) {
                pushed.add(frames);
              }
            });

    ref[0].onFrameRendered();
    assertEquals(Collections.singletonList(1), pushed);

    // Advancing the looper should not trigger any extra pushes.
    Shadows.shadowOf(Looper.getMainLooper()).idleFor(1000, TimeUnit.MILLISECONDS);
    assertEquals(Collections.singletonList(1), pushed);
  }

  @Test
  public void testPresentedFrameCoalescer_coalescesWithinIntervalAndFlushesTrailingFrames() {
    Handler handler = new Handler(Looper.getMainLooper());
    List<Integer> pushed = new ArrayList<>();
    PresentedFrameCoalescer[] ref = new PresentedFrameCoalescer[1];
    ref[0] =
        new PresentedFrameCoalescer(
            handler,
            () -> {
              int frames = ref[0].takePendingFramesLocked();
              if (frames > 0) {
                pushed.add(frames);
              }
            });

    // Frame 1 pushes immediately.
    ref[0].onFrameRendered();
    assertEquals(Collections.singletonList(1), pushed);

    // Frames 2..4 coalesce within the 250 ms window without pushing early.
    ref[0].onFrameRendered();
    Shadows.shadowOf(Looper.getMainLooper()).idleFor(100, TimeUnit.MILLISECONDS);
    ref[0].onFrameRendered();
    Shadows.shadowOf(Looper.getMainLooper()).idleFor(149, TimeUnit.MILLISECONDS);
    ref[0].onFrameRendered();
    assertEquals(Collections.singletonList(1), pushed);

    // At 250 ms from frame 2, all 3 trailing frames flush even though callbacks stopped.
    Shadows.shadowOf(Looper.getMainLooper()).idleFor(1, TimeUnit.MILLISECONDS);
    assertEquals(Arrays.asList(1, 3), pushed);

    // Idle after trailing flush triggers no redundant wakeups/pushes.
    Shadows.shadowOf(Looper.getMainLooper()).idleFor(1000, TimeUnit.MILLISECONDS);
    assertEquals(Arrays.asList(1, 3), pushed);
  }

  @Test
  public void testPresentedFrameCoalescer_drainOnFlushResetsImmediatePushWithoutStranding() {
    Handler handler = new Handler(Looper.getMainLooper());
    List<Integer> pushed = new ArrayList<>();
    PresentedFrameCoalescer[] ref = new PresentedFrameCoalescer[1];
    ref[0] =
        new PresentedFrameCoalescer(
            handler,
            () -> {
              int frames = ref[0].takePendingFramesLocked();
              if (frames > 0) {
                pushed.add(frames);
              }
            });

    ref[0].onFrameRendered(); // immediate push: 1
    ref[0].onFrameRendered(); // buffered, schedules 250 ms timer
    ref[0].onFrameRendered(); // buffered
    assertEquals(2, ref[0].drainOnFlush());
    assertEquals(0, ref[0].drainOnFlush());

    // First frame after drainOnFlush() pushes right away.
    ref[0].onFrameRendered();
    assertEquals(Arrays.asList(1, 1), pushed);

    // Next frame arrives before old timer expires; old timer flushes it without stranding.
    ref[0].onFrameRendered();
    Shadows.shadowOf(Looper.getMainLooper()).idleFor(250, TimeUnit.MILLISECONDS);
    assertEquals(Arrays.asList(1, 1, 1), pushed);

    // Subsequent frame schedules a fresh timer normally.
    ref[0].onFrameRendered();
    Shadows.shadowOf(Looper.getMainLooper()).idleFor(250, TimeUnit.MILLISECONDS);
    assertEquals(Arrays.asList(1, 1, 1, 1), pushed);
  }

  @Test
  public void testPresentedFrameCoalescer_releaseDrainsAndSuppressesPostReleaseCallbacks() {
    Handler handler = new Handler(Looper.getMainLooper());
    List<Integer> pushed = new ArrayList<>();
    PresentedFrameCoalescer[] ref = new PresentedFrameCoalescer[1];
    ref[0] =
        new PresentedFrameCoalescer(
            handler,
            () -> {
              int frames = ref[0].takePendingFramesLocked();
              if (frames > 0) {
                pushed.add(frames);
              }
            });

    ref[0].onFrameRendered(); // immediate push: 1
    ref[0].onFrameRendered(); // buffered
    ref[0].onFrameRendered(); // buffered

    assertEquals(2, ref[0].markReleasedAndDrainLocked());
    ref[0].cancelPendingFlush();

    // Post-release callbacks and timer ticks must neither push nor double-drain.
    ref[0].onFrameRendered();
    Shadows.shadowOf(Looper.getMainLooper()).idleFor(1000, TimeUnit.MILLISECONDS);
    assertEquals(Collections.singletonList(1), pushed);
    assertEquals(0, ref[0].takePendingFramesLocked());
  }
}
