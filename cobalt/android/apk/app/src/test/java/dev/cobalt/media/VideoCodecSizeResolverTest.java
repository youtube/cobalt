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

import android.os.Build;
import android.util.Size;
import java.util.Arrays;
import java.util.HashSet;
import java.util.Set;
import org.junit.Test;
import org.junit.runner.RunWith;
import org.robolectric.RobolectricTestRunner;
import org.robolectric.annotation.Config;

/**
 * Unit tests for {@link VideoCodecSizeResolver}.
 *
 * <p>Lifetime and ownership: Instantiated and owned by the JUnit test runner for the duration of
 * test execution.
 *
 * <p>Threading model: All tests execute sequentially on the main test runner thread.
 */
@RunWith(RobolectricTestRunner.class)
@Config(manifest = Config.NONE)
public class VideoCodecSizeResolverTest {

  private static final Size ALIGNMENT_2 = new Size(2, 2);
  private static final Size ALIGNMENT_16 = new Size(16, 16);

  private static final class FakeCapabilities implements VideoCodecSizeResolver.Capabilities {
    private final Size mMaxSupportedSize;
    private final Size mAlignment;
    private final Set<Size> mSupportedSizes;

    FakeCapabilities(Size maxSupportedSize, Size alignment, Size... supportedSizes) {
      mMaxSupportedSize = maxSupportedSize;
      mAlignment = alignment;
      mSupportedSizes = new HashSet<>(Arrays.asList(supportedSizes));
    }

    @Override
    public Size getMaxSupportedSize() {
      return mMaxSupportedSize;
    }

    @Override
    public Size getAlignment() {
      return mAlignment;
    }

    @Override
    public boolean isSizeSupported(Size size) {
      return mSupportedSizes.contains(size);
    }

    @Override
    public boolean areSizeAndRateSupported(Size size, double fps) {
      return mSupportedSizes.contains(size);
    }
  }

  @Test
  public void alignDimension_alreadyAligned() {
    assertEquals(1920, VideoCodecSizeResolver.alignDimension(1920, 16));
    assertEquals(1080, VideoCodecSizeResolver.alignDimension(1080, 2));
  }

  @Test
  public void alignDimension_roundsUpToNextMultiple() {
    assertEquals(1088, VideoCodecSizeResolver.alignDimension(1080, 16));
    assertEquals(720, VideoCodecSizeResolver.alignDimension(720, 16));
    assertEquals(1088, VideoCodecSizeResolver.alignDimension(1081, 16));
  }

  @Test
  public void alignDimension_nonPositiveAlignmentTreatedAsOne() {
    assertEquals(1080, VideoCodecSizeResolver.alignDimension(1080, 1));
    assertEquals(1080, VideoCodecSizeResolver.alignDimension(1080, 0));
    assertEquals(1080, VideoCodecSizeResolver.alignDimension(1080, -4));
  }

  @Test
  public void limitMaxVideoSizeTo1080p_landscapeOn16AlignedDecoder() {
    Size limited =
        VideoCodecSizeResolver.limitMaxVideoSizeTo1080p(
            VideoCodecSizeResolver.SIZE_4K, VideoCodecSizeResolver.SIZE_1080P, ALIGNMENT_16);
    assertEquals(new Size(1920, 1088), limited);
    // KEY_MAX_HEIGHT must be >= aligned KEY_HEIGHT.
    assertTrue(limited.getHeight() >= VideoCodecSizeResolver.alignDimension(1080, 16));
  }

  @Test
  public void limitMaxVideoSizeTo1080p_portraitOn16AlignedDecoder() {
    Size limited =
        VideoCodecSizeResolver.limitMaxVideoSizeTo1080p(
            VideoCodecSizeResolver.SIZE_4K,
            VideoCodecSizeResolver.SIZE_1080P_PORTRAIT,
            ALIGNMENT_16);
    assertEquals(new Size(1088, 1920), limited);
    // KEY_MAX_WIDTH must be >= aligned KEY_WIDTH.
    assertTrue(limited.getWidth() >= VideoCodecSizeResolver.alignDimension(1080, 16));
  }

  @Test
  public void limitMaxVideoSizeTo1080p_smallPortraitStreamExpandsToAligned1080pPortrait() {
    Size limited =
        VideoCodecSizeResolver.limitMaxVideoSizeTo1080p(
            VideoCodecSizeResolver.SIZE_4K, new Size(720, 1280), ALIGNMENT_16);
    assertEquals(new Size(1088, 1920), limited);
  }

