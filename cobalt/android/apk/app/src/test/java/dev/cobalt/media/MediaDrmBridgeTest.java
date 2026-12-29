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

import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertNull;
import static org.junit.Assert.assertSame;
import static org.junit.Assert.assertTrue;
import static org.mockito.ArgumentMatchers.any;
import static org.mockito.Mockito.clearInvocations;
import static org.mockito.Mockito.doThrow;
import static org.mockito.Mockito.inOrder;
import static org.mockito.Mockito.mock;
import static org.mockito.Mockito.never;
import static org.mockito.Mockito.times;
import static org.mockito.Mockito.verify;
import static org.mockito.Mockito.verifyNoMoreInteractions;

import android.media.DeniedByServerException;
import android.media.MediaCrypto;
import android.media.MediaDrm;
import android.os.Build;
import java.io.ByteArrayOutputStream;
import java.io.PrintStream;
import java.io.UnsupportedEncodingException;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.util.HashMap;
import java.util.UUID;
import org.junit.Test;
import org.junit.runner.RunWith;
import org.mockito.InOrder;
import org.robolectric.RobolectricTestRunner;
import org.robolectric.annotation.Config;
import org.robolectric.shadows.ShadowLog;
import org.robolectric.util.ReflectionHelpers;

/**
 * Unit tests for {@link MediaDrmBridge}.
 *
 * <p>Verifies {@link MediaDrm} and {@link MediaCrypto} teardown ordering, listener detachment,
 * exception safety during {@code destroy()}/{@code release()}, and post-release {@code
 * getMetricsInBase64()} handling.
 *
 * <p>Lifetime and ownership: Instantiated and owned by the JUnit test runner for the duration of
 * test execution.
 *
 * <p>Threading model: Tests execute sequentially on the Robolectric test runner thread.
 */
@RunWith(RobolectricTestRunner.class)
@Config(manifest = Config.NONE)
public class MediaDrmBridgeTest {
  private static final UUID WIDEVINE_UUID = UUID.fromString("edef8ba9-79d6-4ace-a3c8-27dcd51d21ed");

  private static String captureLogs(Runnable action) throws UnsupportedEncodingException {
    ByteArrayOutputStream logs = new ByteArrayOutputStream();
    PrintStream previousStream = ShadowLog.stream;
    try (PrintStream captureStream =
        new PrintStream(logs, /* autoFlush= */ true, StandardCharsets.UTF_8.name())) {
      ShadowLog.stream = captureStream;
      try {
        action.run();
      } finally {
        ShadowLog.stream = previousStream;
      }
    }
    return logs.toString(StandardCharsets.UTF_8.name());
  }

  private static void registerFakeSession(MediaDrmBridge bridge, byte[] sessionId, String mime) {
    ReflectionHelpers.setField(
        bridge, "mMediaCryptoSession", "crypto-session".getBytes(StandardCharsets.UTF_8));
    HashMap<ByteBuffer, String> sessionIds = ReflectionHelpers.getField(bridge, "mSessionIds");
    sessionIds.put(ByteBuffer.wrap(sessionId), mime);
  }

  @Test
  public void destroyReleasesMediaCryptoOnceAndNullsField() {
    final byte[] cryptoSession = "crypto-session".getBytes(StandardCharsets.UTF_8);
    MediaDrm mockMediaDrm = mock(MediaDrm.class);
    MediaCrypto mockMediaCrypto = mock(MediaCrypto.class);

    MediaDrmBridge bridge =
        new MediaDrmBridge(
            "com.widevine.alpha", WIDEVINE_UUID, /* nativeMediaDrmBridge= */ 1L, mockMediaDrm);
    ReflectionHelpers.setField(bridge, "mMediaCryptoSession", cryptoSession);
    ReflectionHelpers.setField(bridge, "mMediaCrypto", mockMediaCrypto);
    assertSame(mockMediaCrypto, bridge.getMediaCrypto());

    clearInvocations(mockMediaDrm);
    bridge.destroy();

    InOrder inOrder = inOrder(mockMediaDrm, mockMediaCrypto);
    inOrder.verify(mockMediaDrm, times(1)).setOnEventListener(null);
    inOrder
        .verify(mockMediaDrm, times(1))
        .setOnKeyStatusChangeListener((MediaDrm.OnKeyStatusChangeListener) null, null);
    inOrder.verify(mockMediaCrypto, times(1)).release();
    inOrder.verify(mockMediaDrm, times(1)).closeSession(cryptoSession);
    inOrder.verify(mockMediaDrm, times(1)).close();
    assertNull(bridge.getMediaCrypto());

    // A repeated destroy() must be a no-op and never double-release or double-close.
    bridge.destroy();
    verifyNoMoreInteractions(mockMediaCrypto);
    verify(mockMediaDrm, times(1)).close();
  }

