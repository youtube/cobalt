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

package dev.cobalt.coat;

import static com.google.common.truth.Truth.assertThat;
import static org.mockito.ArgumentMatchers.any;
import static org.mockito.Mockito.mock;
import static org.mockito.Mockito.never;
import static org.mockito.Mockito.times;
import static org.mockito.Mockito.verify;
import static org.mockito.Mockito.when;

import android.content.Context;
import android.os.Looper;
import android.os.Parcel;
import android.support.v4.media.session.MediaSessionCompat;
import java.time.Duration;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.concurrent.atomic.AtomicReference;
import org.junit.Before;
import org.junit.Test;
import org.junit.runner.RunWith;
import org.robolectric.RobolectricTestRunner;
import org.robolectric.RuntimeEnvironment;
import org.robolectric.annotation.Config;
import org.robolectric.shadows.ShadowLooper;

/**
 * Unit tests for {@link CobaltMediaSession} lifecycle callback threading and Android MediaSession
 * deactivation.
 *
 * <p>Lifetime: Instantiated per test method by RobolectricTestRunner.
 *
 * <p>Threading: Affine to the Robolectric main thread except where tests explicitly spawn a
 * background platform service thread.
 */
@RunWith(RobolectricTestRunner.class)
@Config(manifest = Config.NONE)
public class CobaltMediaSessionTest {
  private static final long DEACTIVATION_DELAY_MS = 3000L;

  private Context mContext;
  private ArtworkDownloader mMockDownloader;
  private MediaSessionCompat mMockMediaSession;
  private MediaSessionCompat.Token mTestToken;

  @Before
  public void setUp() {
    mContext = RuntimeEnvironment.getApplication();
    mMockDownloader = mock(ArtworkDownloader.class);
    mMockMediaSession = mock(MediaSessionCompat.class);
    Parcel parcel = Parcel.obtain();
    parcel.writeParcelable(null, 0);
    parcel.setDataPosition(0);
    mTestToken = MediaSessionCompat.Token.CREATOR.createFromParcel(parcel);
    parcel.recycle();
    when(mMockMediaSession.getSessionToken()).thenReturn(mTestToken);
  }

  private CobaltMediaSession createMediaSession(boolean platformServicesOffUiThreadEnabled) {
    return createMediaSession(platformServicesOffUiThreadEnabled, DEACTIVATION_DELAY_MS);
  }

  private CobaltMediaSession createMediaSession(
      boolean platformServicesOffUiThreadEnabled, long deactivationDelayMs) {
    CobaltMediaSession session =
        new CobaltMediaSession(mContext, mMockDownloader) {
          @Override
          protected boolean isPlatformServicesOffUiThreadEnabled() {
            return platformServicesOffUiThreadEnabled;
          }

          @Override
          protected long getDeactivationDelayMs() {
            return deactivationDelayMs;
          }
        };
    session.setMediaSessionForTesting(mMockMediaSession);
    return session;
  }

  /** Returns a session whose web MediaSession is controllable, e.g. while an ad is playing. */
  private CobaltMediaSession createControllableMediaSession(long deactivationDelayMs) {
    CobaltMediaSession session =
        createMediaSession(/* platformServicesOffUiThreadEnabled= */ false, deactivationDelayMs);
    session.onMediaSessionStateChanged(/* isControllable= */ true, /* isPaused= */ false);
    return session;
  }

  private static void advanceMainLooperBy(long millis) {
    ShadowLooper.shadowMainLooper().idleFor(Duration.ofMillis(millis));
  }

  @Test
  public void uncontrollable_deactivatesMediaSessionAfterDelay() {
    CobaltMediaSession session = createControllableMediaSession(DEACTIVATION_DELAY_MS);
    AtomicReference<Boolean> lastIsActive = new AtomicReference<>();
    session.setLifecycleCallback((isActive, token) -> lastIsActive.set(isActive));

    // The ad reaches the end of stream, so the web MediaSession stops being controllable.
    session.onMediaSessionStateChanged(/* isControllable= */ false, /* isPaused= */ true);
    advanceMainLooperBy(DEACTIVATION_DELAY_MS - 1);

    verify(mMockMediaSession, never()).setActive(false);
    verify(mMockMediaSession, never()).release();
    assertThat(lastIsActive.get()).isTrue();

    advanceMainLooperBy(1);

    verify(mMockMediaSession).setActive(false);
    verify(mMockMediaSession).release();
    assertThat(lastIsActive.get()).isFalse();
  }

