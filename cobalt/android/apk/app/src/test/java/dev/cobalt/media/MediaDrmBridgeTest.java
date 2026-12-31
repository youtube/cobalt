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
import static org.junit.Assert.assertSame;
import static org.junit.Assert.assertTrue;
import static org.mockito.ArgumentMatchers.any;
import static org.mockito.ArgumentMatchers.anyInt;
import static org.mockito.ArgumentMatchers.anyLong;
import static org.mockito.ArgumentMatchers.eq;
import static org.mockito.ArgumentMatchers.isNull;
import static org.mockito.Mockito.clearInvocations;
import static org.mockito.Mockito.doAnswer;
import static org.mockito.Mockito.doThrow;
import static org.mockito.Mockito.inOrder;
import static org.mockito.Mockito.mock;
import static org.mockito.Mockito.never;
import static org.mockito.Mockito.times;
import static org.mockito.Mockito.verify;
import static org.mockito.Mockito.verifyNoMoreInteractions;
import static org.mockito.Mockito.when;

import android.media.DeniedByServerException;
import android.media.MediaCrypto;
import android.media.MediaDrm;
import android.os.Build;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.util.Collections;
import java.util.HashMap;
import java.util.UUID;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.concurrent.atomic.AtomicLong;
import java.util.concurrent.atomic.AtomicReference;
import org.junit.After;
import org.junit.Test;
import org.junit.runner.RunWith;
import org.mockito.ArgumentCaptor;
import org.mockito.InOrder;
import org.robolectric.RobolectricTestRunner;
import org.robolectric.annotation.Config;
import org.robolectric.shadows.ShadowLog;
import org.robolectric.util.ReflectionHelpers;
import org.robolectric.util.ReflectionHelpers.ClassParameter;

/**
 * Unit tests for {@link MediaDrmBridge}.
 *
 * <p>Verifies {@link MediaDrm} and {@link MediaCrypto} teardown ordering, listener detachment,
 * exception safety during {@code destroy()}/{@code release()}, post-release {@code
 * getMetricsInBase64()} handling, and synchronization between {@code destroy()} and asynchronous
 * {@link MediaDrm} callbacks.
 *
 * <p>Lifetime and ownership: Instantiated and owned by the JUnit test runner for the duration of
 * test execution.
 *
 * <p>Threading model: Tests run sequentially on the Robolectric test runner thread; concurrency
 * tests spawn joined worker threads to exercise blocking against the native bridge lock monitor.
 */
@RunWith(RobolectricTestRunner.class)
@Config(manifest = Config.NONE)
public class MediaDrmBridgeTest {
  private static final UUID WIDEVINE_UUID = UUID.fromString("edef8ba9-79d6-4ace-a3c8-27dcd51d21ed");

  @After
  public void tearDown() {
    MediaDrmBridgeJni.setInstanceForTesting(null);
  }

  private static MediaDrm.KeyStatus createKeyStatus(byte[] keyId, int statusCode) {
    return ReflectionHelpers.callConstructor(
        MediaDrm.KeyStatus.class,
        ClassParameter.from(byte[].class, keyId),
        ClassParameter.from(int.class, statusCode));
  }

  private static MediaDrm.KeyRequest createKeyRequest(byte[] data, int requestType) {
    MediaDrm.KeyRequest request = ReflectionHelpers.callConstructor(MediaDrm.KeyRequest.class);
    ReflectionHelpers.setField(request, "mData", data);
    ReflectionHelpers.setField(request, "mDefaultUrl", "");
    ReflectionHelpers.setField(request, "mRequestType", requestType);
    return request;
  }