  @Test
  public void destroyHandlesNullMediaCrypto() {
    MediaDrm mockMediaDrm = mock(MediaDrm.class);

    MediaDrmBridge bridge =
        new MediaDrmBridge(
            "com.widevine.alpha", WIDEVINE_UUID, /* nativeMediaDrmBridge= */ 1L, mockMediaDrm);
    assertNull(bridge.getMediaCrypto());

    clearInvocations(mockMediaDrm);
    bridge.destroy();

    InOrder inOrder = inOrder(mockMediaDrm);
    inOrder.verify(mockMediaDrm, times(1)).setOnEventListener(null);
    inOrder
        .verify(mockMediaDrm, times(1))
        .setOnKeyStatusChangeListener((MediaDrm.OnKeyStatusChangeListener) null, null);
    inOrder.verify(mockMediaDrm, times(1)).close();
    assertNull(bridge.getMediaCrypto());
  }

  @Test
  public void destroyClosesMediaDrmEvenIfMediaCryptoReleaseThrows() {
    final byte[] cryptoSession = "crypto-session".getBytes(StandardCharsets.UTF_8);
    MediaDrm mockMediaDrm = mock(MediaDrm.class);
    MediaCrypto mockMediaCrypto = mock(MediaCrypto.class);
    doThrow(new IllegalStateException("simulated release failure")).when(mockMediaCrypto).release();

    MediaDrmBridge bridge =
        new MediaDrmBridge(
            "com.widevine.alpha", WIDEVINE_UUID, /* nativeMediaDrmBridge= */ 1L, mockMediaDrm);
    ReflectionHelpers.setField(bridge, "mMediaCryptoSession", cryptoSession);
    ReflectionHelpers.setField(bridge, "mMediaCrypto", mockMediaCrypto);

    // destroy() catches Throwable from mMediaCrypto.release(), and finally still must close
    // mMediaCryptoSession and mMediaDrm.
    clearInvocations(mockMediaDrm);
    bridge.destroy();

    InOrder inOrder = inOrder(mockMediaDrm, mockMediaCrypto);
    inOrder.verify(mockMediaDrm, times(1)).setOnEventListener(null);
    inOrder
        .verify(mockMediaDrm, times(1))
        .setOnKeyStatusChangeListener((MediaDrm.OnKeyStatusChangeListener) null, null);
    inOrder.verify(mockMediaCrypto, times(1)).release();
    inOrder.verify(mockMediaDrm, times(1)).closeSession(cryptoSession);
    inOrder.verify(mockMediaDrm, times(1)).close();
    assertNull(bridge.getMediaCrypto());

    // A repeated destroy() must be a no-op (no double-release or double-close).
    bridge.destroy();
    verifyNoMoreInteractions(mockMediaCrypto);
    verify(mockMediaDrm, times(1)).close();
  }

