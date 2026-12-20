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
import android.graphics.Bitmap;
import android.os.Looper;
import android.os.Parcel;
import android.support.v4.media.session.MediaSessionCompat;
import android.support.v4.media.session.PlaybackStateCompat;
import java.time.Duration;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.concurrent.atomic.AtomicReference;
import org.chromium.media_session.mojom.MediaSessionAction;
import org.chromium.services.media_session.MediaMetadata;
import org.chromium.services.media_session.MediaPosition;
import org.junit.Before;
import org.junit.Test;
import org.junit.runner.RunWith;
import org.mockito.ArgumentCaptor;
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
  private static final long POSITION_TOLERANCE_MS = 1000L;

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
    return createMediaSession(
        platformServicesOffUiThreadEnabled,
        deactivationDelayMs,
        /* deduplicateUpdatesEnabled= */ false,
        POSITION_TOLERANCE_MS);
  }

  private CobaltMediaSession createMediaSession(
      boolean platformServicesOffUiThreadEnabled,
      long deactivationDelayMs,
      boolean deduplicateUpdatesEnabled,
      long positionToleranceMs) {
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

          @Override
          protected boolean isDeduplicateMediaSessionUpdatesEnabled() {
            return deduplicateUpdatesEnabled;
          }

          @Override
          protected long getMediaSessionPositionToleranceMs() {
            return positionToleranceMs;
          }
        };
    session.setMediaSessionForTesting(mMockMediaSession);
    return session;
  }

  private CobaltMediaSession createDeduplicatingPlayingSession(long positionToleranceMs) {
    CobaltMediaSession session =
        createMediaSession(
            /* platformServicesOffUiThreadEnabled= */ false,
            /* deactivationDelayMs= */ 0L,
            /* deduplicateUpdatesEnabled= */ true,
            positionToleranceMs);
    session.onMediaSessionMetadataChanged(new MediaMetadata("Title", "Artist", "Album"));
    session.onMediaSessionStateChanged(/* isControllable= */ true, /* isPaused= */ false);
    return session;
  }

  /**
   * Returns a deduplicating session that creates its MediaSessionCompat through the real
   * activation path, adding each mock it creates to |createdSessions|.
   */
  private CobaltMediaSession createDeduplicatingSessionWithFactory(
      List<MediaSessionCompat> createdSessions) {
    CobaltMediaSession session =
        new CobaltMediaSession(mContext, mMockDownloader) {
          @Override
          protected boolean isPlatformServicesOffUiThreadEnabled() {
            return false;
          }

          @Override
          protected long getDeactivationDelayMs() {
            return 0L;
          }

          @Override
          protected boolean isDeduplicateMediaSessionUpdatesEnabled() {
            return true;
          }

          @Override
          protected long getMediaSessionPositionToleranceMs() {
            return POSITION_TOLERANCE_MS;
          }

          @Override
          MediaSessionCompat createMediaSessionCompat() {
            MediaSessionCompat mediaSession = mock(MediaSessionCompat.class);
            createdSessions.add(mediaSession);
            return mediaSession;
          }
        };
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

  @Test
  public void dedupDisabled_repeatedMetadataAndPositionUpdates_alwaysPublishes() {
    CobaltMediaSession session = createControllableMediaSession(/* deactivationDelayMs= */ 0L);
    session.onMediaSessionMetadataChanged(new MediaMetadata("Title", "Artist", "Album"));

    session.onMediaSessionPositionChanged(new MediaPosition(-1L, 1000L, 1.0f, 10000L));
    session.onMediaSessionPositionChanged(new MediaPosition(-1L, 1250L, 1.0f, 10250L));
    session.onMediaSessionPositionChanged(new MediaPosition(-1L, 1500L, 1.0f, 10500L));

    // Initial metadata + 3 position-triggered metadata pushes.
    verify(mMockMediaSession, times(4)).setMetadata(any());
    // Initial state + 3 position-triggered playback state pushes.
    verify(mMockMediaSession, times(4)).setPlaybackState(any());
  }

  @Test
  public void dedupEnabled_repeatedPositionWithUnchangedDuration_skipsSetMetadata() {
    CobaltMediaSession session = createDeduplicatingPlayingSession(POSITION_TOLERANCE_MS);
    // Initial metadata published once (no duration yet).
    verify(mMockMediaSession, times(1)).setMetadata(any());

    // First position adds duration=-1 -> publishes metadata (#2).
    session.onMediaSessionPositionChanged(new MediaPosition(-1L, 1000L, 1.0f, 10000L));
    // Burst of stitched-Shorts-like position updates with same duration=-1 -> skipped.
    session.onMediaSessionPositionChanged(new MediaPosition(-1L, 1010L, 1.0f, 10010L));
    session.onMediaSessionPositionChanged(new MediaPosition(-1L, 1250L, 1.0f, 10250L));
    session.onMediaSessionPositionChanged(new MediaPosition(-1L, 50000L, 1.0f, 10300L));
    // Identical metadata re-sent -> skipped.
    session.onMediaSessionMetadataChanged(new MediaMetadata("Title", "Artist", "Album"));

    verify(mMockMediaSession, times(2)).setMetadata(any());
  }

  @Test
  public void dedupEnabled_metadataOrDurationChange_publishesSetMetadata() {
    CobaltMediaSession session = createDeduplicatingPlayingSession(POSITION_TOLERANCE_MS);
    session.onMediaSessionPositionChanged(new MediaPosition(60000L, 1000L, 1.0f, 10000L));
    verify(mMockMediaSession, times(2)).setMetadata(any());

    // Duration change publishes.
    session.onMediaSessionPositionChanged(new MediaPosition(-1L, 1250L, 1.0f, 10250L));
    verify(mMockMediaSession, times(3)).setMetadata(any());

    // Title change publishes.
    session.onMediaSessionMetadataChanged(new MediaMetadata("Next Title", "Artist", "Album"));
    verify(mMockMediaSession, times(4)).setMetadata(any());

    // Clearing metadata publishes empty once, then deduplicates repeated null metadata.
    session.onMediaSessionMetadataChanged(null);
    session.onMediaSessionMetadataChanged(null);
    verify(mMockMediaSession, times(5)).setMetadata(any());
  }

  @Test
  public void dedupEnabled_artworkLoaded_skipsSameBitmapAndRepublishesNewBitmap() {
    CobaltMediaSession session = createDeduplicatingPlayingSession(POSITION_TOLERANCE_MS);
    Bitmap art1 = Bitmap.createBitmap(16, 16, Bitmap.Config.ARGB_8888);
    Bitmap art2 = Bitmap.createBitmap(16, 16, Bitmap.Config.ARGB_8888);

    // First artwork resets + publishes (1 initial + 1 reset + 1 publish = 3).
    session.onArtworkLoaded(art1);
    verify(mMockMediaSession, times(3)).setMetadata(any());

    // Same already-published artwork skips both resetMetaData() and updateMetadata().
    session.onArtworkLoaded(art1);
    verify(mMockMediaSession, times(3)).setMetadata(any());

    // New artwork resets + publishes (+2 = 5).
    session.onArtworkLoaded(art2);
    verify(mMockMediaSession, times(5)).setMetadata(any());
  }

  @Test
  public void dedupEnabled_linearPositionUpdatesWithinTolerance_skipsSetPlaybackState() {
    CobaltMediaSession session = createDeduplicatingPlayingSession(POSITION_TOLERANCE_MS);
    // Initial state without position (#1).
    verify(mMockMediaSession, times(1)).setPlaybackState(any());

    // First known position publishes (#2).
    session.onMediaSessionPositionChanged(new MediaPosition(60000L, 1000L, 1.0f, 10000L));
    verify(mMockMediaSession, times(2)).setPlaybackState(any());

    // Exact linear progression, exact duplicate, and slight jitter <= 1000ms are skipped.
    session.onMediaSessionPositionChanged(new MediaPosition(60000L, 1000L, 1.0f, 10000L));
    session.onMediaSessionPositionChanged(new MediaPosition(60000L, 1250L, 1.0f, 10250L));
    session.onMediaSessionPositionChanged(new MediaPosition(60000L, 2245L, 1.0f, 11250L));
    session.onMediaSessionPositionChanged(new MediaPosition(60000L, 5000L, 1.0f, 14000L));

    verify(mMockMediaSession, times(2)).setPlaybackState(any());
  }

  @Test
  public void dedupEnabled_positionJumpExceedingTolerance_publishesSetPlaybackState() {
    CobaltMediaSession session = createDeduplicatingPlayingSession(POSITION_TOLERANCE_MS);
    session.onMediaSessionPositionChanged(new MediaPosition(120000L, 1000L, 1.0f, 10000L));
    verify(mMockMediaSession, times(2)).setPlaybackState(any());

    // 10s seek exceeds 1000ms tolerance -> publishes immediately (#3).
    session.onMediaSessionPositionChanged(new MediaPosition(120000L, 11250L, 1.0f, 10250L));
    verify(mMockMediaSession, times(3)).setPlaybackState(any());
  }

  @Test
  public void dedupEnabled_stalledPlayingFrozenPosition_republishesOnlyAfterToleranceExceeded() {
    CobaltMediaSession session = createDeduplicatingPlayingSession(POSITION_TOLERANCE_MS);
    // Initial playing state at position 40287ms (#2).
    session.onMediaSessionPositionChanged(new MediaPosition(120000L, 40287L, 1.0f, 10000L));
    verify(mMockMediaSession, times(2)).setPlaybackState(any());

    // 4 Hz stalled updates with frozen position within 1000ms drift are skipped.
    session.onMediaSessionPositionChanged(new MediaPosition(120000L, 40287L, 1.0f, 10250L));
    session.onMediaSessionPositionChanged(new MediaPosition(120000L, 40287L, 1.0f, 10500L));
    session.onMediaSessionPositionChanged(new MediaPosition(120000L, 40287L, 1.0f, 10750L));
    session.onMediaSessionPositionChanged(new MediaPosition(120000L, 40287L, 1.0f, 11000L));
    verify(mMockMediaSession, times(2)).setPlaybackState(any());

    // At +1250ms, drift is 1250ms > 1000ms -> re-anchors (#3).
    session.onMediaSessionPositionChanged(new MediaPosition(120000L, 40287L, 1.0f, 11250L));
    verify(mMockMediaSession, times(3)).setPlaybackState(any());

    // Next update +250ms after re-anchor is skipped again.
    session.onMediaSessionPositionChanged(new MediaPosition(120000L, 40287L, 1.0f, 11500L));
    verify(mMockMediaSession, times(3)).setPlaybackState(any());
  }

  @Test
  public void dedupEnabled_pausedOrZeroSpeed_skipsUnchangedPositionAndPublishesSeek() {
    CobaltMediaSession session = createDeduplicatingPlayingSession(POSITION_TOLERANCE_MS);
    // Zero-speed buffering stall with unchanged position: skips indefinitely.
    session.onMediaSessionPositionChanged(new MediaPosition(120000L, 5000L, 0.0f, 10000L));
    session.onMediaSessionPositionChanged(new MediaPosition(120000L, 5000L, 0.0f, 15000L));
    verify(mMockMediaSession, times(2)).setPlaybackState(any());

    // Pause with non-zero playbackRate: does not extrapolate while paused, skips unchanged pos.
    session.onMediaSessionStateChanged(/* isControllable= */ true, /* isPaused= */ true);
    session.onMediaSessionPositionChanged(new MediaPosition(120000L, 5000L, 1.0f, 16000L));
    session.onMediaSessionPositionChanged(new MediaPosition(120000L, 5000L, 1.0f, 25000L));
    verify(mMockMediaSession, times(4)).setPlaybackState(any());

    // Seeking while paused exceeds tolerance -> publishes (#5).
    session.onMediaSessionPositionChanged(new MediaPosition(120000L, 15000L, 1.0f, 25250L));
    verify(mMockMediaSession, times(5)).setPlaybackState(any());
  }

  @Test
  public void dedupEnabled_subToleranceSeekWhilePaused_publishesSetPlaybackState() {
    CobaltMediaSession session = createDeduplicatingPlayingSession(POSITION_TOLERANCE_MS);
    session.onMediaSessionPositionChanged(new MediaPosition(120000L, 5000L, 1.0f, 10000L));
    session.onMediaSessionStateChanged(/* isControllable= */ true, /* isPaused= */ true);
    verify(mMockMediaSession, times(3)).setPlaybackState(any());

    // A 500 ms seek while paused is within the tolerance, but the position no longer advances,
    // so skipping it would leave controllers on the old position until playback resumes.
    session.onMediaSessionPositionChanged(new MediaPosition(120000L, 5500L, 1.0f, 11000L));
    ArgumentCaptor<PlaybackStateCompat> captor =
        ArgumentCaptor.forClass(PlaybackStateCompat.class);
    verify(mMockMediaSession, times(4)).setPlaybackState(captor.capture());
    assertThat(captor.getValue().getState()).isEqualTo(PlaybackStateCompat.STATE_PAUSED);
    assertThat(captor.getValue().getPosition()).isEqualTo(5500L);

    // The same paused position a minute later is still skipped.
    session.onMediaSessionPositionChanged(new MediaPosition(120000L, 5500L, 1.0f, 71000L));
    verify(mMockMediaSession, times(4)).setPlaybackState(any());
  }

  @Test
  public void dedupEnabled_subTolerancePositionChangeAtZeroSpeed_publishesSetPlaybackState() {
    CobaltMediaSession session = createDeduplicatingPlayingSession(POSITION_TOLERANCE_MS);
    session.onMediaSessionPositionChanged(new MediaPosition(120000L, 5000L, 0.0f, 10000L));
    verify(mMockMediaSession, times(2)).setPlaybackState(any());

    // At zero speed the position does not advance, so a 300 ms change must be published.
    session.onMediaSessionPositionChanged(new MediaPosition(120000L, 5300L, 0.0f, 11000L));
    ArgumentCaptor<PlaybackStateCompat> captor =
        ArgumentCaptor.forClass(PlaybackStateCompat.class);
    verify(mMockMediaSession, times(3)).setPlaybackState(captor.capture());
    assertThat(captor.getValue().getPosition()).isEqualTo(5300L);

    // An unchanged position is still skipped.
    session.onMediaSessionPositionChanged(new MediaPosition(120000L, 5300L, 0.0f, 20000L));
    verify(mMockMediaSession, times(3)).setPlaybackState(any());
  }

  @Test
  public void dedupEnabled_stateSpeedOrActionsChange_publishesImmediately() {
    CobaltMediaSession session = createDeduplicatingPlayingSession(POSITION_TOLERANCE_MS);
    session.onMediaSessionPositionChanged(new MediaPosition(120000L, 1000L, 1.0f, 10000L));
    verify(mMockMediaSession, times(2)).setPlaybackState(any());

    // Speed change 1.0 -> 0.0 publishes (#3).
    session.onMediaSessionPositionChanged(new MediaPosition(120000L, 1100L, 0.0f, 10100L));
    verify(mMockMediaSession, times(3)).setPlaybackState(any());

    // Actions change publishes (#4), repeated identical actions skipped.
    session.onMediaSessionActionsChanged(Collections.singleton(MediaSessionAction.NEXT_TRACK));
    session.onMediaSessionActionsChanged(Collections.singleton(MediaSessionAction.NEXT_TRACK));
    verify(mMockMediaSession, times(4)).setPlaybackState(any());

    // Pause state change publishes (#5), repeated pause skipped.
    session.onMediaSessionStateChanged(/* isControllable= */ true, /* isPaused= */ true);
    session.onMediaSessionStateChanged(/* isControllable= */ true, /* isPaused= */ true);
    verify(mMockMediaSession, times(5)).setPlaybackState(any());
  }

  @Test
  public void dedupEnabled_reactivatedSession_republishesUnchangedState() {
    List<MediaSessionCompat> createdSessions = new ArrayList<>();
    CobaltMediaSession session = createDeduplicatingSessionWithFactory(createdSessions);
    MediaPosition position = new MediaPosition(60000L, 1000L, 1.0f, 10000L);
    session.onMediaSessionStateChanged(/* isControllable= */ true, /* isPaused= */ false);
    session.onMediaSessionMetadataChanged(new MediaMetadata("Title", "Artist", "Album"));
    session.onMediaSessionPositionChanged(position);
    assertThat(createdSessions).hasSize(1);
    MediaSessionCompat firstSession = createdSessions.get(0);
    verify(firstSession, times(2)).setMetadata(any());
    verify(firstSession, times(2)).setPlaybackState(any());

    // The web MediaSession stops being controllable (with no deactivation delay) and then becomes
    // controllable again with the same metadata and position, which must reach the new session.
    session.onMediaSessionStateChanged(/* isControllable= */ false, /* isPaused= */ true);
    verify(firstSession).release();
    session.onMediaSessionStateChanged(/* isControllable= */ true, /* isPaused= */ false);
    session.onMediaSessionPositionChanged(position);

    assertThat(createdSessions).hasSize(2);
    MediaSessionCompat secondSession = createdSessions.get(1);
    verify(secondSession, times(1)).setMetadata(any());
    verify(secondSession, times(1)).setPlaybackState(any());
  }
}
