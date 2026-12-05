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
import android.os.Handler;
import android.os.Looper;
import android.util.Size;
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
 * <p>This test suite verifies the correctness of decoder framework detection logic (Codec2 vs
 * OpenMAX vs unknown) used for UMA telemetry.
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
        /* enableFrameRendererListener= */ false);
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
