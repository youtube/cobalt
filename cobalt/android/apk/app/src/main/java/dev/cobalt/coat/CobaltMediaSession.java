// Copyright 2017 The Cobalt Authors. All Rights Reserved.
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

import static dev.cobalt.util.Log.TAG;

import android.content.Context;
import android.graphics.Bitmap;
import android.os.Handler;
import android.os.Looper;
import android.support.v4.media.MediaMetadataCompat;
import android.support.v4.media.session.MediaSessionCompat;
import android.support.v4.media.session.PlaybackStateCompat;
import androidx.annotation.Nullable;
import androidx.annotation.VisibleForTesting;
import dev.cobalt.browser.CobaltContentBrowserClient;
import dev.cobalt.util.Log;
import java.util.List;
import java.util.Objects;
import java.util.Set;
import java.util.concurrent.atomic.AtomicInteger;
import org.chromium.base.FeatureList;
import org.chromium.content_public.browser.MediaSession;
import org.chromium.content_public.browser.MediaSessionObserver;
import org.chromium.content_public.browser.WebContents;
import org.chromium.content_public.browser.WebContentsObserver;
import org.chromium.media_session.mojom.MediaSessionAction;
import org.chromium.services.media_session.MediaImage;
import org.chromium.services.media_session.MediaMetadata;
import org.chromium.services.media_session.MediaPosition;

/**
 * Cobalt MediaSession glue, as well as collection of state and logic to switch on/off Android OS
 * features used in media playback, such as audio focus and "visible behind".
 */
public class CobaltMediaSession implements ArtworkLoader.Callback {
  // We do handle transport controls and set this flag on all API levels, even though it's
  // deprecated and unnecessary on API 26+.
  @SuppressWarnings("deprecation")
  private static final int MEDIA_SESSION_FLAG_HANDLES_TRANSPORT_CONTROLS =
      MediaSessionCompat.FLAG_HANDLES_TRANSPORT_CONTROLS;

  private final Handler mMainHandler = new Handler(Looper.getMainLooper());
  private final Context mContext;
  private final ArtworkLoader mArtworkLoader;
  private WebContents mWebContents;
  private WebContentsObserver mWebContentsObserver;
  private MediaSessionCompat mMediaSession;
  private MediaSessionObserver mMediaSessionObserver;
  private boolean mIsControllable;
  private boolean mIsPaused;
  private MediaMetadata mMetadata;
  private Set<Integer> mActions;
  private MediaPosition mPosition;
  private Bitmap mArtworkImage;
  private final MediaSessionCompat.Callback mMediaSessionCallback;
  // Only read and written on the main looper when CobaltPlatformServicesOffUiThread is enabled.
  private LifecycleCallback mLifecycleCallback = null;
  // Incremented by every setLifecycleCallback() call, from any thread, to order posted updates.
  private final AtomicInteger mLifecycleCallbackGeneration = new AtomicInteger();
  // Deactivates |mMediaSession| once the web MediaSession has stayed uncontrollable for
  // getDeactivationDelayMs(), or null if no deactivation is pending. Only accessed on the main
  // looper.
  @Nullable private Runnable mDeactivateMediaSessionRunnable;
  // Snapshots of the metadata and playback state most recently pushed to |mMediaSession|, used to
  // suppress redundant Binder IPCs when CobaltDeduplicateMediaSessionUpdates is enabled. Cleared
  // whenever |mMediaSession| is activated or deactivated. Only accessed on the main looper.
  @Nullable private PublishedMetadata mLastPublishedMetadata;
  @Nullable private PublishedPlaybackState mLastPublishedPlaybackState;

  private static final class PublishedMetadata {
    static final PublishedMetadata EMPTY =
        new PublishedMetadata(
            /* isEmpty= */ true,
            /* title= */ null,
            /* artist= */ null,
            /* album= */ null,
            /* artwork= */ null,
            /* durationMs= */ null);

    final boolean isEmpty;
    @Nullable final String title;
    @Nullable final String artist;
    @Nullable final String album;
    @Nullable final Bitmap artwork;
    @Nullable final Long durationMs;

    PublishedMetadata(
        boolean isEmpty,
        @Nullable String title,
        @Nullable String artist,
        @Nullable String album,
        @Nullable Bitmap artwork,
        @Nullable Long durationMs) {
      this.isEmpty = isEmpty;
      this.title = title;
      this.artist = artist;
      this.album = album;
      this.artwork = artwork;
      this.durationMs = durationMs;
    }

