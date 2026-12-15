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
import static org.junit.Assert.assertNull;
import static org.mockito.ArgumentMatchers.anyInt;
import static org.mockito.ArgumentMatchers.anyString;
import static org.mockito.Mockito.doThrow;
import static org.mockito.Mockito.mock;
import static org.mockito.Mockito.verify;
import static org.mockito.Mockito.when;

import android.media.MediaCodecInfo;
import android.media.MediaCodecInfo.CodecCapabilities;
import android.media.MediaCodecInfo.CodecProfileLevel;
import android.media.MediaFormat;
import android.os.Build;
import dev.cobalt.media.PerformancePointsMetrics.PerformancePointsSupport;
import java.io.ByteArrayOutputStream;
import java.io.PrintStream;
import java.util.Arrays;
import java.util.Collections;
import java.util.Map;
import java.util.concurrent.RejectedExecutionException;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.concurrent.atomic.AtomicReference;
import org.chromium.base.metrics.RecordHistogram;
import org.chromium.base.metrics.UmaRecorder;
import org.chromium.base.metrics.UmaRecorderHolder;
import org.chromium.base.task.PostTask;
import org.chromium.base.test.BaseRobolectricTestRule;
import org.chromium.base.test.BaseRobolectricTestRunner;
import org.chromium.base.test.util.DisabledTest;
import org.junit.After;
import org.junit.Before;
import org.junit.Rule;
import org.junit.Test;
import org.junit.runner.RunWith;
import org.robolectric.annotation.Config;
import org.robolectric.shadows.MediaCodecInfoBuilder;
import org.robolectric.shadows.ShadowLog;
import org.robolectric.shadows.ShadowMediaCodecList;

/**
 * Unit tests for {@link PerformancePointsMetrics}.
 *
 * <p>Fake decoders are registered with {@link ShadowMediaCodecList}. Performance points are
 * published through the same "performance-point-*" capability keys the framework parses on device.
 *
 * <p>Tests run on the Robolectric main thread. Static state (the UMA recorder, the once-per-process
 * flag and the pre-native task queue) is reset in setUp() and tearDown().
 */
@RunWith(BaseRobolectricTestRunner.class)
@Config(manifest = Config.NONE, sdk = Build.VERSION_CODES.Q)
public class PerformancePointsMetricsTest {
  /** What a fake decoder publishes through its performance-point capability keys. */
  private enum Declares {
    POINTS,
    NONE,
    NOTHING
  }

  @Before
  public void setUp() {
    UmaRecorderHolder.resetForTesting();
    PerformancePointsMetrics.resetForTesting();
  }

  @After
  public void tearDown() throws InterruptedException {
    // Drop pre-native tasks left queued by scheduling tests, so they can't run in later tests.
    PostTask.flushJobsAndResetForTesting();
    UmaRecorderHolder.resetForTesting();
    PerformancePointsMetrics.resetForTesting();
  }

  @Test
  public void testClassify() {
    assertEquals(PerformancePointsSupport.NOT_DECLARED, PerformancePointsMetrics.classify(null));
    assertEquals(
        PerformancePointsSupport.DECLARED_NONE,
        PerformancePointsMetrics.classify(Collections.emptyList()));
    assertEquals(
        PerformancePointsSupport.DECLARED,
        PerformancePointsMetrics.classify(Arrays.asList(new Object())));
  }

  @Test
  public void testGetCodecSuffix() {
    assertEquals("H264", PerformancePointsMetrics.getCodecSuffix("video/avc"));
    assertEquals("H265", PerformancePointsMetrics.getCodecSuffix("video/hevc"));
    assertEquals("VP9", PerformancePointsMetrics.getCodecSuffix("video/x-vnd.on2.vp9"));
    assertEquals("AV1", PerformancePointsMetrics.getCodecSuffix("video/av01"));
    assertEquals("AV1", PerformancePointsMetrics.getCodecSuffix("VIDEO/AV01"));
    assertNull(PerformancePointsMetrics.getCodecSuffix("video/x-vnd.on2.vp8"));
    assertNull(PerformancePointsMetrics.getCodecSuffix("audio/mp4a-latm"));
    assertNull(PerformancePointsMetrics.getCodecSuffix(null));
  }