  @Test
  public void limitMaxVideoSizeTo1080p_streamLargerThan1080pUsesAlignedStreamSize() {
    Size landscape =
        VideoCodecSizeResolver.limitMaxVideoSizeTo1080p(
            VideoCodecSizeResolver.SIZE_4K, new Size(2560, 1440), ALIGNMENT_16);
    assertEquals(new Size(2560, 1440), landscape);
    Size portrait =
        VideoCodecSizeResolver.limitMaxVideoSizeTo1080p(
            new Size(4096, 4096), new Size(1440, 2560), ALIGNMENT_16);
    assertEquals(new Size(1440, 2560), portrait);
  }

  @Test
  public void limitMaxVideoSizeTo1080p_clampedByDecoderUpperBound() {
    assertEquals(
        new Size(1280, 720),
        VideoCodecSizeResolver.limitMaxVideoSizeTo1080p(
            new Size(1280, 720), new Size(640, 360), ALIGNMENT_16));
    assertEquals(
        new Size(1088, 720),
        VideoCodecSizeResolver.limitMaxVideoSizeTo1080p(
            new Size(1280, 720), new Size(360, 640), ALIGNMENT_16));
    assertEquals(
        VideoCodecSizeResolver.SIZE_1080P,
        VideoCodecSizeResolver.limitMaxVideoSizeTo1080p(
            VideoCodecSizeResolver.SIZE_1080P, VideoCodecSizeResolver.SIZE_1080P, ALIGNMENT_16));
  }

  @Test
  public void limitMaxVideoSizeTo1080p_squareAndNonPositiveAlignment() {
    assertEquals(
        new Size(1920, 1088),
        VideoCodecSizeResolver.limitMaxVideoSizeTo1080p(
            VideoCodecSizeResolver.SIZE_4K, new Size(1080, 1080), ALIGNMENT_16));
    assertEquals(
        VideoCodecSizeResolver.SIZE_1080P,
        VideoCodecSizeResolver.limitMaxVideoSizeTo1080p(
            VideoCodecSizeResolver.SIZE_4K, new Size(1080, 1080), ALIGNMENT_2));
    assertEquals(
        VideoCodecSizeResolver.SIZE_1080P_PORTRAIT,
        VideoCodecSizeResolver.limitMaxVideoSizeTo1080p(
            VideoCodecSizeResolver.SIZE_4K, new Size(720, 1280), new Size(0, -1)));
  }

  @Test
  public void resolveMaxVideoSize_limitH264SkipsLandscapeFallbackForPortrait() {
    // Decoder only reports landscape 1080p in areSizeAndRateSupported(), rejecting portrait.
    FakeCapabilities caps =
        new FakeCapabilities(
            VideoCodecSizeResolver.SIZE_4K, ALIGNMENT_16, VideoCodecSizeResolver.SIZE_1080P);
    Size resolved =
        VideoCodecSizeResolver.resolveMaxVideoSize(
            /* requestedMaxSize= */ null,
            VideoCodecSizeResolver.SIZE_1080P_PORTRAIT,
            /* fps= */ 30,
            /* limitH264To1080p= */ true,
            Build.VERSION_CODES.Q,
            caps);
    assertEquals(new Size(1088, 1920), resolved);
  }

  @Test
  public void resolveMaxVideoSize_explicitMaxSizeBypasses1080pCap() {
    FakeCapabilities caps =
        new FakeCapabilities(
            VideoCodecSizeResolver.SIZE_4K, ALIGNMENT_16, VideoCodecSizeResolver.SIZE_4K);
    Size resolved =
        VideoCodecSizeResolver.resolveMaxVideoSize(
            VideoCodecSizeResolver.SIZE_4K,
            VideoCodecSizeResolver.SIZE_1080P,
            /* fps= */ 30,
            /* limitH264To1080p= */ true,
            Build.VERSION_CODES.Q,
            caps);
    assertEquals(VideoCodecSizeResolver.SIZE_4K, resolved);
  }

  @Test
  public void resolveMaxVideoSize_withFps_fallsBackFrom8kTo4k() {
    FakeCapabilities caps =
        new FakeCapabilities(
            VideoCodecSizeResolver.SIZE_8K, ALIGNMENT_16, VideoCodecSizeResolver.SIZE_4K);
    Size resolved =
        VideoCodecSizeResolver.resolveMaxVideoSize(
            /* requestedMaxSize= */ null,
            VideoCodecSizeResolver.SIZE_1080P,
            /* fps= */ 60,
            /* limitH264To1080p= */ false,
            Build.VERSION_CODES.Q,
            caps);
    assertEquals(VideoCodecSizeResolver.SIZE_4K, resolved);
  }