  private static void awaitThreadBlockedOnMonitor(
      Thread thread, CountDownLatch finished, long timeoutMs) throws InterruptedException {
    long deadlineNanos = System.nanoTime() + TimeUnit.MILLISECONDS.toNanos(timeoutMs);
    while (true) {
      Thread.State state = thread.getState();
      if (finished.getCount() == 0 || state == Thread.State.TERMINATED) {
        throw new AssertionError(
            "Expected "
                + thread.getName()
                + " to block on monitor, but state="
                + state
                + " finishedCount="
                + finished.getCount());
      }
      if (state == Thread.State.BLOCKED) {
        assertTrue(
            thread.getName() + " finished while expected blocked on monitor",
            finished.getCount() > 0);
        return;
      }
      if (deadlineNanos - System.nanoTime() <= 0) {
        throw new AssertionError(
            "Timed out after "
                + timeoutMs
                + " ms waiting for "
                + thread.getName()
                + " to enter BLOCKED state (last state="
                + state
                + ", finishedCount="
                + finished.getCount()
                + ")");
      }
      Thread.sleep(5);
    }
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

    bridge.updateSession(/* ticket= */ 1, sessionId, new byte[] {1, 2, 3});
    verify(mockMediaDrm, times(1)).close();
    verify(mockMediaCrypto, times(1)).release();
    assertNull(bridge.getMediaCrypto());

    clearInvocations(mockMediaDrm);
    ShadowLog.clear();
    assertNull(bridge.getMetricsInBase64());
    assertTrue(
        "getMetricsInBase64() after release() should short-circuit without logging errors: "
            + ShadowLog.getLogsForTag(Log.TAG),
        ShadowLog.getLogsForTag(Log.TAG).isEmpty());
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
    ShadowLog.clear();
    assertNull(destroyedBridge.getMetricsInBase64());
    assertTrue(
        "getMetricsInBase64() after destroy() should short-circuit without logging errors: "
            + ShadowLog.getLogsForTag(Log.TAG),
        ShadowLog.getLogsForTag(Log.TAG).isEmpty());
    verify(mockMediaDrm2, never()).openSession();
    verify(mockMediaDrm2, never()).getPropertyByteArray(any());
  }

  @Test
  public void lateOnKeyStatusChangeAfterDestroyDoesNotCallNative() {
    final long nativePtr = 0x1234L;
    final byte[] sessionId = "session-1".getBytes(StandardCharsets.UTF_8);

    MediaDrmBridge.Natives mockNatives = mock(MediaDrmBridge.Natives.class);
    MediaDrmBridgeJni.setInstanceForTesting(mockNatives);
    MediaDrm mockMediaDrm = mock(MediaDrm.class);
    MediaDrm.KeyStatus keyStatus =
        createKeyStatus(new byte[] {1, 2, 3, 4}, MediaDrm.KeyStatus.STATUS_USABLE);

    MediaDrmBridge bridge =
        new MediaDrmBridge("com.widevine.alpha", WIDEVINE_UUID, nativePtr, mockMediaDrm);

    ArgumentCaptor<MediaDrm.OnKeyStatusChangeListener> listenerCaptor =
        ArgumentCaptor.forClass(MediaDrm.OnKeyStatusChangeListener.class);
    verify(mockMediaDrm).setOnKeyStatusChangeListener(listenerCaptor.capture(), isNull());
    MediaDrm.OnKeyStatusChangeListener listener = listenerCaptor.getValue();

    // Sanity check: while the native bridge is live, callbacks forward to JNI with nativePtr.
    listener.onKeyStatusChange(mockMediaDrm, sessionId, Collections.singletonList(keyStatus), true);
    verify(mockNatives, times(1)).onKeyStatusChange(eq(nativePtr), eq(sessionId), any());

    clearInvocations(mockNatives);

    // After destroy(), mNativeMediaDrmBridge is reset to 0; a late callback must not invoke JNI.
    bridge.destroy();
    listener.onKeyStatusChange(
        mockMediaDrm, sessionId, Collections.singletonList(keyStatus), false);
    verify(mockNatives, never()).onKeyStatusChange(anyLong(), any(), any());
  }

