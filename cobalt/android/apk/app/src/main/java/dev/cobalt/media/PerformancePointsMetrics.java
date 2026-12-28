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

import android.media.MediaCodecInfo;
import android.media.MediaCodecInfo.CodecCapabilities;
import android.media.MediaCodecInfo.VideoCapabilities;
import android.media.MediaCodecList;
import android.os.Build;
import androidx.annotation.IntDef;
import androidx.annotation.Nullable;
import androidx.annotation.RequiresApi;
import androidx.annotation.VisibleForTesting;
import dev.cobalt.util.Log;
import java.lang.annotation.Retention;
import java.lang.annotation.RetentionPolicy;
import java.util.Collections;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.concurrent.atomic.AtomicBoolean;
import org.chromium.base.metrics.RecordHistogram;
import org.chromium.base.task.PostTask;
import org.chromium.base.task.TaskTraits;

/**
 * Records UMA describing whether the hardware video decoders on a device declare performance points
 * via {@link VideoCapabilities#getSupportedPerformancePoints()}, split by codec.
 *
 * <p>Lifetime and ownership: Non-instantiable utility class with static methods only. Its
 * once-per-process state lives for the lifetime of the process.
 *
 * <p>Threading model: {@link #maybeRecordAsync()} may be called from any thread. The decoder scan
 * runs at most once per process on a best-effort background task, because enumerating {@link
 * MediaCodecList} can block on IPC to the media server.
 */
public final class PerformancePointsMetrics {
  @VisibleForTesting
  static final String METRIC_PREFIX = "Cobalt.Media.Android.PerformancePointsSupport.";

  // These values are persisted to logs. Entries should not be renumbered and
  // numeric values should never be reused. Keep in sync with
  // AndroidPerformancePointsSupport in tools/metrics/histograms/metadata/cobalt/enums.xml.
  //
  // Values are ordered so that, when a device has several hardware decoders for the same codec,
  // the largest value is the most informative one and is the one recorded.
  @IntDef({
    PerformancePointsSupport.API_UNAVAILABLE,
    PerformancePointsSupport.NO_HARDWARE_DECODER,
    PerformancePointsSupport.NOT_DECLARED,
    PerformancePointsSupport.DECLARED_NONE,
    PerformancePointsSupport.DECLARED
  })
  @Retention(RetentionPolicy.SOURCE)
  @VisibleForTesting
  @interface PerformancePointsSupport {
    // getSupportedPerformancePoints() requires API 29 (Android Q).
    int API_UNAVAILABLE = 0;
    // No hardware decoder exists for the codec.
    int NO_HARDWARE_DECODER = 1;
    // The decoder returned null: it did not publish performance points.
    int NOT_DECLARED = 2;
    // The decoder returned an empty list: it explicitly published no performance points.
    int DECLARED_NONE = 3;
    // The decoder returned at least one performance point.
    int DECLARED = 4;
    int NUM_ENTRIES = 5;
  }

  /** Histogram suffix to MIME type for each tracked codec. */
  private static final Map<String, String> CODECS;

  static {
    Map<String, String> codecs = new LinkedHashMap<>();
    codecs.put("H264", MediaCodecBridge.MimeTypes.VIDEO_H264);
    codecs.put("H265", MediaCodecBridge.MimeTypes.VIDEO_H265);
    codecs.put("VP9", MediaCodecBridge.MimeTypes.VIDEO_VP9);
    codecs.put("AV1", MediaCodecBridge.MimeTypes.VIDEO_AV1);
    CODECS = Collections.unmodifiableMap(codecs);
  }

  private static final AtomicBoolean sRecorded = new AtomicBoolean();

  private PerformancePointsMetrics() {}

  /**
   * Schedules the once-per-process recording. Later calls in the same process are no-ops. Never
   * throws: this is telemetry only, so any failure is logged and dropped.
   *
   * <p>Failures are caught as {@code RuntimeException | LinkageError}: the latter covers vendor or
   * framework classes and methods that are missing or mismatched at runtime. Other errors, such as
   * OutOfMemoryError, are left to the default handler because the process cannot continue anyway.
   */
  public static void maybeRecordAsync() {
    if (!sRecorded.compareAndSet(false, true)) {
      return;
    }
    try {
      PostTask.postTask(TaskTraits.BEST_EFFORT_MAY_BLOCK, PerformancePointsMetrics::record);
    } catch (RuntimeException | LinkageError e) {
      // Nothing was scheduled, so allow a later call to retry.
      sRecorded.set(false);
      Log.w(TAG, "Failed to schedule performance point metrics", e);
    }
  }