  @Test
  public void testComputeSupport_noDecoders() {
    Map<String, Integer> support = PerformancePointsMetrics.computeSupport();

    assertEquals(4, support.size());
    for (int value : support.values()) {
      assertEquals(PerformancePointsSupport.NO_HARDWARE_DECODER, value);
    }
  }

  @Test
  public void testComputeSupport_classifiesHardwareDecodersPerCodec() {
    addDecoder("c2.vendor.avc.decoder", "video/avc", /* hardware= */ true, Declares.POINTS);
    addDecoder("c2.vendor.hevc.decoder", "video/hevc", /* hardware= */ true, Declares.NONE);
    addDecoder(
        "c2.vendor.vp9.decoder", "video/x-vnd.on2.vp9", /* hardware= */ true, Declares.NOTHING);

    Map<String, Integer> support = PerformancePointsMetrics.computeSupport();

    assertEquals(PerformancePointsSupport.DECLARED, (int) support.get("H264"));
    assertEquals(PerformancePointsSupport.DECLARED_NONE, (int) support.get("H265"));
    assertEquals(PerformancePointsSupport.NOT_DECLARED, (int) support.get("VP9"));
    assertEquals(PerformancePointsSupport.NO_HARDWARE_DECODER, (int) support.get("AV1"));
  }

  @Test
  public void testComputeSupport_ignoresSoftwareDecoders() {
    addDecoder("c2.vendor.av1.sw.decoder", "video/av01", /* hardware= */ false, Declares.POINTS);

    Map<String, Integer> support = PerformancePointsMetrics.computeSupport();

    assertEquals(PerformancePointsSupport.NO_HARDWARE_DECODER, (int) support.get("AV1"));
  }

  @Test
  public void testComputeSupport_ignoresEncoders() {
    MediaCodecInfo encoder =
        MediaCodecInfoBuilder.newBuilder()
            .setName("c2.vendor.avc.encoder")
            .setIsEncoder(true)
            .setIsHardwareAccelerated(true)
            .setCapabilities(buildCapabilities("video/avc", /* isEncoder= */ true, Declares.POINTS))
            .build();
    ShadowMediaCodecList.addCodec(encoder);

    Map<String, Integer> support = PerformancePointsMetrics.computeSupport();

    assertEquals(PerformancePointsSupport.NO_HARDWARE_DECODER, (int) support.get("H264"));
  }

  @Test
  public void testComputeSupport_keepsMostInformativeResultAcrossDecoders() {
    addDecoder(
        "c2.vendor.vp9.decoder", "video/x-vnd.on2.vp9", /* hardware= */ true, Declares.NOTHING);
    addDecoder(
        "c2.vendor.vp9.decoder.secure", "video/x-vnd.on2.vp9", /* hardware= */ true, Declares.NONE);
    addDecoder("c2.vendor.avc.decoder", "video/avc", /* hardware= */ true, Declares.POINTS);
    addDecoder("c2.vendor.avc.decoder.secure", "video/avc", /* hardware= */ true, Declares.NOTHING);

    Map<String, Integer> support = PerformancePointsMetrics.computeSupport();

    assertEquals(PerformancePointsSupport.DECLARED_NONE, (int) support.get("VP9"));
    assertEquals(PerformancePointsSupport.DECLARED, (int) support.get("H264"));
  }

  @Test
  public void testRecord_emitsOneSamplePerCodec() {
    addDecoder("c2.vendor.av1.decoder", "video/av01", /* hardware= */ true, Declares.POINTS);

    PerformancePointsMetrics.record();

    assertEquals(
        1,
        RecordHistogram.getHistogramValueCountForTesting(
            PerformancePointsMetrics.METRIC_PREFIX + "AV1", PerformancePointsSupport.DECLARED));
    for (String codec : new String[] {"H264", "H265", "VP9"}) {
      assertEquals(
          1,
          RecordHistogram.getHistogramValueCountForTesting(
              PerformancePointsMetrics.METRIC_PREFIX + codec,
              PerformancePointsSupport.NO_HARDWARE_DECODER));
    }
  }