  @Test
  public void lateOnEventKeyRequiredAfterDestroyDoesNotCallNative() throws Exception {
    final long nativePtr = 0x2345L;
    final byte[] sessionId = "session-evt".getBytes(StandardCharsets.UTF_8);
    final byte[] initData = "init".getBytes(StandardCharsets.UTF_8);
    final byte[] payload = "license-req".getBytes(StandardCharsets.UTF_8);

    MediaDrmBridge.Natives mockNatives = mock(MediaDrmBridge.Natives.class);
    MediaDrmBridgeJni.setInstanceForTesting(mockNatives);
    MediaDrm mockMediaDrm = mock(MediaDrm.class);
    MediaDrm.KeyRequest keyRequest =
        createKeyRequest(payload, MediaDrm.KeyRequest.REQUEST_TYPE_RENEWAL);
    when(mockMediaDrm.getKeyRequest(any(), any(), any(), anyInt(), any())).thenReturn(keyRequest);

    MediaDrmBridge bridge =
        new MediaDrmBridge("com.widevine.alpha", WIDEVINE_UUID, nativePtr, mockMediaDrm);
    registerFakeSession(bridge, sessionId, "video/mp4");

    ArgumentCaptor<MediaDrm.OnEventListener> listenerCaptor =
        ArgumentCaptor.forClass(MediaDrm.OnEventListener.class);
    verify(mockMediaDrm).setOnEventListener(listenerCaptor.capture());
    MediaDrm.OnEventListener listener = listenerCaptor.getValue();

    // Sanity check: while the native bridge is live, EVENT_KEY_REQUIRED calls onSessionMessage.
    listener.onEvent(mockMediaDrm, sessionId, MediaDrm.EVENT_KEY_REQUIRED, 0, initData);
    verify(mockNatives, times(1))
        .onSessionMessage(
            eq(nativePtr),
            eq(Integer.MIN_VALUE),
            eq(sessionId),
            eq(MediaDrm.KeyRequest.REQUEST_TYPE_RENEWAL),
            eq(payload));

    clearInvocations(mockNatives, mockMediaDrm);

    bridge.destroy();
    // Restore mMediaDrm and the session map to simulate the window after destroy()
    // zeroes mNativeMediaDrmBridge under mNativeBridgeLock but before release() completes.
    // Even if getKeyRequest() returns a request, onSessionMessage() must drop it under
    // mNativeBridgeLock without calling JNI.
    ReflectionHelpers.setField(bridge, "mMediaDrm", mockMediaDrm);
    registerFakeSession(bridge, sessionId, "video/mp4");
    listener.onEvent(mockMediaDrm, sessionId, MediaDrm.EVENT_KEY_REQUIRED, 0, initData);
    verify(mockMediaDrm, times(1)).getKeyRequest(any(), any(), any(), anyInt(), any());
    verify(mockNatives, never()).onSessionMessage(anyLong(), anyInt(), any(), anyInt(), any());
  }

