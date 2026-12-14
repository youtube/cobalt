// Copyright 2024 The Cobalt Authors. All Rights Reserved.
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
//
// Copyright 2018 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package dev.cobalt.media;

import static dev.cobalt.media.Log.TAG;

import android.media.MediaCodec;
import android.media.MediaCodecInfo;
import android.media.MediaCodecInfo.CodecCapabilities;
import android.media.MediaCodecInfo.VideoCapabilities;
import android.media.MediaCrypto;
import android.media.MediaFormat;
import android.util.Size;
import android.view.Surface;
import androidx.annotation.Nullable;
import dev.cobalt.media.MediaCodecBridge.ColorInfo;
import dev.cobalt.media.MediaCodecBridge.CreateMediaCodecBridgeResult;
import dev.cobalt.media.MediaCodecBridge.DecoderFramework;
import dev.cobalt.util.Log;
import java.util.Locale;
import org.chromium.base.metrics.RecordHistogram;
import org.jni_zero.CalledByNative;

class MediaCodecBridgeBuilder {
  @CalledByNative
  public static void createVideoDecoder(
      long nativeMediaCodecBridge,
      String mime,
      String decoderName,
      // `widthHint` and `heightHint` are used to create the Android video format, which don't have
      // to be directly related to the resolution of the video.
      int widthHint,
      int heightHint,
      int fps,
      int maxWidth,
      int maxHeight,
      Surface surface,
      MediaCrypto crypto,
      ColorInfo colorInfo,
      int tunnelModeAudioSessionId,
      int maxVideoInputSize,
      boolean enableFrameRendererListener,
      boolean skipVideoFramesOver60Fps,
      CreateMediaCodecBridgeResult outCreateMediaCodecBridgeResult) {
    MediaCodec mediaCodec = null;
    outCreateMediaCodecBridgeResult.mMediaCodecBridge = null;

    if (decoderName.equals("")) {
      String message = "Invalid decoder name.";
      Log.e(TAG, message);
      outCreateMediaCodecBridgeResult.mErrorMessage = message;
      return;
    }

    try {
      Log.i(TAG, "Creating \"%s\" decoder.", decoderName);
      mediaCodec = MediaCodec.createByCodecName(decoderName);
    } catch (Exception e) {
      String message =
          String.format(
              Locale.US,
              "Failed to create MediaCodec: %s, mustSupportSecure: %s, DecoderName: %s",
              mime,
              crypto != null,
              decoderName);
      message += ", exception: " + e.toString();
      Log.e(TAG, message);
      outCreateMediaCodecBridgeResult.mErrorMessage = message;
      return;
    }
    if (mediaCodec == null) {
      outCreateMediaCodecBridgeResult.mErrorMessage = "mediaCodec is null";
      return;
    }

    MediaFormat mediaFormat;
    MediaCodecBridge bridge = null;
    try {
      MediaCodecInfo codecInfo = mediaCodec.getCodecInfo();
      if (codecInfo == null) {
        outCreateMediaCodecBridgeResult.mErrorMessage = "codecInfo is null";
        return;
      }
      CodecCapabilities codecCapabilities = codecInfo.getCapabilitiesForType(mime);
      if (codecCapabilities == null) {
        outCreateMediaCodecBridgeResult.mErrorMessage = "codecCapabilities is null";
        return;
      }
      VideoCapabilities videoCapabilities = codecCapabilities.getVideoCapabilities();
      if (videoCapabilities == null) {
        outCreateMediaCodecBridgeResult.mErrorMessage = "videoCapabilities is null";
        return;
      }
      // Fail when the stream is larger than the decoder supports, for example 8K on a 4K device.
      // Starting the decoder anyway fails inside the vendor codec, which could lead to a platform
      // crash. Only the upper bounds are checked, because isSizeSupported() also rejects sizes that
      // decoders play fine, such as odd heights.
      if (widthHint > videoCapabilities.getSupportedWidths().getUpper()
          || heightHint > videoCapabilities.getSupportedHeights().getUpper()) {
        String message =
            String.format(
                Locale.US,
                "%s doesn't support the frame size %dx%d",
                decoderName,
                widthHint,
                heightHint);
        Log.e(TAG, message);
        outCreateMediaCodecBridgeResult.mErrorMessage = message;
        return;
      }

      Size frameSizeHint = new Size(widthHint, heightHint);
      Size alignedSize = VideoCodecSizeResolver.alignVideoSize(frameSizeHint, videoCapabilities);
      Size requestedMaxSize = maxWidth > 0 && maxHeight > 0 ? new Size(maxWidth, maxHeight) : null;
      Size maxVideoSize =
          VideoCodecSizeResolver.resolveMaxVideoSize(
              mime, requestedMaxSize, frameSizeHint, fps, videoCapabilities);
      ColorInfo hdrColorInfo =
          colorInfo != null && MediaCodecUtil.isHdrCapableVideoDecoder(mime, codecCapabilities)
              ? colorInfo
              : null;
      mediaFormat =
          MediaFormatBuilder.createVideoDecoderFormat(
              mime,
              alignedSize,
              maxVideoSize,
              hdrColorInfo,
              tunnelModeAudioSessionId,
              maxVideoInputSize);

      bridge =
          new MediaCodecBridge(
              nativeMediaCodecBridge,
              mediaCodec,
              decoderName,
              tunnelModeAudioSessionId,
              enableFrameRendererListener);
      bridge.setSkipVideoFramesOver60Fps(skipVideoFramesOver60Fps);
      MediaCodecOutputTracker.get().register(bridge);
    } finally {
      if (bridge == null) {
        mediaCodec.release();
      }
    }

    if (!bridge.configureVideo(mediaFormat, surface, crypto, 0, outCreateMediaCodecBridgeResult)) {
      Log.e(TAG, "Failed to configure video codec.");
      bridge.release();
      // outCreateMediaCodecBridgeResult.mErrorMessage is set inside configureVideo() on error.
      return;
    }
    if (!bridge.start(outCreateMediaCodecBridgeResult)) {
      Log.e(TAG, "Failed to start video codec.");
      bridge.release();
      // outCreateMediaCodecBridgeResult.mErrorMessage is set inside start() on error.
      return;
    }

    RecordHistogram.recordEnumeratedHistogram(
        MediaCodecBridge.METRIC_DECODER_FRAMEWORK,
        MediaCodecBridge.getDecoderFramework(decoderName),
        DecoderFramework.NUM_ENTRIES);

    outCreateMediaCodecBridgeResult.mMediaCodecBridge = bridge;
  }

