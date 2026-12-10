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
import static org.junit.Assert.assertTrue;
import static org.mockito.ArgumentMatchers.any;
import static org.mockito.Mockito.mock;
import static org.mockito.Mockito.never;
import static org.mockito.Mockito.verify;

import android.media.MediaCodec;
import android.media.MediaFormat;
import android.os.Handler;
import dev.cobalt.media.MediaCodecBridge.DecoderFramework;
import org.junit.Test;
import org.junit.runner.RunWith;
import org.mockito.ArgumentCaptor;
import org.robolectric.RobolectricTestRunner;
import org.robolectric.annotation.Config;

/**
 * Unit tests for {@link MediaCodecBridge}.
 *
 * <p>This test suite verifies the correctness of decoder framework detection logic (Codec2 vs
 * OpenMAX vs unknown) used for UMA telemetry, and that only video codecs get an operating rate.
 *
 * <p>Lifetime and ownership: Instantiated and owned by the JUnit test runner for the duration of
 * test execution.
 *
 * <p>Threading model: All tests execute sequentially on the main test runner thread.
 */
@RunWith(RobolectricTestRunner.class)
@Config(manifest = Config.NONE)
public class MediaCodecBridgeTest {
  // Rate of the fake audio output buffers. It differs from the bridge's default of 30 frames per
  // second, so a frame rate estimator would change the operating rate.
  private static final int AUDIO_BUFFERS_PER_SECOND = 100;
  // Time between the presentation timestamps of consecutive buffers.
  private static final long AUDIO_BUFFER_DURATION_US = 1_000_000 / AUDIO_BUFFERS_PER_SECOND;
  // More than the frame rate estimator's minimum of 4 frames, so it would produce an estimate.
  private static final int AUDIO_BUFFER_COUNT = 30;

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
  public void testAudioDecoder_doesNotSetOperatingRate() {
    MediaCodecBridgeJni.setInstanceForTesting(mock(MediaCodecBridge.Natives.class));
    MediaCodec codec = mock(MediaCodec.class);
    MediaCodecBridge bridge =
        new MediaCodecBridge(
            /* nativeMediaCodecBridge= */ 1,
            codec,
            "c2.test.aac.decoder",
            TunnelModeAudioSessionId.NONE,
            /* enableFrameRendererListener= */ false);
    ArgumentCaptor<MediaCodec.Callback> callback =
        ArgumentCaptor.forClass(MediaCodec.Callback.class);
    verify(codec).setCallback(callback.capture(), any(Handler.class));
    assertTrue(bridge.configureAudio(new MediaFormat(), /* crypto= */ null, /* flags= */ 0));

    MediaCodec.BufferInfo info = new MediaCodec.BufferInfo();
    for (int i = 0; i < AUDIO_BUFFER_COUNT; i++) {
      info.set(
          /* offset= */ 0,
          /* size= */ 0,
          /* presentationTimeUs= */ i * AUDIO_BUFFER_DURATION_US,
          /* flags= */ 0);
      callback.getValue().onOutputBufferAvailable(codec, /* index= */ 0, info);
    }

    verify(codec, never()).setParameters(any());
  }
}