  @Test
  public void controllableAgainWithinDelay_keepsMediaSessionActive() {
    CobaltMediaSession session = createControllableMediaSession(DEACTIVATION_DELAY_MS);
    AtomicInteger inactiveNotifications = new AtomicInteger();
    session.setLifecycleCallback(
        (isActive, token) -> {
          if (!isActive) {
            inactiveNotifications.incrementAndGet();
          }
        });

    // The ad ends, and the next ad starts playing before the delay expires.
    session.onMediaSessionStateChanged(/* isControllable= */ false, /* isPaused= */ true);
    advanceMainLooperBy(DEACTIVATION_DELAY_MS / 2);
    session.onMediaSessionStateChanged(/* isControllable= */ true, /* isPaused= */ false);
    advanceMainLooperBy(DEACTIVATION_DELAY_MS * 2);

    verify(mMockMediaSession, never()).setActive(false);
    verify(mMockMediaSession, never()).release();
    assertThat(inactiveNotifications.get()).isEqualTo(0);
    // The same Android MediaSession is updated for both playbacks.
    verify(mMockMediaSession, times(2)).setPlaybackState(any());
  }

  @Test
  public void repeatedUncontrollable_doesNotPostponeDeactivation() {
    CobaltMediaSession session = createControllableMediaSession(DEACTIVATION_DELAY_MS);

    session.onMediaSessionStateChanged(/* isControllable= */ false, /* isPaused= */ false);
    advanceMainLooperBy(DEACTIVATION_DELAY_MS - 1);
    session.onMediaSessionStateChanged(/* isControllable= */ false, /* isPaused= */ true);
    advanceMainLooperBy(1);

    verify(mMockMediaSession).release();
  }

  @Test
  public void uncontrollableWithZeroDelay_deactivatesMediaSessionImmediately() {
    CobaltMediaSession session = createControllableMediaSession(/* deactivationDelayMs= */ 0L);

    session.onMediaSessionStateChanged(/* isControllable= */ false, /* isPaused= */ true);

    verify(mMockMediaSession).setActive(false);
    verify(mMockMediaSession).release();
  }

  @Test
  public void onActivityStop_withPendingDeactivation_deactivatesImmediately() {
    CobaltMediaSession session = createControllableMediaSession(DEACTIVATION_DELAY_MS);
    session.onMediaSessionStateChanged(/* isControllable= */ false, /* isPaused= */ true);

    session.onActivityStop();

    verify(mMockMediaSession).setActive(false);
    verify(mMockMediaSession).release();
    // The pending deactivation is canceled.
    assertThat(ShadowLooper.shadowMainLooper().getNextScheduledTaskTime()).isEqualTo(Duration.ZERO);
  }

  @Test
  public void setLifecycleCallback_onMainThread_invokesImmediatelyWhenActive() {
    CobaltMediaSession cobaltMediaSession =
        createMediaSession(/* platformServicesOffUiThreadEnabled= */ true);
    AtomicBoolean invoked = new AtomicBoolean(false);
    AtomicReference<Looper> callbackLooper = new AtomicReference<>();
    AtomicReference<MediaSessionCompat.Token> receivedToken = new AtomicReference<>();

    cobaltMediaSession.setLifecycleCallback(
        (isActive, token) -> {
          invoked.set(isActive);
          callbackLooper.set(Looper.myLooper());
          receivedToken.set(token);
        });

    assertThat(invoked.get()).isTrue();
    assertThat(callbackLooper.get()).isEqualTo(Looper.getMainLooper());
    assertThat(receivedToken.get()).isSameInstanceAs(mTestToken);
  }

  @Test
  public void setLifecycleCallback_fromBackgroundThreadWithFlagEnabled_marshalsToMainLooper()
      throws Exception {
    CobaltMediaSession cobaltMediaSession =
        createMediaSession(/* platformServicesOffUiThreadEnabled= */ true);
    ShadowLooper.pauseMainLooper();
    AtomicBoolean invoked = new AtomicBoolean(false);
    AtomicReference<Looper> callbackLooper = new AtomicReference<>();
    AtomicReference<MediaSessionCompat.Token> receivedToken = new AtomicReference<>();

    Thread serviceThread =
        new Thread(
            () ->
                cobaltMediaSession.setLifecycleCallback(
                    (isActive, token) -> {
                      invoked.set(isActive);
                      callbackLooper.set(Looper.myLooper());
                      receivedToken.set(token);
                    }),
            "CobaltPlatformService");
    serviceThread.start();
    serviceThread.join();

    // Must not execute synchronously on the background thread while main looper is paused.
    assertThat(invoked.get()).isFalse();

    ShadowLooper.idleMainLooper();

    assertThat(invoked.get()).isTrue();
    assertThat(callbackLooper.get()).isEqualTo(Looper.getMainLooper());
    assertThat(receivedToken.get()).isSameInstanceAs(mTestToken);
  }