  @CalledByNative
  public static MediaCodecBridge createAudioDecoder(
      long nativeMediaCodecBridge,
      String mime,
      String decoderName,
      int sampleRate,
      int channelCount,
      MediaCrypto crypto,
      @Nullable byte[] configurationData) {
    if (decoderName.equals("")) {
      Log.e(TAG, "Invalid decoder name.");
      return null;
    }
    MediaCodec mediaCodec = null;
    try {
      Log.i(TAG, "Creating \"%s\" decoder.", decoderName);
      mediaCodec = MediaCodec.createByCodecName(decoderName);
    } catch (Exception e) {
      Log.e(TAG, "Failed to create MediaCodec: %s, DecoderName: %s", mime, decoderName, e);
      return null;
    }
    if (mediaCodec == null) {
      return null;
    }
    MediaCodecBridge bridge =
        new MediaCodecBridge(
            nativeMediaCodecBridge,
            mediaCodec,
            decoderName,
            TunnelModeAudioSessionId.NONE,
            /* enableFrameRendererListener= */ false);

    byte[][] csds = {};
    boolean frameHasAdtsHeader = false;
    if (mime.contains("opus")) {
      csds = MediaFormatBuilder.starboardParseOpusConfigurationData(sampleRate, configurationData);
      if (csds == null) {
        bridge.release();
        return null;
      }
    } else {
      // TODO: Determine if we should explicitly check the mime for AAC audio before setting
      // frameHasAdtsHeader to true, as more codecs may be supported here in the future.
      frameHasAdtsHeader = true;
    }
    MediaFormat mediaFormat =
        MediaFormatBuilder.createAudioFormat(
            mime, sampleRate, channelCount, csds, frameHasAdtsHeader);

    if (!bridge.configureAudio(mediaFormat, crypto, 0)) {
      Log.e(TAG, "Failed to configure audio codec.");
      bridge.release();
      return null;
    }
    if (!bridge.start()) {
      Log.e(TAG, "Failed to start audio codec.");
      bridge.release();
      return null;
    }

    return bridge;
  }
}
