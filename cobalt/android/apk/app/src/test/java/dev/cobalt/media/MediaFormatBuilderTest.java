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
import static org.junit.Assert.assertNotNull;
import static org.junit.Assert.assertTrue;

import android.media.MediaCodecInfo.CodecCapabilities;
import android.media.MediaFormat;
import android.os.Build;
import android.util.Size;
import dev.cobalt.media.MediaCodecBridge.ColorInfo;
import dev.cobalt.media.MediaCodecBridge.MimeTypes;
import org.junit.Test;
import org.junit.runner.RunWith;
import org.robolectric.RobolectricTestRunner;
import org.robolectric.annotation.Config;
import org.robolectric.util.ReflectionHelpers;

/**
 * Unit tests for {@link MediaFormatBuilder}.
 *
 * <p>Lifetime and ownership: Instantiated and owned by the JUnit test runner for the duration of
 * test execution.
 *
 * <p>Threading model: All tests execute sequentially on the main test runner thread.
 */
@RunWith(RobolectricTestRunner.class)
@Config(manifest = Config.NONE)
public class MediaFormatBuilderTest {

  private static ColorInfo makeColorInfo(int colorRange, int colorStandard, int colorTransfer) {
    return new ColorInfo(
        colorRange,
        colorStandard,
        colorTransfer,
        0.68f,
        0.32f,
        0.265f,
        0.69f,
        0.15f,
        0.06f,
        0.3127f,
        0.329f,
        1000.0f,
        0.0001f,
        1000,
        400);
  }

  @Test
  public void createVideoDecoderFormat_basicFieldsAndNoOptionalKeys() {
    MediaFormat format =
        MediaFormatBuilder.createVideoDecoderFormat(
            MimeTypes.VIDEO_VP9,
            new Size(1920, 1080),
            new Size(3840, 2160),
            /* hdrColorInfo= */ null,
            TunnelModeAudioSessionId.NONE,
            /* maxVideoInputSize= */ 0);

    assertEquals(MimeTypes.VIDEO_VP9, format.getString(MediaFormat.KEY_MIME));
    assertEquals(1920, format.getInteger(MediaFormat.KEY_WIDTH));
    assertEquals(1080, format.getInteger(MediaFormat.KEY_HEIGHT));
    assertEquals(3840, format.getInteger(MediaFormat.KEY_MAX_WIDTH));
    assertEquals(2160, format.getInteger(MediaFormat.KEY_MAX_HEIGHT));
    assertFalse(format.containsKey(MediaFormat.KEY_COLOR_TRANSFER));
    assertFalse(format.containsKey(MediaFormat.KEY_COLOR_STANDARD));
    assertFalse(format.containsKey(MediaFormat.KEY_COLOR_RANGE));
    assertFalse(format.containsKey(MediaFormat.KEY_HDR_STATIC_INFO));
    assertFalse(format.containsKey(MediaFormat.KEY_AUDIO_SESSION_ID));
    assertFalse(format.containsKey(MediaFormat.KEY_PRIORITY));
    // VP9 compression ratio 4: (3840 * 2160 * 3) / (2 * 4).
    assertEquals((3840 * 2160 * 3) / 8, format.getInteger(MediaFormat.KEY_MAX_INPUT_SIZE));
  }

  @Test
  public void createVideoDecoderFormat_setsHdrMetadataWithColorRange() {
    ColorInfo colorInfo =
        makeColorInfo(
            MediaFormat.COLOR_RANGE_LIMITED,
            MediaFormat.COLOR_STANDARD_BT2020,
            MediaFormat.COLOR_TRANSFER_ST2084);

    MediaFormat format =
        MediaFormatBuilder.createVideoDecoderFormat(
            MimeTypes.VIDEO_AV1,
            new Size(3840, 2160),
            new Size(3840, 2160),
            colorInfo,
            TunnelModeAudioSessionId.NONE,
            /* maxVideoInputSize= */ 0);

    assertEquals(
        MediaFormat.COLOR_TRANSFER_ST2084, format.getInteger(MediaFormat.KEY_COLOR_TRANSFER));
    assertEquals(
        MediaFormat.COLOR_STANDARD_BT2020, format.getInteger(MediaFormat.KEY_COLOR_STANDARD));
    assertEquals(MediaFormat.COLOR_RANGE_LIMITED, format.getInteger(MediaFormat.KEY_COLOR_RANGE));
    assertNotNull(format.getByteBuffer(MediaFormat.KEY_HDR_STATIC_INFO));
  }

  @Test
  public void createVideoDecoderFormat_omitsColorRangeWhenUnspecified() {
    ColorInfo colorInfo =
        makeColorInfo(0, MediaFormat.COLOR_STANDARD_BT2020, MediaFormat.COLOR_TRANSFER_HLG);

    MediaFormat format =
        MediaFormatBuilder.createVideoDecoderFormat(
            MimeTypes.VIDEO_VP9,
            new Size(1920, 1080),
            new Size(1920, 1080),
            colorInfo,
            TunnelModeAudioSessionId.NONE,
            /* maxVideoInputSize= */ 0);

    assertEquals(MediaFormat.COLOR_TRANSFER_HLG, format.getInteger(MediaFormat.KEY_COLOR_TRANSFER));
    assertEquals(
        MediaFormat.COLOR_STANDARD_BT2020, format.getInteger(MediaFormat.KEY_COLOR_STANDARD));
    assertFalse(format.containsKey(MediaFormat.KEY_COLOR_RANGE));
    assertNotNull(format.getByteBuffer(MediaFormat.KEY_HDR_STATIC_INFO));
  }

