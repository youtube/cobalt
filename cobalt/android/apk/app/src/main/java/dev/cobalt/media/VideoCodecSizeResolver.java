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

import static dev.cobalt.media.Log.TAG;

import android.media.MediaCodecInfo.VideoCapabilities;
import android.os.Build;
import android.util.Size;
import androidx.annotation.Nullable;
import dev.cobalt.features.StarboardFeatureList;
import dev.cobalt.features.StarboardFeatures;
import dev.cobalt.util.Log;

/**
 * Pure sizing and alignment helper for Android video {@link android.media.MediaCodec}
 * configuration.
 *
 * <p>Lifetime and ownership: Stateless utility class with a private constructor and static methods;
 * never instantiated.
 *
 * <p>Threading model: All static methods are stateless and thread-safe, and may be called from any
 * thread.
 */
final class VideoCodecSizeResolver {
  static final Size SIZE_8K = new Size(7680, 4320);
  static final Size SIZE_4K = new Size(3840, 2160);
  static final Size SIZE_1080P = new Size(1920, 1080);
  static final Size SIZE_1080P_PORTRAIT = new Size(1080, 1920);

  private static final int MIN_HEIGHT_FOR_IS_SIZE_SUPPORTED_CHECK = 480;
  private static final Size[] FALLBACK_SIZES_WITH_FPS = {SIZE_8K, SIZE_4K, SIZE_1080P};
  private static final Size[] FALLBACK_SIZES_WITHOUT_FPS = {SIZE_4K, SIZE_1080P};

  /** Minimal adapter over {@link VideoCapabilities} to allow unit testing without mocking. */
  interface Capabilities {
    Size getMaxSupportedSize();

    Size getAlignment();

    boolean isSizeSupported(Size size);

    boolean areSizeAndRateSupported(Size size, double fps);

    static Capabilities from(VideoCapabilities videoCapabilities) {
      return new Capabilities() {
        @Override
        public Size getMaxSupportedSize() {
          return new Size(
              videoCapabilities.getSupportedWidths().getUpper(),
              videoCapabilities.getSupportedHeights().getUpper());
        }

        @Override
        public Size getAlignment() {
          return new Size(
              videoCapabilities.getWidthAlignment(), videoCapabilities.getHeightAlignment());
        }

        @Override
        public boolean isSizeSupported(Size size) {
          return videoCapabilities.isSizeSupported(size.getWidth(), size.getHeight());
        }

        @Override
        public boolean areSizeAndRateSupported(Size size, double fps) {
          return videoCapabilities.areSizeAndRateSupported(size.getWidth(), size.getHeight(), fps);
        }
      };
    }
  }

  private VideoCodecSizeResolver() {}

  /** Rounds {@code size} up to the next multiple of {@code alignment} (minimum alignment 1). */
  static int alignDimension(int size, int alignment) {
    int effectiveAlignment = Math.max(1, alignment);
    int ceilDivide = (size + effectiveAlignment - 1) / effectiveAlignment;
    return ceilDivide * effectiveAlignment;
  }

  /** Aligns initial stream dimensions to the decoder's required width and height alignment. */
  static Size alignVideoSize(Size frameSize, VideoCapabilities videoCapabilities) {
    return alignVideoSize(
        frameSize,
        new Size(videoCapabilities.getWidthAlignment(), videoCapabilities.getHeightAlignment()));
  }

  /** Aligns {@code frameSize} up to the given width and height {@code alignment}. */
  static Size alignVideoSize(Size frameSize, Size alignment) {
    return new Size(
        alignDimension(frameSize.getWidth(), alignment.getWidth()),
        alignDimension(frameSize.getHeight(), alignment.getHeight()));
  }

  /**
   * Resolves the {@code KEY_MAX_WIDTH} and {@code KEY_MAX_HEIGHT} to configure on the video
   * decoder, applying the optional H.264 1080p cap or the capability fallback ladder, then clamping
   * to the platform's maximum supported resolution for the current Android API level.
   */
  static Size resolveMaxVideoSize(
      String mime,
      @Nullable Size requestedMaxSize,
      Size frameSize,
      int fps,
      VideoCapabilities videoCapabilities) {
    // TODO(b/568493652): Remove the feature once the experiment is complete.
    boolean limitH264To1080p =
        (requestedMaxSize == null
                || requestedMaxSize.getWidth() <= 0
                || requestedMaxSize.getHeight() <= 0)
            && MediaCodecBridge.MimeTypes.VIDEO_H264.equals(mime)
            && StarboardFeatureList.isEnabled(StarboardFeatures.LIMIT_H264_MAX_VIDEO_SIZE_TO1080P);
    return resolveMaxVideoSize(
        requestedMaxSize,
        frameSize,
        fps,
        limitH264To1080p,
        Build.VERSION.SDK_INT,
        Capabilities.from(videoCapabilities));
  }