    @Override
    public boolean equals(@Nullable Object obj) {
      if (this == obj) {
        return true;
      }
      if (!(obj instanceof PublishedMetadata)) {
        return false;
      }
      PublishedMetadata other = (PublishedMetadata) obj;
      return isEmpty == other.isEmpty
          && Objects.equals(title, other.title)
          && Objects.equals(artist, other.artist)
          && Objects.equals(album, other.album)
          && artwork == other.artwork
          && Objects.equals(durationMs, other.durationMs);
    }

    @Override
    public int hashCode() {
      return Objects.hash(
          isEmpty, title, artist, album, System.identityHashCode(artwork), durationMs);
    }
  }

  private static final class PublishedPlaybackState {
    final int state;
    final long actions;
    final boolean hasPosition;
    final long positionMs;
    final float playbackSpeed;
    final long lastUpdatedTimeMs;

    PublishedPlaybackState(
        int state,
        long actions,
        boolean hasPosition,
        long positionMs,
        float playbackSpeed,
        long lastUpdatedTimeMs) {
      this.state = state;
      this.actions = actions;
      this.hasPosition = hasPosition;
      this.positionMs = positionMs;
      this.playbackSpeed = playbackSpeed;
      this.lastUpdatedTimeMs = lastUpdatedTimeMs;
    }

    boolean isEquivalentTo(@Nullable PublishedPlaybackState other, long positionToleranceMs) {
      if (other == null) {
        return false;
      }
      if (state != other.state || actions != other.actions || hasPosition != other.hasPosition) {
        return false;
      }
      if (!hasPosition) {
        return true;
      }
      if (Float.compare(playbackSpeed, other.playbackSpeed) != 0) {
        return false;
      }
      if (positionMs == PlaybackStateCompat.PLAYBACK_POSITION_UNKNOWN
          || other.positionMs == PlaybackStateCompat.PLAYBACK_POSITION_UNKNOWN) {
        return positionMs == other.positionMs;
      }
      // While playing, Android MediaControllers extrapolate the position linearly from
      // lastUpdatedTimeMs, so a position within the tolerance of that extrapolation is skipped.
      // Otherwise the position does not advance, and a skipped update would stay stale until
      // the next state change, e.g. after a short seek while paused, so only exact duplicates
      // are skipped.
      boolean isAdvancing =
          other.state == PlaybackStateCompat.STATE_PLAYING && other.playbackSpeed != 0f;
      if (!isAdvancing) {
        return positionMs == other.positionMs;
      }
      double elapsedMs = (double) (lastUpdatedTimeMs - other.lastUpdatedTimeMs);
      double expectedPositionMs = other.positionMs + elapsedMs * other.playbackSpeed;
      return Math.abs(positionMs - expectedPositionMs) <= positionToleranceMs;
    }
  }

  // TODO: decouple LifecycleCallback and CobaltMediaSession implementation.
  /** LifecycleCallback to notify listeners when |mediaSession| becomes active or inactive. */
  public interface LifecycleCallback {
    void onMediaSessionLifecycle(boolean isActive, MediaSessionCompat.Token token);
  }

  @VisibleForTesting
  void setMediaSessionForTesting(MediaSessionCompat mediaSession) {
    mMediaSession = mediaSession;
  }

  @VisibleForTesting
  protected boolean isPlatformServicesOffUiThreadEnabled() {
    return FeatureList.isNativeInitialized()
        && CobaltContentBrowserClient.isPlatformServicesOffUiThreadEnabled();
  }

  @VisibleForTesting
  LifecycleCallback getLifecycleCallbackForTesting() {
    return mLifecycleCallback;
  }

  /**
   * Returns how long to keep the Android MediaSession active after the web MediaSession stops being
   * controllable, or 0 to deactivate it immediately. Finch state lives in native, so this is 0
   * until the native library and base::FeatureList are initialized.
   */
  @VisibleForTesting
  protected long getDeactivationDelayMs() {
    if (!FeatureList.isNativeInitialized()) {
      return 0L;
    }
    return Math.max(0, CobaltContentBrowserClient.getMediaSessionDeactivationDelayMs());
  }