  @Test
  public void setLifecycleCallback_fromBackgroundThreadWithFlagDisabled_invokesImmediately()
      throws Exception {
    CobaltMediaSession cobaltMediaSession =
        createMediaSession(/* platformServicesOffUiThreadEnabled= */ false);
    ShadowLooper.pauseMainLooper();
    AtomicBoolean invoked = new AtomicBoolean(false);
    AtomicReference<Thread> callbackThread = new AtomicReference<>();
    AtomicReference<MediaSessionCompat.Token> receivedToken = new AtomicReference<>();

    Thread serviceThread =
        new Thread(
            () ->
                cobaltMediaSession.setLifecycleCallback(
                    (isActive, token) -> {
                      invoked.set(isActive);
                      callbackThread.set(Thread.currentThread());
                      receivedToken.set(token);
                    }),
            "CobaltPlatformService");
    serviceThread.start();
    serviceThread.join();

    // With CobaltPlatformServicesOffUiThread disabled, no post to main handler occurs.
    assertThat(invoked.get()).isTrue();
    assertThat(callbackThread.get()).isSameInstanceAs(serviceThread);
    assertThat(receivedToken.get()).isSameInstanceAs(mTestToken);
  }

  private static void runOnBackgroundThread(Runnable runnable) throws Exception {
    Thread serviceThread = new Thread(runnable, "CobaltPlatformService");
    serviceThread.start();
    serviceThread.join();
  }

  @Test
  public void setLifecycleCallback_backgroundSetThenMainThreadClear_staleUpdateIsDropped()
      throws Exception {
    CobaltMediaSession cobaltMediaSession =
        createMediaSession(/* platformServicesOffUiThreadEnabled= */ true);
    ShadowLooper.pauseMainLooper();
    AtomicInteger staleInvocations = new AtomicInteger();
    CobaltMediaSession.LifecycleCallback staleCallback =
        (isActive, token) -> staleInvocations.incrementAndGet();

    // Background set is posted to the (paused) main looper...
    runOnBackgroundThread(() -> cobaltMediaSession.setLifecycleCallback(staleCallback));
    // ...then a newer main-thread clear is applied inline before the post runs.
    cobaltMediaSession.setLifecycleCallback(null);
    assertThat(cobaltMediaSession.getLifecycleCallbackForTesting()).isNull();

    ShadowLooper.idleMainLooper();

    // The stale background update must not resurrect the old callback.
    assertThat(cobaltMediaSession.getLifecycleCallbackForTesting()).isNull();
    assertThat(staleInvocations.get()).isEqualTo(0);
  }

  @Test
  public void setLifecycleCallback_mainThreadSetThenBackgroundSet_laterCallWins() throws Exception {
    CobaltMediaSession cobaltMediaSession =
        createMediaSession(/* platformServicesOffUiThreadEnabled= */ true);
    ShadowLooper.pauseMainLooper();
    AtomicInteger firstInvocations = new AtomicInteger();
    AtomicInteger secondInvocations = new AtomicInteger();
    CobaltMediaSession.LifecycleCallback firstCallback =
        (isActive, token) -> firstInvocations.incrementAndGet();
    CobaltMediaSession.LifecycleCallback secondCallback =
        (isActive, token) -> secondInvocations.incrementAndGet();

    cobaltMediaSession.setLifecycleCallback(firstCallback);
    assertThat(firstInvocations.get()).isEqualTo(1);

    runOnBackgroundThread(() -> cobaltMediaSession.setLifecycleCallback(secondCallback));
    assertThat(cobaltMediaSession.getLifecycleCallbackForTesting()).isSameInstanceAs(firstCallback);

    ShadowLooper.idleMainLooper();

    assertThat(cobaltMediaSession.getLifecycleCallbackForTesting())
        .isSameInstanceAs(secondCallback);
    assertThat(secondInvocations.get()).isEqualTo(1);
    assertThat(firstInvocations.get()).isEqualTo(1);
  }

  @Test
  public void setLifecycleCallback_twoBackgroundSets_onlyLatestIsApplied() throws Exception {
    CobaltMediaSession cobaltMediaSession =
        createMediaSession(/* platformServicesOffUiThreadEnabled= */ true);
    ShadowLooper.pauseMainLooper();
    AtomicInteger firstInvocations = new AtomicInteger();
    AtomicInteger secondInvocations = new AtomicInteger();
    CobaltMediaSession.LifecycleCallback firstCallback =
        (isActive, token) -> firstInvocations.incrementAndGet();
    CobaltMediaSession.LifecycleCallback secondCallback =
        (isActive, token) -> secondInvocations.incrementAndGet();

    runOnBackgroundThread(() -> cobaltMediaSession.setLifecycleCallback(firstCallback));
    runOnBackgroundThread(() -> cobaltMediaSession.setLifecycleCallback(secondCallback));

    ShadowLooper.idleMainLooper();

    assertThat(cobaltMediaSession.getLifecycleCallbackForTesting())
        .isSameInstanceAs(secondCallback);
    assertThat(firstInvocations.get()).isEqualTo(0);
    assertThat(secondInvocations.get()).isEqualTo(1);
  }
}