  @Test
  public void createVideoDecoderFormat_setsTunnelModeKeys() {
    int audioSessionId = 42;
    MediaFormat format =
        MediaFormatBuilder.createVideoDecoderFormat(
            MimeTypes.VIDEO_VP9,
            new Size(1920, 1080),
            new Size(1920, 1080),
            /* hdrColorInfo= */ null,
            audioSessionId,
            /* maxVideoInputSize= */ 0);

    assertTrue(format.getFeatureEnabled(CodecCapabilities.FEATURE_TunneledPlayback));
    assertEquals(audioSessionId, format.getInteger(MediaFormat.KEY_AUDIO_SESSION_ID));
    assertEquals(0, format.getInteger(MediaFormat.KEY_PRIORITY));
  }

  @Test
  public void createVideoDecoderFormat_explicitMaxInputSizeOverridesHeuristic() {
    int explicitMaxInputSize = 123_456;
    MediaFormat format =
        MediaFormatBuilder.createVideoDecoderFormat(
            MimeTypes.VIDEO_H264,
            new Size(1920, 1080),
            new Size(3840, 2160),
            /* hdrColorInfo= */ null,
            TunnelModeAudioSessionId.NONE,
            explicitMaxInputSize);

    assertEquals(explicitMaxInputSize, format.getInteger(MediaFormat.KEY_MAX_INPUT_SIZE));
  }

  @Test
  public void maybeSetMaxVideoInputSize_h264RoundsUpToMacroblocks() {
    MediaFormat format = MediaFormat.createVideoFormat(MimeTypes.VIDEO_H264, 1920, 1080);

    MediaFormatBuilder.maybeSetMaxVideoInputSize(format);

    // 1080 rounds up to 1088 (68 * 16).
    int expected = (1920 * 1088 * 3) / 4;
    assertEquals(expected, format.getInteger(MediaFormat.KEY_MAX_INPUT_SIZE));
  }

  @Test
  public void maybeSetMaxVideoInputSize_h264SkippedOnBravia2015() {
    String originalModel = Build.MODEL;
    ReflectionHelpers.setStaticField(Build.class, "MODEL", "BRAVIA 4K 2015");
    try {
      MediaFormat format = MediaFormat.createVideoFormat(MimeTypes.VIDEO_H264, 3840, 2160);
      MediaFormatBuilder.maybeSetMaxVideoInputSize(format);
      assertFalse(format.containsKey(MediaFormat.KEY_MAX_INPUT_SIZE));
    } finally {
      ReflectionHelpers.setStaticField(Build.class, "MODEL", originalModel);
    }
  }

  @Test
  public void maybeSetMaxVideoInputSize_vp8AndHevcAndAv1() {
    MediaFormat vp8 = MediaFormat.createVideoFormat(MimeTypes.VIDEO_VP8, 1280, 720);
    MediaFormatBuilder.maybeSetMaxVideoInputSize(vp8);
    assertEquals((1280 * 720 * 3) / 4, vp8.getInteger(MediaFormat.KEY_MAX_INPUT_SIZE));

    MediaFormat hevc = MediaFormat.createVideoFormat(MimeTypes.VIDEO_H265, 1920, 1080);
    MediaFormatBuilder.maybeSetMaxVideoInputSize(hevc);
    assertEquals((1920 * 1080 * 3) / 8, hevc.getInteger(MediaFormat.KEY_MAX_INPUT_SIZE));

    MediaFormat av1 = MediaFormat.createVideoFormat(MimeTypes.VIDEO_AV1, 1920, 1080);
    MediaFormatBuilder.maybeSetMaxVideoInputSize(av1);
    assertEquals((1920 * 1080 * 3) / 8, av1.getInteger(MediaFormat.KEY_MAX_INPUT_SIZE));
  }

  @Test
  public void maybeSetMaxVideoInputSize_unknownOrNullMimeLeavesUnset() {
    MediaFormat unknown = MediaFormat.createVideoFormat("video/x-unknown", 1920, 1080);
    MediaFormatBuilder.maybeSetMaxVideoInputSize(unknown);
    assertFalse(unknown.containsKey(MediaFormat.KEY_MAX_INPUT_SIZE));

    MediaFormat nullMime = MediaFormat.createVideoFormat(null, 1920, 1080);
    MediaFormatBuilder.maybeSetMaxVideoInputSize(nullMime);
    assertFalse(nullMime.containsKey(MediaFormat.KEY_MAX_INPUT_SIZE));
  }

  @Test
  public void maybeSetMaxVideoInputSize_usesLargerOfFormatAndMaxDimensions() {
    MediaFormat format = MediaFormat.createVideoFormat(MimeTypes.VIDEO_VP9, 1920, 1080);
    format.setInteger(MediaFormat.KEY_MAX_WIDTH, 1280);
    format.setInteger(MediaFormat.KEY_MAX_HEIGHT, 2160);

    MediaFormatBuilder.maybeSetMaxVideoInputSize(format);

    assertEquals((1920 * 2160 * 3) / 8, format.getInteger(MediaFormat.KEY_MAX_INPUT_SIZE));
  }
}