  /**
   * Returns whether redundant MediaSessionCompat metadata and playback state updates should be
   * suppressed. Finch state lives in native, so this is false until native is initialized.
   */
  @VisibleForTesting
  protected boolean isDeduplicateMediaSessionUpdatesEnabled() {
    return FeatureList.isNativeInitialized()
        && CobaltContentBrowserClient.isDeduplicateMediaSessionUpdatesEnabled();
  }

  /**
   * Returns the maximum position drift in milliseconds tolerated before re-sending a playback state
   * update when {@link #isDeduplicateMediaSessionUpdatesEnabled()} is true.
   *
   * <p>Only applies while playing. A paused or zero-speed position must match exactly.
   */
  @VisibleForTesting
  protected long getMediaSessionPositionToleranceMs() {
    if (!FeatureList.isNativeInitialized()) {
      return 0L;
    }
    return Math.max(0, CobaltContentBrowserClient.getMediaSessionPositionToleranceMs());
  }

  /**
   * Sets the callback notified when the media session becomes active or inactive.
   *
   * <p>When CobaltPlatformServicesOffUiThread is enabled and this is called off the main looper,
   * the update is posted to the main looper, so {@code onMediaSessionLifecycle} is delivered
   * asynchronously on the UI thread. Main-thread calls are still applied synchronously. Each call
   * takes a generation number; a posted update is dropped if a newer call has been made since, so a
   * stale background update can never overwrite a newer callback (or a cleared one).
   */
  public void setLifecycleCallback(LifecycleCallback lifecycleCallback) {
    final int generation = mLifecycleCallbackGeneration.incrementAndGet();
    if (isPlatformServicesOffUiThreadEnabled() && Looper.myLooper() != Looper.getMainLooper()) {
      mMainHandler.post(
          () -> {
            if (generation == mLifecycleCallbackGeneration.get()) {
              applyLifecycleCallback(lifecycleCallback);
            }
          });
      return;
    }
    applyLifecycleCallback(lifecycleCallback);
  }

  private void applyLifecycleCallback(LifecycleCallback lifecycleCallback) {
    mLifecycleCallback = lifecycleCallback;
    if (mLifecycleCallback != null && mMediaSession != null) {
      mLifecycleCallback.onMediaSessionLifecycle(true, mMediaSession.getSessionToken());
    }
  }

  public CobaltMediaSession(Context context, ArtworkDownloader artworkDownloader) {
    mContext = context;
    mArtworkLoader = new ArtworkLoader(this, artworkDownloader);
    mMediaSessionCallback =
        new MediaSessionCompat.Callback() {
          private void onReceiveAction(int action) {
            // To be cautious, explicitly run the code on main loop .
            mMainHandler.post(
                new Runnable() {
                  @Override
                  public void run() {
                    if (mMediaSessionObserver == null) {
                      return;
                    }
                    Log.i(TAG, "MediaSession didReceiveAction: %d", action);
                    mMediaSessionObserver.getMediaSession().didReceiveAction(action);
                  }
                });
          }

          @Override
          public void onPlay() {
            onReceiveAction(MediaSessionAction.PLAY);
          }

          @Override
          public void onPause() {
            onReceiveAction(MediaSessionAction.PAUSE);
          }

          @Override
          public void onSkipToPrevious() {
            onReceiveAction(MediaSessionAction.PREVIOUS_TRACK);
          }

          @Override
          public void onSkipToNext() {
            onReceiveAction(MediaSessionAction.NEXT_TRACK);
          }

          @Override
          public void onFastForward() {
            onReceiveAction(MediaSessionAction.SEEK_FORWARD);
          }

          @Override
          public void onRewind() {
            onReceiveAction(MediaSessionAction.SEEK_BACKWARD);
          }

          @Override
          public void onSeekTo(long pos) {
            // To be cautious, explicitly run the code on main loop .
            mMainHandler.post(
                new Runnable() {
                  @Override
                  public void run() {
                    if (mMediaSessionObserver == null) {
                      return;
                    }
                    mMediaSessionObserver.getMediaSession().seekTo(pos);
                  }
                });
          }

          @Override
          public void onStop() {
            onReceiveAction(MediaSessionAction.STOP);
          }
        };
  }