  @Test
  public void resolveMaxVideoSize_withFps_fallsBackTo1080pWhenNoneSupported() {
    FakeCapabilities caps = new FakeCapabilities(VideoCodecSizeResolver.SIZE_4K, ALIGNMENT_16);
    Size resolved =
        VideoCodecSizeResolver.resolveMaxVideoSize(
            /* requestedMaxSize= */ null,
            new Size(1280, 720),
            /* fps= */ 60,
            /* limitH264To1080p= */ false,
            Build.VERSION_CODES.Q,
            caps);
    assertEquals(VideoCodecSizeResolver.SIZE_1080P, resolved);
  }

  @Test
  public void resolveMaxVideoSize_withoutFps_usesSupportedMaxSize() {
    Size qhd = new Size(2560, 1440);
    FakeCapabilities caps = new FakeCapabilities(qhd, ALIGNMENT_16, qhd);
    Size resolved =
        VideoCodecSizeResolver.resolveMaxVideoSize(
            /* requestedMaxSize= */ null,
            new Size(1280, 720),
            /* fps= */ 0,
            /* limitH264To1080p= */ false,
            Build.VERSION_CODES.Q,
            caps);
    assertEquals(qhd, resolved);
  }

  @Test
  public void resolveMaxVideoSize_withoutFps_fallsBackTo4kThen1080p() {
    FakeCapabilities caps =
        new FakeCapabilities(
            VideoCodecSizeResolver.SIZE_8K, ALIGNMENT_16, VideoCodecSizeResolver.SIZE_1080P);
    Size resolved =
        VideoCodecSizeResolver.resolveMaxVideoSize(
            /* requestedMaxSize= */ null,
            VideoCodecSizeResolver.SIZE_1080P,
            /* fps= */ 0,
            /* limitH264To1080p= */ false,
            Build.VERSION_CODES.Q,
            caps);
    assertEquals(VideoCodecSizeResolver.SIZE_1080P, resolved);
  }

  @Test
  public void resolveMaxVideoSize_clamps8kTo4kOnApi28() {
    FakeCapabilities caps =
        new FakeCapabilities(
            VideoCodecSizeResolver.SIZE_8K, ALIGNMENT_16, VideoCodecSizeResolver.SIZE_8K);
    Size resolved =
        VideoCodecSizeResolver.resolveMaxVideoSize(
            /* requestedMaxSize= */ null,
            VideoCodecSizeResolver.SIZE_1080P,
            /* fps= */ 60,
            /* limitH264To1080p= */ false,
            Build.VERSION_CODES.P,
            caps);
    assertEquals(VideoCodecSizeResolver.SIZE_4K, resolved);
  }

  @Test
  public void resolveMaxVideoSize_allows8kOnApi29AndAbove() {
    FakeCapabilities caps =
        new FakeCapabilities(
            VideoCodecSizeResolver.SIZE_8K, ALIGNMENT_16, VideoCodecSizeResolver.SIZE_8K);
    Size resolved =
        VideoCodecSizeResolver.resolveMaxVideoSize(
            /* requestedMaxSize= */ null,
            VideoCodecSizeResolver.SIZE_1080P,
            /* fps= */ 60,
            /* limitH264To1080p= */ false,
            Build.VERSION_CODES.Q,
            caps);
    assertEquals(VideoCodecSizeResolver.SIZE_8K, resolved);
  }

  @Test
  public void squareMaxVideoSize_usesLongerSide() {
    Size square = new Size(3840, 3840);
    assertEquals(
        square,
        VideoCodecSizeResolver.squareMaxVideoSize(
            VideoCodecSizeResolver.SIZE_4K, Build.VERSION_CODES.Q));
    assertEquals(
        square,
        VideoCodecSizeResolver.squareMaxVideoSize(new Size(2160, 3840), Build.VERSION_CODES.Q));
  }

  @Test
  public void squareMaxVideoSize_staysWithinPlatformMaxSize() {
    assertEquals(
        VideoCodecSizeResolver.SIZE_8K,
        VideoCodecSizeResolver.squareMaxVideoSize(
            VideoCodecSizeResolver.SIZE_8K, Build.VERSION_CODES.Q));
    assertEquals(
        VideoCodecSizeResolver.SIZE_4K,
        VideoCodecSizeResolver.squareMaxVideoSize(
            VideoCodecSizeResolver.SIZE_4K, Build.VERSION_CODES.P));
  }
}
