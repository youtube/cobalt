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
import static org.mockito.ArgumentMatchers.anyInt;
import static org.mockito.ArgumentMatchers.anyLong;
import static org.mockito.Mockito.doThrow;
import static org.mockito.Mockito.mock;
import static org.mockito.Mockito.never;
import static org.mockito.Mockito.verify;
import static org.mockito.Mockito.when;
import static org.robolectric.Shadows.shadowOf;

import android.media.MediaCodec;
import android.media.MediaFormat;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import dev.cobalt.features.StarboardFeatureList;
import dev.cobalt.features.StarboardFeatureListJni;
import dev.cobalt.features.StarboardFeatures;
import dev.cobalt.media.MediaCodecBridge.DecoderFramework;
import org.junit.After;
import org.junit.Before;
import org.junit.Test;
import org.junit.runner.RunWith;
import org.mockito.ArgumentCaptor;
import org.robolectric.RobolectricTestRunner;
import org.robolectric.annotation.Config;
import org.robolectric.util.ReflectionHelpers;
import org.robolectric.util.ReflectionHelpers.ClassParameter;

/**
 * Unit tests for {@link MediaCodecBridge}.
 *
 * <p>This test suite verifies decoder framework detection logic (Codec2 vs OpenMAX vs unknown) used
 * for UMA telemetry, video frame-size upper-bound validation, operating-rate estimation gating, and
 * stale-callback suppression across start/flush/restart.
 *
 * <p>Lifetime and ownership: Instantiated and owned by the JUnit test runner for the duration of
 * test execution.
 *
 * <p>Threading model: All tests execute sequentially on the main test runner thread.
 */
@RunWith(RobolectricTestRunner.class)
@Config(manifest = Config.NONE)
public class MediaCodecBridgeTest {
  private static final long NATIVE_BRIDGE = 12345L;

  private MediaCodecBridge.Natives mMockNatives;
  private StarboardFeatureList.Natives mMockFeatures;
  private MediaCodec mMockMediaCodec;

  @Before
  public void setUp() {
    mMockNatives = mock(MediaCodecBridge.Natives.class);
    MediaCodecBridgeJni.setInstanceForTesting(mMockNatives);
    mMockFeatures = mock(StarboardFeatureList.Natives.class);
    when(mMockFeatures.isEnabled(StarboardFeatures.DROP_STALE_MEDIA_CODEC_CALLBACKS_ON_FLUSH))
        .thenReturn(true);
    StarboardFeatureListJni.setInstanceForTesting(mMockFeatures);
    mMockMediaCodec = mock(MediaCodec.class);
  }

  @After
  public void tearDown() {
    MediaCodecBridgeJni.setInstanceForTesting(null);
    StarboardFeatureListJni.setInstanceForTesting(null);
    shadowOf(Looper.getMainLooper()).idle();
  }

  private MediaCodec.Callback captureCallback(MediaCodecBridge unusedBridge) {
    ArgumentCaptor<MediaCodec.Callback> captor = ArgumentCaptor.forClass(MediaCodec.Callback.class);
    verify(mMockMediaCodec).setCallback(captor.capture(), any(Handler.class));
    return captor.getValue();
  }

  private MediaCodecBridge createBridge() {
    return new MediaCodecBridge(
        NATIVE_BRIDGE,
        mMockMediaCodec,
        "c2.android.av1.decoder",
        TunnelModeAudioSessionId.NONE,
        /* enableFrameRendererListener= */ false,
        /* enableFrameRateEstimator= */ true);
  }