  public void setWebContents(WebContents webContents) {
    if (mWebContents == webContents) {
      return;
    }

    if (mWebContentsObserver != null) {
      mWebContentsObserver.observe(null);
      mWebContentsObserver = null;
    }

    if (webContents == null) {
      cleanupMediaSessionObserver();
      mWebContents = null;
      return;
    }

    mWebContents = webContents;
    mWebContentsObserver =
        new WebContentsObserver(mWebContents) {
          @Override
          public void mediaSessionCreated(MediaSession mediaSession) {
            setupMediaSessionObserver(mediaSession);
          }

          @Override
          public void webContentsDestroyed() {
            setWebContents(null);
          }
        };
    setupMediaSessionObserver(MediaSession.fromWebContents(mWebContents));
  }

  public void onActivityStop() {
    // A workaround to deactivate media session before the app enters background to avoid
    // b/424538093.
    deactivateMediaSession();
  }

  @VisibleForTesting
  MediaSessionCompat createMediaSessionCompat() {
    return new MediaSessionCompat(mContext, TAG);
  }

  private void activateMediaSession() {
    mMediaSession = createMediaSessionCompat();
    mLastPublishedMetadata = null;
    mLastPublishedPlaybackState = null;
    mMediaSession.setFlags(MEDIA_SESSION_FLAG_HANDLES_TRANSPORT_CONTROLS);
    mMediaSession.setCallback(mMediaSessionCallback);
    mMediaSession.setActive(true);

    if (mLifecycleCallback != null) {
      mLifecycleCallback.onMediaSessionLifecycle(true, mMediaSession.getSessionToken());
    }

    Log.i(TAG, "MediaSession is activated.");
  }

  private void deactivateMediaSession() {
    cancelPendingDeactivation();
    if (mMediaSession == null) {
      return;
    }

    if (mLifecycleCallback != null) {
      mLifecycleCallback.onMediaSessionLifecycle(false, null);
    }

    mMediaSession.setCallback(null);
    mMediaSession.setActive(false);
    mMediaSession.release();
    mMediaSession = null;
    mLastPublishedMetadata = null;
    mLastPublishedPlaybackState = null;

    Log.i(TAG, "MediaSession has been deactivated.");
  }

  /**
   * Queues deactivateMediaSession() to run after getDeactivationDelayMs(), unless one is already
   * pending, or runs it immediately if the delay is 0.
   */
  private void scheduleDeactivation() {
    if (mMediaSession == null || mDeactivateMediaSessionRunnable != null) {
      return;
    }

    long delayMs = getDeactivationDelayMs();
    if (delayMs <= 0) {
      deactivateMediaSession();
      return;
    }

    mDeactivateMediaSessionRunnable =
        () -> {
          mDeactivateMediaSessionRunnable = null;
          deactivateMediaSession();
        };
    mMainHandler.postDelayed(mDeactivateMediaSessionRunnable, delayMs);
    Log.i(TAG, "MediaSession will be deactivated in %d ms.", delayMs);
  }

  /** Cancels the deactivation queued by {@link #scheduleDeactivation}, if it has not run yet. */
  private void cancelPendingDeactivation() {
    if (mDeactivateMediaSessionRunnable == null) {
      return;
    }
    mMainHandler.removeCallbacks(mDeactivateMediaSessionRunnable);
    mDeactivateMediaSessionRunnable = null;
    Log.i(TAG, "MediaSession pending deactivation is canceled.");
  }

  private MediaSessionObserver createMediaSessionObserver(MediaSession mediaSession) {
    return new MediaSessionObserver(mediaSession) {
      @Override
      public void mediaSessionDestroyed() {
        // We always keep a MediaSession, so nothing to destroy here.
        mMetadata = null;
        mActions = null;
        mPosition = null;
        mArtworkImage = null;
      }

      @Override
      public void mediaSessionStateChanged(boolean isControllable, boolean isPaused) {
        onMediaSessionStateChanged(isControllable, isPaused);
      }

      @Override
      public void mediaSessionMetadataChanged(MediaMetadata metadata) {
        onMediaSessionMetadataChanged(metadata);
      }

      @Override
      public void mediaSessionActionsChanged(Set<Integer> actions) {
        onMediaSessionActionsChanged(actions);
      }

      @Override
      public void mediaSessionArtworkChanged(List<MediaImage> images) {
        onMediaSessionArtworkChanged(images);
      }

      @Override
      public void mediaSessionPositionChanged(@Nullable MediaPosition position) {
        onMediaSessionPositionChanged(position);
      }
    };
  }