  /**
   * Scans the decoders and records one sample per tracked codec. Runs on a background thread, where
   * an uncaught exception would crash the process, so every failure is caught here.
   */
  @VisibleForTesting
  static void record() {
    try {
      for (Map.Entry<String, Integer> entry : computeSupport().entrySet()) {
        RecordHistogram.recordEnumeratedHistogram(
            METRIC_PREFIX + entry.getKey(), entry.getValue(), PerformancePointsSupport.NUM_ENTRIES);
      }
    } catch (RuntimeException | LinkageError e) {
      Log.w(TAG, "Failed to record performance point metrics", e);
    }
  }

  /**
   * Returns the support value for each tracked codec, keyed by histogram suffix. Throws if the
   * decoders cannot be enumerated; record() catches that.
   */
  @VisibleForTesting
  static Map<String, Integer> computeSupport() {
    if (Build.VERSION.SDK_INT < Build.VERSION_CODES.Q) {
      return newSupportMap(PerformancePointsSupport.API_UNAVAILABLE);
    }
    return computeSupport(new MediaCodecList(MediaCodecList.ALL_CODECS).getCodecInfos());
  }

  /** Returns the support value for each tracked codec across the given decoders. */
  @VisibleForTesting
  @RequiresApi(Build.VERSION_CODES.Q)
  static Map<String, Integer> computeSupport(MediaCodecInfo[] codecInfos) {
    Map<String, Integer> support = newSupportMap(PerformancePointsSupport.NO_HARDWARE_DECODER);
    if (codecInfos == null) {
      return support;
    }
    for (MediaCodecInfo info : codecInfos) {
      if (info == null) {
        continue;
      }
      // Vendor codec data is parsed lazily on some devices. Skip a decoder that fails, so the
      // other decoders are still counted.
      try {
        if (info.isEncoder() || MediaCodecUtil.isSoftwareDecoder(info)) {
          continue;
        }
        String[] supportedTypes = info.getSupportedTypes();
        if (supportedTypes == null) {
          continue;
        }
        for (String mimeType : supportedTypes) {
          String codec = getCodecSuffix(mimeType);
          if (codec == null) {
            continue;
          }
          @PerformancePointsSupport int value = getSupport(info, mimeType);
          support.put(codec, Math.max(support.get(codec), value));
        }
      } catch (RuntimeException | LinkageError e) {
        Log.w(TAG, "Skipping decoder for performance point metrics", e);
      }
    }
    return support;
  }

  /** Returns a map with every tracked codec set to value, in histogram order. */
  private static Map<String, Integer> newSupportMap(@PerformancePointsSupport int value) {
    Map<String, Integer> support = new LinkedHashMap<>();
    for (String codec : CODECS.keySet()) {
      support.put(codec, value);
    }
    return support;
  }

  /**
   * Returns the support value of one decoder for one MIME type. Failure to read the capabilities is
   * reported as NO_HARDWARE_DECODER, so another decoder for the same codec can still win. Caught
   * here rather than in the caller so the decoder's other MIME types are still counted.
   */
  @RequiresApi(Build.VERSION_CODES.Q)
  private static @PerformancePointsSupport int getSupport(MediaCodecInfo info, String mimeType) {
    try {
      CodecCapabilities codecCapabilities = info.getCapabilitiesForType(mimeType);
      VideoCapabilities videoCapabilities =
          codecCapabilities == null ? null : codecCapabilities.getVideoCapabilities();
      if (videoCapabilities == null) {
        return PerformancePointsSupport.NO_HARDWARE_DECODER;
      }
      return classify(videoCapabilities.getSupportedPerformancePoints());
    } catch (RuntimeException | LinkageError e) {
      Log.w(TAG, "Failed to get capabilities of %s for %s", info.getName(), mimeType, e);
      return PerformancePointsSupport.NO_HARDWARE_DECODER;
    }
  }

  /** Maps the result of getSupportedPerformancePoints() to a support value. */
  @VisibleForTesting
  static @PerformancePointsSupport int classify(@Nullable List<?> performancePoints) {
    if (performancePoints == null) {
      return PerformancePointsSupport.NOT_DECLARED;
    }
    return performancePoints.isEmpty()
        ? PerformancePointsSupport.DECLARED_NONE
        : PerformancePointsSupport.DECLARED;
  }

  /** Returns the histogram suffix for a tracked MIME type, or null if it is not tracked. */
  @VisibleForTesting
  static @Nullable String getCodecSuffix(String mimeType) {
    for (Map.Entry<String, String> entry : CODECS.entrySet()) {
      if (entry.getValue().equalsIgnoreCase(mimeType)) {
        return entry.getKey();
      }
    }
    return null;
  }

  @VisibleForTesting
  static void resetForTesting() {
    sRecorded.set(false);
  }
}