  @Test
  public void destroyWaitsForInFlightOnKeyStatusChange() throws Exception {
    final long nativePtr = 0x4567L;
    final byte[] sessionId = "session-ksc".getBytes(StandardCharsets.UTF_8);
    final MediaDrm.KeyStatus keyStatus =
        createKeyStatus(new byte[] {1, 2, 3, 4}, MediaDrm.KeyStatus.STATUS_USABLE);

    final CountDownLatch enteredNative = new CountDownLatch(1);
    final CountDownLatch allowNativeReturn = new CountDownLatch(1);
    final AtomicInteger callCount = new AtomicInteger(0);
    final AtomicLong observedPtr = new AtomicLong(-1L);
    final AtomicReference<Throwable> threadError = new AtomicReference<>();

    MediaDrmBridgeJni.setInstanceForTesting(
        new MediaDrmBridge.Natives() {
          @Override
          public void onSessionMessage(
              long nativeMediaDrmBridge, int ticket, byte[] sid, int requestType, byte[] message) {}

          @Override
          public void onKeyStatusChange(
              long nativeMediaDrmBridge, byte[] sid, MediaDrmBridge.KeyStatus[] keyInformation) {
            callCount.incrementAndGet();
            observedPtr.set(nativeMediaDrmBridge);
            enteredNative.countDown();
            try {
              if (!allowNativeReturn.await(5, TimeUnit.SECONDS)) {
                threadError.compareAndSet(null, new AssertionError("allowNativeReturn timed out"));
              }
            } catch (InterruptedException e) {
              Thread.currentThread().interrupt();
              threadError.compareAndSet(null, e);
            }
          }
        });

    MediaDrm mockMediaDrm = mock(MediaDrm.class);
    MediaDrmBridge bridge =
        new MediaDrmBridge("com.widevine.alpha", WIDEVINE_UUID, nativePtr, mockMediaDrm);
    ArgumentCaptor<MediaDrm.OnKeyStatusChangeListener> listenerCaptor =
        ArgumentCaptor.forClass(MediaDrm.OnKeyStatusChangeListener.class);
    verify(mockMediaDrm).setOnKeyStatusChangeListener(listenerCaptor.capture(), isNull());
    MediaDrm.OnKeyStatusChangeListener listener = listenerCaptor.getValue();

    CountDownLatch destroyStarted = new CountDownLatch(1);
    CountDownLatch destroyFinished = new CountDownLatch(1);
    Thread callbackThread =
        new Thread(
            () -> {
              try {
                listener.onKeyStatusChange(
                    mockMediaDrm, sessionId, Collections.singletonList(keyStatus), true);
              } catch (Throwable t) {
                threadError.compareAndSet(null, t);
              }
            },
            "ksc-callback");
    Thread destroyThread =
        new Thread(
            () -> {
              try {
                destroyStarted.countDown();
                bridge.destroy();
              } catch (Throwable t) {
                threadError.compareAndSet(null, t);
              } finally {
                destroyFinished.countDown();
              }
            },
            "ksc-destroy");

    try {
      callbackThread.start();
      assertTrue(
          "onKeyStatusChange callback did not enter JNI in time",
          enteredNative.await(5, TimeUnit.SECONDS));

      destroyThread.start();
      assertTrue(destroyStarted.await(5, TimeUnit.SECONDS));
      awaitThreadBlockedOnMonitor(destroyThread, destroyFinished, 5000);

      allowNativeReturn.countDown();
      assertTrue(
          "destroy() did not finish promptly after callback returned",
          destroyFinished.await(5, TimeUnit.SECONDS));
      callbackThread.join(5000);
      assertFalse("callbackThread still alive", callbackThread.isAlive());
    } finally {
      allowNativeReturn.countDown();
      callbackThread.join(5000);
      destroyThread.join(5000);
    }

    assertNull("Unexpected background exception: " + threadError.get(), threadError.get());
    assertEquals(nativePtr, observedPtr.get());
    assertEquals(1, callCount.get());

    // Any subsequent callback after destroy() returns must never invoke JNI.
    listener.onKeyStatusChange(
        mockMediaDrm, sessionId, Collections.singletonList(keyStatus), false);
    assertEquals(1, callCount.get());
  }