  @Test
  public void testMaybeRecordAsync_retriesAfterSchedulingFailure() {
    addDecoder("c2.vendor.av1.decoder", "video/av01", /* hardware= */ true, Declares.POINTS);
    AtomicInteger scheduleAttempts = new AtomicInteger();
    AtomicReference<Runnable> scheduled = new AtomicReference<>();
    // tearDown() resets this override through PostTask.flushJobsAndResetForTesting().
    PostTask.setPrenativeThreadPoolExecutorForTesting(
        task -> {
          if (scheduleAttempts.incrementAndGet() == 1) {
            throw new RejectedExecutionException("scheduler bug");
          }
          scheduled.set(task);
        });

    PerformancePointsMetrics.maybeRecordAsync();
    PerformancePointsMetrics.maybeRecordAsync();
    PerformancePointsMetrics.maybeRecordAsync();
    scheduled.get().run();

    assertEquals(2, scheduleAttempts.get());
    assertEquals(
        1,
        RecordHistogram.getHistogramTotalCountForTesting(
            PerformancePointsMetrics.METRIC_PREFIX + "AV1"));
  }

  @Test
  public void testComputeSupport_nullDecoderListAndEntriesAreSkippedWithoutError() {
    MediaCodecInfo working =
        addDecoder("c2.vendor.avc.decoder", "video/avc", /* hardware= */ true, Declares.POINTS);
    ByteArrayOutputStream logs = new ByteArrayOutputStream();
    PrintStream previousStream = ShadowLog.stream;
    ShadowLog.stream = new PrintStream(logs, /* autoFlush= */ true);

    Map<String, Integer> fromNullList;
    Map<String, Integer> fromNullEntry;
    try {
      fromNullList = PerformancePointsMetrics.computeSupport(null);
      fromNullEntry = PerformancePointsMetrics.computeSupport(new MediaCodecInfo[] {null, working});
    } finally {
      ShadowLog.stream = previousStream;
    }

    assertEquals(PerformancePointsSupport.NO_HARDWARE_DECODER, (int) fromNullList.get("H264"));
    assertEquals(PerformancePointsSupport.DECLARED, (int) fromNullEntry.get("H264"));
    assertFalse(logs.toString(), logs.toString().contains("Skipping decoder"));
  }

  @Test
  public void testComputeSupport_nullSupportedTypesIsSkippedWithoutError() {
    MediaCodecInfo empty = mock(MediaCodecInfo.class);
    when(empty.getName()).thenReturn("c2.vendor.empty.decoder");
    when(empty.isHardwareAccelerated()).thenReturn(true);
    when(empty.getSupportedTypes()).thenReturn(null);
    MediaCodecInfo working =
        addDecoder("c2.vendor.avc.decoder", "video/avc", /* hardware= */ true, Declares.POINTS);
    ByteArrayOutputStream logs = new ByteArrayOutputStream();
    PrintStream previousStream = ShadowLog.stream;
    ShadowLog.stream = new PrintStream(logs, /* autoFlush= */ true);

    Map<String, Integer> support;
    try {
      support = PerformancePointsMetrics.computeSupport(new MediaCodecInfo[] {empty, working});
    } finally {
      ShadowLog.stream = previousStream;
    }

    assertEquals(PerformancePointsSupport.DECLARED, (int) support.get("H264"));
    assertFalse(logs.toString(), logs.toString().contains("Skipping decoder"));
  }

  @Test
  public void testMaybeRecordAsync_recordsOncePerProcess() {
    addDecoder("c2.vendor.av1.decoder", "video/av01", /* hardware= */ true, Declares.POINTS);
    String histogram = PerformancePointsMetrics.METRIC_PREFIX + "AV1";

    PerformancePointsMetrics.maybeRecordAsync();
    PerformancePointsMetrics.maybeRecordAsync();
    assertEquals(0, RecordHistogram.getHistogramTotalCountForTesting(histogram));

    BaseRobolectricTestRule.runAllBackgroundAndUi();
    assertEquals(1, RecordHistogram.getHistogramTotalCountForTesting(histogram));

    PerformancePointsMetrics.maybeRecordAsync();
    BaseRobolectricTestRule.runAllBackgroundAndUi();
    assertEquals(1, RecordHistogram.getHistogramTotalCountForTesting(histogram));
  }

  @Test
  public void testComputeSupport_skipsDecoderThatThrows() {
    assertSkipsBrokenDecoder(new IllegalStateException("vendor bug"));
  }

  @Test
  public void testComputeSupport_skipsDecoderWithLinkageError() {
    assertSkipsBrokenDecoder(new NoSuchMethodError("vendor bug"));
  }