  private void cleanupMediaSessionObserver() {
    if (mMediaSessionObserver == null) {
      return;
    }
    mMediaSessionObserver.stopObserving();
    mMediaSessionObserver = null;
  }

  private void setupMediaSessionObserver(MediaSession mediaSession) {
    if (mMediaSessionObserver != null && mMediaSessionObserver.getMediaSession() == mediaSession) {
      return;
    }

    cleanupMediaSessionObserver();
    if (mediaSession != null) {
      mMediaSessionObserver = createMediaSessionObserver(mediaSession);
    }
  }

  @VisibleForTesting
  void onMediaSessionStateChanged(boolean isControllable, boolean isPaused) {
    mIsControllable = isControllable;
    mIsPaused = isPaused;
    updatePlaybackState();
  }

  @VisibleForTesting
  void onMediaSessionMetadataChanged(@Nullable MediaMetadata metadata) {
    mMetadata = metadata;
    updateMetadata();
  }

  @VisibleForTesting
  void onMediaSessionActionsChanged(@Nullable Set<Integer> actions) {
    mActions = actions;
    updatePlaybackState();
  }

  @VisibleForTesting
  void onMediaSessionArtworkChanged(List<MediaImage> images) {
    if (!images.isEmpty()) {
      Bitmap bitmap = mArtworkLoader.getOrLoadArtwork(images);
      if (bitmap != null) {
        onArtworkLoaded(bitmap);
      }
    }
  }

  @VisibleForTesting
  void onMediaSessionPositionChanged(@Nullable MediaPosition position) {
    mPosition = position;
    updateMetadata();
    updatePlaybackState();
  }

  private void updatePlaybackState() {
    if (!mIsControllable) {
      // Chromium removes a player from the web MediaSession once it reaches the end of stream, so
      // the web MediaSession briefly stops being controllable between back-to-back ads, or between
      // an ad and the content. Keep the Android MediaSession active through such transitions, so
      // that media controllers and voice assistants can still find it (b/594573563).
      scheduleDeactivation();
      return;
    }

    cancelPendingDeactivation();
    if (mIsControllable && mMediaSession == null) {
      activateMediaSession();
    }

    long actions = computeMediaSessionActions();
    int state = PlaybackStateCompat.STATE_NONE;
    if (mMetadata != null) {
      state = mIsPaused ? PlaybackStateCompat.STATE_PAUSED : PlaybackStateCompat.STATE_PLAYING;
    }

    boolean deduplicate = isDeduplicateMediaSessionUpdatesEnabled();
    PublishedPlaybackState nextPublishedState = null;
    if (deduplicate) {
      if (mPosition != null) {
        nextPublishedState =
            new PublishedPlaybackState(
                state,
                actions,
                /* hasPosition= */ true,
                mPosition.getPosition(),
                mPosition.getPlaybackRate(),
                mPosition.getLastUpdatedTime());
      } else {
        nextPublishedState =
            new PublishedPlaybackState(
                state,
                actions,
                /* hasPosition= */ false,
                PlaybackStateCompat.PLAYBACK_POSITION_UNKNOWN,
                1.0f,
                /* lastUpdatedTimeMs= */ 0L);
      }
      if (nextPublishedState.isEquivalentTo(
          mLastPublishedPlaybackState, getMediaSessionPositionToleranceMs())) {
        return;
      }
    }

    PlaybackStateCompat.Builder playbackStateBuilder =
        new PlaybackStateCompat.Builder().setActions(actions);
    if (mPosition != null) {
      playbackStateBuilder.setState(
          state,
          mPosition.getPosition(),
          mPosition.getPlaybackRate(),
          mPosition.getLastUpdatedTime());
    } else {
      playbackStateBuilder.setState(state, PlaybackStateCompat.PLAYBACK_POSITION_UNKNOWN, 1.0f);
    }

    PlaybackStateCompat playbackState = playbackStateBuilder.build();
    mMediaSession.setPlaybackState(playbackState);
    if (deduplicate) {
      mLastPublishedPlaybackState = nextPublishedState;
    }

    Log.i(
        TAG,
        "MediaSession setPlaybackState: %d, actions: %d, position: %d ms, speed: %f x, last"
            + " updated: %d.",
        playbackState.getState(),
        playbackState.getActions(),
        playbackState.getPosition(),
        playbackState.getPlaybackSpeed(),
        playbackState.getLastPositionUpdateTime());
  }