  @Test
  public void destroyWaitsForInFlightOnSessionMessage() throws Exception {
    final long nativePtr = 0x5678L;
    final byte[] sessionId = "session-msg".getBytes(StandardCharsets.UTF_8);
    final byte[] initData = "init".getBytes(StandardCharsets.UTF_8);
    final MediaDrm.KeyRequest keyRequest =
        createKeyRequest(
            "renewal-payload".getBytes(StandardCharsets.UTF_8),
            MediaDrm.KeyRequest.REQUEST_TYPE_RENEWAL);

    final CountDownLatch enteredNative = new CountDownLatch(1);
    final CountDownLatch allowNativeReturn = new CountDownLatch(1);
    final AtomicInteger callCount = new AtomicInteger(0);
    final AtomicLong observedPtr = new AtomicLong(-1L);
    final AtomicReference<Throwable> threadError = new AtomicReference<>();

    MediaDrmBridgeJni.setInstanceForTesting(
        new MediaDrmBridge.Natives() {
          @Override
          public void onSessionMessage(
              long nativeMediaDrmBridge, int ticket, byte[] sid, int requestType, byte[] message) {
            callCount.incrementAndGet();
            observedPtr.set(nativeMediaDrmBridge);
            enteredNative.countDown();
            try {
              if (!allowNativeReturn.await(5, TimeUnit.SECONDS)) {
                threadError.compareAndSet(null, new AssertionError("allowNativeReturn timed out"));
              }
            } catch (InterruptedException e) {
              Thread.currentThread().interrupt();
              threadError.compareAndSet(null, e);
            }
          }

          @Override
          public void onKeyStatusChange(
              long nativeMediaDrmBridge, byte[] sid, MediaDrmBridge.KeyStatus[] keyInformation) {}
        });

    MediaDrm mockMediaDrm = mock(MediaDrm.class);
    when(mockMediaDrm.getKeyRequest(any(), any(), any(), anyInt(), any())).thenReturn(keyRequest);
    MediaDrmBridge bridge =
        new MediaDrmBridge("com.widevine.alpha", WIDEVINE_UUID, nativePtr, mockMediaDrm);
    registerFakeSession(bridge, sessionId, "video/mp4");

    ArgumentCaptor<MediaDrm.OnEventListener> listenerCaptor =
        ArgumentCaptor.forClass(MediaDrm.OnEventListener.class);
    verify(mockMediaDrm).setOnEventListener(listenerCaptor.capture());
    MediaDrm.OnEventListener listener = listenerCaptor.getValue();

    CountDownLatch destroyStarted = new CountDownLatch(1);
    CountDownLatch destroyFinished = new CountDownLatch(1);
    Thread callbackThread =
        new Thread(
            () -> {
              try {
                listener.onEvent(mockMediaDrm, sessionId, MediaDrm.EVENT_KEY_REQUIRED, 0, initData);
              } catch (Throwable t) {
                threadError.compareAndSet(null, t);
              }
            },
            "evt-callback");
    Thread destroyThread =
        new Thread(
            () -> {
              try {
                destroyStarted.countDown();
                bridge.destroy();
              } catch (Throwable t) {
                threadError.compareAndSet(null, t);
              } finally {
                destroyFinished.countDown();
              }
            },
            "evt-destroy");

    try {
      callbackThread.start();
      assertTrue(
          "onSessionMessage callback did not enter JNI in time",
          enteredNative.await(5, TimeUnit.SECONDS));

      destroyThread.start();
      assertTrue(destroyStarted.await(5, TimeUnit.SECONDS));
      awaitThreadBlockedOnMonitor(destroyThread, destroyFinished, 5000);

      allowNativeReturn.countDown();
      assertTrue(
          "destroy() did not finish promptly after callback returned",
          destroyFinished.await(5, TimeUnit.SECONDS));
      callbackThread.join(5000);
      assertFalse("callbackThread still alive", callbackThread.isAlive());
    } finally {
      allowNativeReturn.countDown();
      callbackThread.join(5000);
      destroyThread.join(5000);
    }

    assertNull("Unexpected background exception: " + threadError.get(), threadError.get());
    assertEquals(nativePtr, observedPtr.get());
    assertEquals(1, callCount.get());

    // Any subsequent event after destroy() returns must never invoke JNI.
    // Restore mMediaDrm and the session map so handleKeyRequiredEvent() invokes getKeyRequest()
    // and reaches onSessionMessage(), exercising the post-destroy() guard rather than aborting
    // on mMediaDrm == null.
    ReflectionHelpers.setField(bridge, "mMediaDrm", mockMediaDrm);
    registerFakeSession(bridge, sessionId, "video/mp4");
    listener.onEvent(mockMediaDrm, sessionId, MediaDrm.EVENT_KEY_REQUIRED, 0, initData);
    verify(mockMediaDrm, times(2)).getKeyRequest(any(), any(), any(), anyInt(), any());
    assertEquals(1, callCount.get());
  }