  @Test
  public void destroyReleasesMediaCryptoEvenIfMediaDrmCloseThrows() {
    MediaDrm mockMediaDrm = mock(MediaDrm.class);
    MediaCrypto mockMediaCrypto = mock(MediaCrypto.class);
    doThrow(new IllegalStateException("simulated close failure")).when(mockMediaDrm).close();

    MediaDrmBridge bridge =
        new MediaDrmBridge(
            "com.widevine.alpha", WIDEVINE_UUID, /* nativeMediaDrmBridge= */ 1L, mockMediaDrm);
    ReflectionHelpers.setField(bridge, "mMediaCrypto", mockMediaCrypto);

    // destroy() catches Throwable from mMediaDrm.close(); mMediaCrypto is already released
    // beforehand and mMediaDrm is nulled before close() so a repeated destroy() is a no-op.
    bridge.destroy();

    verify(mockMediaCrypto, times(1)).release();
    verify(mockMediaDrm, times(1)).close();
    assertNull(bridge.getMediaCrypto());

    // A repeated destroy() must be a no-op (no double-close or double-release).
    bridge.destroy();
    verifyNoMoreInteractions(mockMediaCrypto);
    verify(mockMediaDrm, times(1)).close();
  }

  @Test
  public void getMetricsInBase64AfterReleaseReturnsNull() throws Exception {
    assertTrue("Test requires API >= 28", Build.VERSION.SDK_INT >= 28);
    final byte[] sessionId = "session-metrics".getBytes(StandardCharsets.UTF_8);

    // Path 1: updateSession() failure invokes release() while the bridge is still live,
    // clearing mMediaDrm, mMediaCryptoSession, and mMediaCrypto.
    MediaDrm mockMediaDrm = mock(MediaDrm.class);
    MediaCrypto mockMediaCrypto = mock(MediaCrypto.class);
    doThrow(new DeniedByServerException("denied"))
        .when(mockMediaDrm)
        .provideKeyResponse(any(), any());

    MediaDrmBridge bridge =
        new MediaDrmBridge(
            "com.widevine.alpha", WIDEVINE_UUID, /* nativeMediaDrmBridge= */ 1L, mockMediaDrm);
    ReflectionHelpers.setField(bridge, "mMediaCrypto", mockMediaCrypto);
    registerFakeSession(bridge, sessionId, "video/mp4");

    String updateLogs =
        captureLogs(() -> bridge.updateSession(/* ticket= */ 1, sessionId, new byte[] {1, 2, 3}));
    assertTrue(
        "Expected ShadowLog.stream to capture error log from updateSession(): " + updateLogs,
        updateLogs.contains(Log.TAG));
    verify(mockMediaDrm, times(1)).close();
    verify(mockMediaCrypto, times(1)).release();
    assertNull(bridge.getMediaCrypto());

    clearInvocations(mockMediaDrm);
    String releaseMetricsLogs = captureLogs(() -> assertNull(bridge.getMetricsInBase64()));
    assertFalse(
        "getMetricsInBase64() after release() should short-circuit without logging errors: "
            + releaseMetricsLogs,
        releaseMetricsLogs.contains(Log.TAG));
    verify(mockMediaDrm, never()).openSession();
    verify(mockMediaDrm, never()).getPropertyByteArray(any());

    // Path 2: destroy() calls release() and nulls mMediaDrm and mMediaCrypto.
    MediaDrm mockMediaDrm2 = mock(MediaDrm.class);
    MediaCrypto mockMediaCrypto2 = mock(MediaCrypto.class);
    MediaDrmBridge destroyedBridge =
        new MediaDrmBridge(
            "com.widevine.alpha", WIDEVINE_UUID, /* nativeMediaDrmBridge= */ 2L, mockMediaDrm2);
    ReflectionHelpers.setField(destroyedBridge, "mMediaCrypto", mockMediaCrypto2);
    destroyedBridge.destroy();

    clearInvocations(mockMediaDrm2);
    String destroyMetricsLogs = captureLogs(() -> assertNull(destroyedBridge.getMetricsInBase64()));
    assertFalse(
        "getMetricsInBase64() after destroy() should short-circuit without logging errors: "
            + destroyMetricsLogs,
        destroyMetricsLogs.contains(Log.TAG));
    verify(mockMediaDrm2, never()).openSession();
    verify(mockMediaDrm2, never()).getPropertyByteArray(any());
  }
}