  static Size resolveMaxVideoSize(
      @Nullable Size requestedMaxSize,
      Size frameSize,
      int fps,
      boolean limitH264To1080p,
      int sdkInt,
      Capabilities capabilities) {
    Size maxSize;
    if (requestedMaxSize != null
        && requestedMaxSize.getWidth() > 0
        && requestedMaxSize.getHeight() > 0) {
      maxSize = requestedMaxSize;
      Log.i(
          TAG,
          "Evaluate maxWidth and maxHeight (%d, %d) passed in",
          maxSize.getWidth(),
          maxSize.getHeight());
    } else {
      maxSize = capabilities.getMaxSupportedSize();
      Log.i(
          TAG,
          "maxWidth and maxHeight not passed in, using result of getSupportedWidths()/Heights()"
              + " (%d, %d)",
          maxSize.getWidth(),
          maxSize.getHeight());

      if (limitH264To1080p) {
        Size limitedSize =
            limitMaxVideoSizeTo1080p(maxSize, frameSize, capabilities.getAlignment());
        Log.i(
            TAG,
            "Limited H264 maxWidth and maxHeight to (%d, %d) for size hint (%d, %d)",
            limitedSize.getWidth(),
            limitedSize.getHeight(),
            frameSize.getWidth(),
            frameSize.getHeight());
        return clampToPlatformMaxSize(limitedSize, sdkInt);
      }
    }

    Size resolved =
        fps > 0
            ? resolveFallbackSizeWithFps(maxSize, fps, capabilities)
            : resolveFallbackSizeWithoutFps(maxSize, capabilities);
    return clampToPlatformMaxSize(resolved, sdkInt);
  }

  /**
   * Clamps {@code size} to the maximum resolution supported on the given Android API level.
   *
   * <p>Cobalt only supports 8K playback on Android 10 (API 29) and above. Clamping API {@code <=
   * 28} to 4K avoids MediaCodec configuration failures and buffer over-allocation on older Android
   * decoders that report >4K upper bounds (b/166296774, b/168741143).
   */
  static Size clampToPlatformMaxSize(Size size, int sdkInt) {
    Size platformMaxSize = sdkInt > 28 ? SIZE_8K : SIZE_4K;
    return new Size(
        Math.min(platformMaxSize.getWidth(), size.getWidth()),
        Math.min(platformMaxSize.getHeight(), size.getHeight()));
  }

  private static Size resolveFallbackSizeWithFps(Size maxSize, int fps, Capabilities capabilities) {
    if (capabilities.areSizeAndRateSupported(maxSize, fps)) {
      Log.i(
          TAG,
          "Set maxWidth and maxHeight to (%d, %d)@%d per `areSizeAndRateSupported()`",
          maxSize.getWidth(),
          maxSize.getHeight(),
          fps);
      return maxSize;
    }

    Log.w(
        TAG,
        "maxWidth and maxHeight (%d, %d)@%d not supported per `areSizeAndRateSupported()`,"
            + " continue searching",
        maxSize.getWidth(),
        maxSize.getHeight(),
        fps);
    Size resolved = null;
    for (Size candidate : FALLBACK_SIZES_WITH_FPS) {
      if (maxSize.getHeight() >= candidate.getHeight()
          && capabilities.areSizeAndRateSupported(candidate, fps)) {
        resolved = candidate;
        break;
      }
    }
    if (resolved == null) {
      Log.e(TAG, "Failed to find a compatible resolution");
      resolved = SIZE_1080P;
    }
    Log.i(
        TAG,
        "Set maxWidth and maxHeight to (%d, %d)@%d per `areSizeAndRateSupported()`",
        resolved.getWidth(),
        resolved.getHeight(),
        fps);
    return resolved;
  }

  private static Size resolveFallbackSizeWithoutFps(Size maxSize, Capabilities capabilities) {
    if (maxSize.getHeight() >= MIN_HEIGHT_FOR_IS_SIZE_SUPPORTED_CHECK
        && capabilities.isSizeSupported(maxSize)) {
      // Technically we can do this check for all resolutions, but only check for resolution with
      // height more than 480p to minimize production impact. To use a lower resolution is more
      // to reduce memory footprint, and optimize for lower resolution isn't as helpful anyway.
      Log.i(
          TAG,
          "Set maxWidth and maxHeight to (%d, %d) per `isSizeSupported()`",
          maxSize.getWidth(),
          maxSize.getHeight());
      return maxSize;
    }

    Size resolved = null;
    for (Size candidate : FALLBACK_SIZES_WITHOUT_FPS) {
      if (maxSize.getHeight() >= candidate.getHeight() && capabilities.isSizeSupported(candidate)) {
        resolved = candidate;
        break;
      }
    }
    if (resolved == null) {
      Log.e(TAG, "Failed to find a compatible resolution");
      resolved = SIZE_1080P;
    }
    Log.i(
        TAG,
        "Set maxWidth and maxHeight to (%d, %d) per `isSizeSupported()`",
        resolved.getWidth(),
        resolved.getHeight());
    return resolved;
  }

  /**
   * Returns an aligned 1080p cap in the stream's orientation (1920x1080 for landscape, 1080x1920
   * for portrait), bounded by the decoder's max size and never smaller than the aligned initial
   * stream size.
   */
  static Size limitMaxVideoSizeTo1080p(Size maxSize, Size frameSize, Size alignment) {
    Size cap1080p = frameSize.getHeight() > frameSize.getWidth() ? SIZE_1080P_PORTRAIT : SIZE_1080P;
    Size unalignedTarget =
        new Size(
            Math.max(frameSize.getWidth(), cap1080p.getWidth()),
            Math.max(frameSize.getHeight(), cap1080p.getHeight()));
    Size target = alignVideoSize(unalignedTarget, alignment);
    return new Size(
        Math.min(maxSize.getWidth(), target.getWidth()),
        Math.min(maxSize.getHeight(), target.getHeight()));
  }
}