  @Test
  public void destroyDoesNotHoldNativeBridgeLockDuringClose() throws Exception {
    final byte[] sessionId = "session-close".getBytes(StandardCharsets.UTF_8);
    final MediaDrm.KeyStatus keyStatus =
        createKeyStatus(new byte[] {1, 2, 3, 4}, MediaDrm.KeyStatus.STATUS_USABLE);

    final CountDownLatch enteredClose = new CountDownLatch(1);
    final CountDownLatch allowCloseReturn = new CountDownLatch(1);
    final AtomicInteger nativeCalls = new AtomicInteger(0);
    final AtomicReference<Throwable> threadError = new AtomicReference<>();

    MediaDrmBridgeJni.setInstanceForTesting(
        new MediaDrmBridge.Natives() {
          @Override
          public void onSessionMessage(
              long nativeMediaDrmBridge, int ticket, byte[] sid, int requestType, byte[] message) {
            nativeCalls.incrementAndGet();
          }

          @Override
          public void onKeyStatusChange(
              long nativeMediaDrmBridge, byte[] sid, MediaDrmBridge.KeyStatus[] keyInformation) {
            nativeCalls.incrementAndGet();
          }
        });

    MediaDrm mockMediaDrm = mock(MediaDrm.class);
    doAnswer(
            invocation -> {
              enteredClose.countDown();
              if (!allowCloseReturn.await(10, TimeUnit.SECONDS)) {
                threadError.compareAndSet(null, new AssertionError("allowCloseReturn timed out"));
              }
              return null;
            })
        .when(mockMediaDrm)
        .close();

    MediaDrmBridge bridge =
        new MediaDrmBridge("com.widevine.alpha", WIDEVINE_UUID, 0x9999L, mockMediaDrm);
    ArgumentCaptor<MediaDrm.OnKeyStatusChangeListener> listenerCaptor =
        ArgumentCaptor.forClass(MediaDrm.OnKeyStatusChangeListener.class);
    verify(mockMediaDrm).setOnKeyStatusChangeListener(listenerCaptor.capture(), isNull());
    MediaDrm.OnKeyStatusChangeListener listener = listenerCaptor.getValue();

    Thread destroyThread =
        new Thread(
            () -> {
              try {
                bridge.destroy();
              } catch (Throwable t) {
                threadError.compareAndSet(null, t);
              }
            },
            "close-destroy");
    CountDownLatch lateCbFinished = new CountDownLatch(1);
    Thread lateCbThread =
        new Thread(
            () -> {
              try {
                listener.onKeyStatusChange(
                    mockMediaDrm, sessionId, Collections.singletonList(keyStatus), false);
              } catch (Throwable t) {
                threadError.compareAndSet(null, t);
              } finally {
                lateCbFinished.countDown();
              }
            },
            "close-late-cb");

    try {
      destroyThread.start();
      assertTrue(
          "destroy() did not enter MediaDrm.close() in time",
          enteredClose.await(5, TimeUnit.SECONDS));

      // While destroy() is parked inside mMediaDrm.close(), mNativeBridgeLock must NOT be held,
      // so an incoming callback must return immediately without blocking and without invoking JNI.
      lateCbThread.start();
      assertTrue(
          "onKeyStatusChange blocked while destroy() was inside MediaDrm.close()",
          lateCbFinished.await(5, TimeUnit.SECONDS));
      assertEquals(0, nativeCalls.get());
    } finally {
      allowCloseReturn.countDown();
      destroyThread.join(5000);
      lateCbThread.join(5000);
    }

    assertNull("Unexpected background exception: " + threadError.get(), threadError.get());
  }
}