  private static void assertSkipsBrokenDecoder(Throwable error) {
    // Must look like a hardware decoder, or the software filter skips it before it can throw.
    MediaCodecInfo broken = mock(MediaCodecInfo.class);
    when(broken.getName()).thenReturn("c2.vendor.broken.decoder");
    when(broken.isHardwareAccelerated()).thenReturn(true);
    when(broken.getSupportedTypes()).thenThrow(error);
    MediaCodecInfo working =
        addDecoder("c2.vendor.avc.decoder", "video/avc", /* hardware= */ true, Declares.POINTS);

    Map<String, Integer> support =
        PerformancePointsMetrics.computeSupport(new MediaCodecInfo[] {broken, working});

    verify(broken).getSupportedTypes();
    assertEquals(PerformancePointsSupport.DECLARED, (int) support.get("H264"));
  }

  @Test
  public void testRecord_histogramFailureIsNotFatal() {
    UmaRecorder recorder = mock(UmaRecorder.class);
    doThrow(new IllegalStateException("recorder bug"))
        .when(recorder)
        .recordLinearHistogram(anyString(), anyInt(), anyInt(), anyInt(), anyInt());
    UmaRecorderHolder.setNonNativeDelegate(recorder);

    PerformancePointsMetrics.record();

    verify(recorder).recordLinearHistogram(anyString(), anyInt(), anyInt(), anyInt(), anyInt());
  }

  @Test
  public void testComputeSupport_capabilitiesThatThrowAreNotFatal() {
    MediaCodecInfo broken = mock(MediaCodecInfo.class);
    when(broken.getName()).thenReturn("c2.vendor.hevc.decoder");
    when(broken.isHardwareAccelerated()).thenReturn(true);
    when(broken.getSupportedTypes()).thenReturn(new String[] {"video/hevc", "video/avc"});
    when(broken.getCapabilitiesForType("video/hevc")).thenThrow(new NullPointerException());
    when(broken.getCapabilitiesForType("video/avc"))
        .thenReturn(buildCapabilities("video/avc", /* isEncoder= */ false, Declares.NONE));

    Map<String, Integer> support =
        PerformancePointsMetrics.computeSupport(new MediaCodecInfo[] {broken});

    assertEquals(PerformancePointsSupport.NO_HARDWARE_DECODER, (int) support.get("H265"));
    assertEquals(PerformancePointsSupport.DECLARED_NONE, (int) support.get("H264"));
  }

  @Test
  @Config(sdk = Build.VERSION_CODES.P)
  @DisabledTest(message = "b/597171670")
  public void testComputeSupport_apiUnavailableBeforeQ() {
    addDecoder("OMX.vendor.avc.decoder", "video/avc", /* hardware= */ true, Declares.NOTHING);

    Map<String, Integer> support = PerformancePointsMetrics.computeSupport();

    assertEquals(4, support.size());
    for (int value : support.values()) {
      assertEquals(PerformancePointsSupport.API_UNAVAILABLE, value);
    }
  }

  private static MediaCodecInfo addDecoder(
      String name, String mimeType, boolean hardware, Declares performancePoints) {
    MediaCodecInfoBuilder builder =
        MediaCodecInfoBuilder.newBuilder()
            .setName(name)
            .setIsEncoder(false)
            .setCapabilities(
                buildCapabilities(mimeType, /* isEncoder= */ false, performancePoints));
    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
      builder.setIsHardwareAccelerated(hardware).setIsSoftwareOnly(!hardware).setIsVendor(true);
    }
    MediaCodecInfo info = builder.build();
    ShadowMediaCodecList.addCodec(info);
    return info;
  }

  private static CodecCapabilities buildCapabilities(
      String mimeType, boolean isEncoder, Declares performancePoints) {
    MediaFormat format = new MediaFormat();
    format.setString(MediaFormat.KEY_MIME, mimeType);
    format.setString("size-range", "64x64-3840x2160");
    if (performancePoints == Declares.POINTS) {
      format.setString("performance-point-1920x1080-range", "60-60");
    } else if (performancePoints == Declares.NONE) {
      format.setString("performance-point-none", "0");
    }
    return MediaCodecInfoBuilder.CodecCapabilitiesBuilder.newBuilder()
        .setMediaFormat(format)
        .setIsEncoder(isEncoder)
        .setProfileLevels(new CodecProfileLevel[0])
        .setColorFormats(new int[] {CodecCapabilities.COLOR_FormatYUV420Flexible})
        .build();
  }
}