  private static MediaCodec.Callback createBridgeAndCaptureCallback(
      MediaCodec mockCodec, String decoderName, boolean enableFrameRateEstimator) {
    MediaCodecBridge bridge =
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
    assertTrue(bridge.start());
    shadowOf(Looper.getMainLooper()).idle();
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

  @Test
  public void testStart_ignoresCallbacksUntilStartDrains() {
    MediaCodecBridge bridge = createBridge();
    MediaCodec.Callback callback = captureCallback(bridge);

    callback.onInputBufferAvailable(mMockMediaCodec, 0);
    assertTrue(bridge.start());
    callback.onInputBufferAvailable(mMockMediaCodec, 1);
    verify(mMockNatives, never()).onMediaCodecInputBufferAvailable(anyLong(), anyInt());

    shadowOf(Looper.getMainLooper()).idle();
    callback.onInputBufferAvailable(mMockMediaCodec, 2);
    verify(mMockNatives).onMediaCodecInputBufferAvailable(NATIVE_BRIDGE, 2);
  }

  @Test
  public void testFlushAndRestart_ignoresStaleInputAndOutputCallbacksUntilRestartDrains() {
    MediaCodecBridge bridge = createBridge();
    MediaCodec.Callback callback = captureCallback(bridge);
    assertTrue(bridge.start());
    shadowOf(Looper.getMainLooper()).idle();

    assertEquals(MediaCodecStatus.OK, bridge.flush());

    // Stale callbacks arriving after flush() are discarded even if the main
    // looper idles before restart() is called.
    callback.onInputBufferAvailable(mMockMediaCodec, 0);
    MediaCodec.BufferInfo info = new MediaCodec.BufferInfo();
    info.set(0, 128, 1000L, 0);
    callback.onOutputBufferAvailable(mMockMediaCodec, 0, info);
    shadowOf(Looper.getMainLooper()).idle();
    callback.onInputBufferAvailable(mMockMediaCodec, 1);

    // Pre-restart callbacks queued ahead of restart()'s completion task are
    // also discarded.
    assertTrue(bridge.restart());
    callback.onInputBufferAvailable(mMockMediaCodec, 2);
    callback.onOutputBufferAvailable(mMockMediaCodec, 2, info);

    verify(mMockNatives, never()).onMediaCodecInputBufferAvailable(anyLong(), anyInt());
    verify(mMockNatives, never())
        .onMediaCodecOutputBufferAvailable(
            anyLong(), anyInt(), anyInt(), anyInt(), anyLong(), anyInt());

    // Once restart()'s posted task drains on the main looper, fresh callbacks flow.
    shadowOf(Looper.getMainLooper()).idle();

    callback.onInputBufferAvailable(mMockMediaCodec, 3);
    callback.onOutputBufferAvailable(mMockMediaCodec, 4, info);

    verify(mMockNatives).onMediaCodecInputBufferAvailable(NATIVE_BRIDGE, 3);
    verify(mMockNatives).onMediaCodecOutputBufferAvailable(NATIVE_BRIDGE, 4, 0, 0, 1000L, 128);
  }

  @Test
  public void testFlushAndRestart_backToBackFlushesIgnoreCallbacksUntilLatestRestartDrains() {
    MediaCodecBridge bridge = createBridge();
    MediaCodec.Callback callback = captureCallback(bridge);
    assertTrue(bridge.start());
    shadowOf(Looper.getMainLooper()).idle();

    MediaCodec.BufferInfo info = new MediaCodec.BufferInfo();
    info.set(0, 64, 2000L, 0);

    // First flush + restart posts sequence 1 completion task.
    assertEquals(MediaCodecStatus.OK, bridge.flush());
    assertTrue(bridge.restart());
    callback.onInputBufferAvailable(mMockMediaCodec, 0);

    // Second flush + restart runs before the first restart's task executes on
    // the main looper, bumping sequence to 2.
    assertEquals(MediaCodecStatus.OK, bridge.flush());
    assertTrue(bridge.restart());

    // Running only the first restart's task (sequence 1) must not re-enable
    // callbacks while sequence 2 is still pending.
    shadowOf(Looper.getMainLooper()).runOneTask();
    callback.onInputBufferAvailable(mMockMediaCodec, 1);
    callback.onOutputBufferAvailable(mMockMediaCodec, 1, info);

    verify(mMockNatives, never()).onMediaCodecInputBufferAvailable(anyLong(), anyInt());
    verify(mMockNatives, never())
        .onMediaCodecOutputBufferAvailable(
            anyLong(), anyInt(), anyInt(), anyInt(), anyLong(), anyInt());

    // Draining the second restart's task restores callback delivery.
    shadowOf(Looper.getMainLooper()).idle();
    callback.onInputBufferAvailable(mMockMediaCodec, 2);
    callback.onOutputBufferAvailable(mMockMediaCodec, 3, info);

    verify(mMockNatives).onMediaCodecInputBufferAvailable(NATIVE_BRIDGE, 2);
    verify(mMockNatives).onMediaCodecOutputBufferAvailable(NATIVE_BRIDGE, 3, 0, 0, 2000L, 64);
  }

  @Test
  public void testFlushAndRestart_failedStartKeepsCallbacksSuppressed() {
    MediaCodecBridge bridge = createBridge();
    MediaCodec.Callback callback = captureCallback(bridge);
    assertTrue(bridge.start());
    shadowOf(Looper.getMainLooper()).idle();

    assertEquals(MediaCodecStatus.OK, bridge.flush());
    doThrow(new IllegalStateException("start failed")).when(mMockMediaCodec).start();

    assertFalse(bridge.restart());
    shadowOf(Looper.getMainLooper()).idle();

    callback.onInputBufferAvailable(mMockMediaCodec, 0);
    verify(mMockNatives, never()).onMediaCodecInputBufferAvailable(anyLong(), anyInt());
  }

  @Test
  public void testFlush_failedFlushKeepsCallbacksSuppressed() {
    MediaCodecBridge bridge = createBridge();
    MediaCodec.Callback callback = captureCallback(bridge);
    assertTrue(bridge.start());
    shadowOf(Looper.getMainLooper()).idle();

    doThrow(new IllegalStateException("flush failed")).when(mMockMediaCodec).flush();

    assertEquals(MediaCodecStatus.ERROR, bridge.flush());
    shadowOf(Looper.getMainLooper()).idle();

    callback.onInputBufferAvailable(mMockMediaCodec, 0);
    verify(mMockNatives, never()).onMediaCodecInputBufferAvailable(anyLong(), anyInt());
  }

  @Test
  public void testFlush_stillReportsErrorsDuringFlush() {
    MediaCodecBridge bridge = createBridge();
    MediaCodec.Callback callback = captureCallback(bridge);
    assertTrue(bridge.start());
    shadowOf(Looper.getMainLooper()).idle();

    MediaCodec.CodecException exception =
        ReflectionHelpers.callConstructor(
            MediaCodec.CodecException.class,
            ClassParameter.from(int.class, MediaCodec.CodecException.ERROR_RECLAIMED),
            ClassParameter.from(int.class, 0),
            ClassParameter.from(String.class, "codec error"));

    assertEquals(MediaCodecStatus.OK, bridge.flush());
    callback.onError(mMockMediaCodec, exception);

    verify(mMockNatives)
        .onMediaCodecError(
            NATIVE_BRIDGE,
            exception.isRecoverable(),
            exception.isTransient(),
            exception.getDiagnosticInfo());
  }

  @Test
  public void testFlush_whenFeatureDisabledPreservesLegacyBehavior() {
    when(mMockFeatures.isEnabled(StarboardFeatures.DROP_STALE_MEDIA_CODEC_CALLBACKS_ON_FLUSH))
        .thenReturn(false);
    MediaCodecBridge bridge = createBridge();
    MediaCodec.Callback callback = captureCallback(bridge);
    MediaCodec.BufferInfo info = new MediaCodec.BufferInfo();
    info.set(0, 128, 1000L, 0);

    // Input callbacks are not gated before start() or during flush() in legacy mode.
    assertEquals(MediaCodecStatus.OK, bridge.flush());
    callback.onInputBufferAvailable(mMockMediaCodec, 0);
    callback.onOutputBufferAvailable(mMockMediaCodec, 0, info);

    verify(mMockNatives).onMediaCodecInputBufferAvailable(NATIVE_BRIDGE, 0);
    verify(mMockNatives, never())
        .onMediaCodecOutputBufferAvailable(
            anyLong(), anyInt(), anyInt(), anyInt(), anyLong(), anyInt());

    // Draining flush()'s runnable clears mIsFlushing even without restart().
    shadowOf(Looper.getMainLooper()).idle();
    callback.onOutputBufferAvailable(mMockMediaCodec, 1, info);
    verify(mMockNatives).onMediaCodecOutputBufferAvailable(NATIVE_BRIDGE, 1, 0, 0, 1000L, 128);
  }
}