  private void resetMetaData() {
    if (mMediaSession == null) {
      return;
    }

    boolean deduplicate = isDeduplicateMediaSessionUpdatesEnabled();
    if (deduplicate && PublishedMetadata.EMPTY.equals(mLastPublishedMetadata)) {
      return;
    }

    MediaMetadataCompat.Builder metadataBuilder = new MediaMetadataCompat.Builder();
    mMediaSession.setMetadata(metadataBuilder.build());
    if (deduplicate) {
      mLastPublishedMetadata = PublishedMetadata.EMPTY;
    }
  }

  private void updateMetadata() {
    if (mMediaSession == null) {
      return;
    }

    if (mMetadata == null) {
      resetMetaData();
      return;
    }

    boolean deduplicate = isDeduplicateMediaSessionUpdatesEnabled();
    PublishedMetadata nextPublishedMetadata = null;
    if (deduplicate) {
      nextPublishedMetadata =
          new PublishedMetadata(
              /* isEmpty= */ false,
              mMetadata.getTitle(),
              mMetadata.getArtist(),
              mMetadata.getAlbum(),
              mArtworkImage,
              mPosition != null ? mPosition.getDuration() : null);
      if (nextPublishedMetadata.equals(mLastPublishedMetadata)) {
        return;
      }
    }

    MediaMetadataCompat.Builder metadataBuilder = new MediaMetadataCompat.Builder();
    metadataBuilder
        .putString(MediaMetadataCompat.METADATA_KEY_TITLE, mMetadata.getTitle())
        .putString(MediaMetadataCompat.METADATA_KEY_ARTIST, mMetadata.getArtist())
        .putString(MediaMetadataCompat.METADATA_KEY_ALBUM, mMetadata.getAlbum());
    if (mArtworkImage != null) {
      metadataBuilder.putBitmap(MediaMetadataCompat.METADATA_KEY_ART, mArtworkImage);
    }
    if (mPosition != null) {
      metadataBuilder.putLong(MediaMetadataCompat.METADATA_KEY_DURATION, mPosition.getDuration());
    }
    // Set mediaSession's metadata to update the "Now Playing Card".
    MediaMetadataCompat metadata = metadataBuilder.build();
    mMediaSession.setMetadata(metadata);
    if (deduplicate) {
      mLastPublishedMetadata = nextPublishedMetadata;
    }

    Log.i(
        TAG,
        "MediaSession setMetadata title: %s, artist %s, album %s, duration %d.",
        metadata.getString(MediaMetadataCompat.METADATA_KEY_TITLE),
        metadata.getString(MediaMetadataCompat.METADATA_KEY_ARTIST),
        metadata.getString(MediaMetadataCompat.METADATA_KEY_ALBUM),
        metadata.getLong(MediaMetadataCompat.METADATA_KEY_DURATION));
  }

  private long computeMediaSessionActions() {
    long actions = PlaybackStateCompat.ACTION_PLAY | PlaybackStateCompat.ACTION_PAUSE;
    if (mActions != null) {
      if (mActions.contains(MediaSessionAction.PREVIOUS_TRACK)) {
        actions |= PlaybackStateCompat.ACTION_SKIP_TO_PREVIOUS;
      }
      if (mActions.contains(MediaSessionAction.NEXT_TRACK)) {
        actions |= PlaybackStateCompat.ACTION_SKIP_TO_NEXT;
      }
      if (mActions.contains(MediaSessionAction.SEEK_FORWARD)) {
        actions |= PlaybackStateCompat.ACTION_FAST_FORWARD;
      }
      if (mActions.contains(MediaSessionAction.SEEK_BACKWARD)) {
        actions |= PlaybackStateCompat.ACTION_REWIND;
      }
      if (mActions.contains(MediaSessionAction.SEEK_TO)) {
        actions |= PlaybackStateCompat.ACTION_SEEK_TO;
      }
    }
    return actions;
  }

  @Override
  public void onArtworkLoaded(Bitmap bitmap) {
    if (isDeduplicateMediaSessionUpdatesEnabled()
        && mArtworkImage == bitmap
        && mLastPublishedMetadata != null
        && mLastPublishedMetadata.artwork == bitmap) {
      return;
    }
    mArtworkImage = bitmap;
    // Reset the metadata to make sure the artwork update correctly.
    resetMetaData();
    updateMetadata();
  }
}
