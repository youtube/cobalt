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

package dev.cobalt.testing;

import android.app.Activity;
import android.app.Service;
import android.content.Context;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.WindowManager;
import dev.cobalt.coat.BaseStarboardBridge;
import dev.cobalt.media.VideoSurfaceView;
import dev.cobalt.util.DisplayUtil;
import dev.cobalt.util.Holder;
import dev.cobalt.util.Log;
import org.chromium.base.ContextUtils;
import org.chromium.base.JNIUtils;
import org.chromium.base.metrics.UmaRecorderHolder;
import org.chromium.native_test.NativeUnitTest;
import org.jni_zero.CalledByNative;

/**
 * CobaltTestActivity is a custom activity used to run native unit tests on Android, in place of
 * NativeUnitTestActivity.
 *
 * <p>It ensures that the Chromium base library's application context, JNI class loader, and
 * StarboardBridge JNI instance are properly initialized before the native test harness starts.
 *
 * <p>It also provides the punch-out video surface, so that tests can create SbPlayers in punch-out
 * mode with video.
 *
 * <p>Lifetime/Ownership: Created and managed by the Android system's activity lifecycle. It
 * persists for the duration of the native test suite execution.
 *
 * <p>Threading: Must be created and accessed only on the main application thread (UI thread).
 */
public class CobaltTestActivity extends Activity {
  private static final String TAG = "CobaltTestActivity";

  // How long to wait for the video surface
  private static final long VIDEO_SURFACE_TIMEOUT_MS = 5000;

  /**
   * Lightweight TestStarboardBridge subclass used to initialize JNI bindings and AudioOutputManager
   * for native unit tests without starting a duplicate native Starboard main thread.
   */
  private static class TestStarboardBridge extends BaseStarboardBridge {
    public TestStarboardBridge(Context context, Holder<Activity> activityHolder) {
      super(context, activityHolder, new Holder<Service>());
    }

    @Override
    public void onVideoSurfaceDestroyed(Surface surface) {
      // Ignore a stale surfaceDestroyed from a superseded activity instance.
      if (getVideoSurface() != surface) {
        return;
      }
      super.onVideoSurfaceDestroyed(surface);
    }
  }

  // Process-wide state. Android can destroy and recreate this activity within one test process
  // (for example on a configuration change, or after it was in the background), but the native
  // test suite and its global initialization must run at most once per process.
  private static final NativeUnitTest sTest = new NativeUnitTest();
  private static final Holder<Activity> sActivityHolder = new Holder<>();
  private static boolean sProcessInitialized;
  private static boolean sTestsPosted;

  private final Handler mHandler = new Handler(Looper.getMainLooper());
  private SurfaceHolder mSurfaceHolder;
  private boolean mVideoSurfaceCreated;
  private boolean mDrmProvisioningComplete;
  private boolean mStarted;

  // Surface-return trigger state for SbPlayerEnduranceTest
  // (--endurance_start_trigger=surface), updated on the UI thread via a
  // SurfaceHolder.Callback registered after VideoSurfaceView's own callback.
  private static final Object sSurfaceStateLock = new Object();
  private static boolean sSurfaceLive;
  private static boolean sSurfaceEverLost;
  private static long sSurfaceReturnGeneration;
  private static volatile SurfaceHolder sActiveSurfaceHolder;

  /**
   * Returns {@code {live (0/1), everLost (0/1), returnGeneration}} for native endurance tests.
   *
   * <p>Thread-safe; may be called from any attached native thread.
   */
  @CalledByNative
  public static long[] getSurfaceTriggerState() {
    synchronized (sSurfaceStateLock) {
      return new long[] {
        sSurfaceLive ? 1L : 0L, sSurfaceEverLost ? 1L : 0L, sSurfaceReturnGeneration,
      };
    }
  }

  /** Records the loss of the tracked surface, if it was live. */
  private static void markSurfaceLostIfLive() {
    synchronized (sSurfaceStateLock) {
      if (!sSurfaceLive) {
        return;
      }
      sSurfaceLive = false;
      sSurfaceEverLost = true;
    }
  }

  /** Records that the tracked surface became live, bumping generation if previously lost. */
  private static void onSurfaceCreated(SurfaceHolder holder) {
    if (holder != sActiveSurfaceHolder) {
      return;
    }
    synchronized (sSurfaceStateLock) {
      sSurfaceLive = true;
      if (sSurfaceEverLost) {
        sSurfaceReturnGeneration++;
      }
    }
  }

  /** Records that the tracked surface was destroyed. */
  private static void onSurfaceDestroyed(SurfaceHolder holder) {
    if (holder != sActiveSurfaceHolder) {
      return;
    }
    synchronized (sSurfaceStateLock) {
      sSurfaceLive = false;
      sSurfaceEverLost = true;
    }
  }

  @Override
  public void onCreate(Bundle savedInstanceState) {
    sActivityHolder.set(this);
    DisplayUtil.cacheDefaultDisplay(this);

    final boolean firstInit = !sProcessInitialized;
    if (firstInit) {
      ContextUtils.initApplicationContext(getApplicationContext());
      JNIUtils.setDefaultClassLoader(getClassLoader());
      // NativeUnitTest.preCreate loads the shared library into memory and initializes test
      // globals that must not be initialized twice.
      sTest.preCreate(this);
    }
    super.onCreate(savedInstanceState);
    if (firstInit) {
      sTest.postCreate(this);

      // NativeUnitTest calls LibraryLoader.setLibrariesLoadedForNativeTests(), which bypasses
      // LibraryLoader.ensureInitialized() and leaves UmaRecorderHolder backed by
      // CachingUmaRecorder (which asserts after 256 samples). Switch to NativeUmaRecorder once the
      // test library is loaded.
      UmaRecorderHolder.onLibraryLoaded();

      // Instantiate TestStarboardBridge after the native library is loaded so native JNI methods
      // are bound. The constructor registers BaseStarboardBridge.sInstance once and reaches the
      // current activity through sActivityHolder.
      new TestStarboardBridge(getApplicationContext(), sActivityHolder);
      sProcessInitialized = true;
    }
    // Keep the screen on so a screen timeout or screensaver can't stop this activity and
    // destroy the surface during tests.
    getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);

    WidevineProvisioner.ensureProvisionedAsync(
        mHandler,
        () -> {
          mDrmProvisioningComplete = true;
          maybePostTests();
        });

    // Run the tests once the surface is created.
    VideoSurfaceView videoSurfaceView = new VideoSurfaceView(this);
    mSurfaceHolder = videoSurfaceView.getHolder();
    if (sActiveSurfaceHolder != null && sActiveSurfaceHolder != mSurfaceHolder) {
      // A recreated activity replaces the tracked surface. The old surface's surfaceDestroyed()
      // is ignored from now on, so record the loss here.
      markSurfaceLostIfLive();
    }
    sActiveSurfaceHolder = mSurfaceHolder;
    videoSurfaceView
        .getHolder()
        .addCallback(
            new SurfaceHolder.Callback() {
              @Override
              public void surfaceCreated(SurfaceHolder holder) {
                onSurfaceCreated(holder);
                mVideoSurfaceCreated = true;
                maybePostTests();
              }

              @Override
              public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {}

              @Override
              public void surfaceDestroyed(SurfaceHolder holder) {
                onSurfaceDestroyed(holder);
              }
            });
    setContentView(videoSurfaceView);
  }

  @Override
  public void onStart() {
    super.onStart();
    if (sActiveSurfaceHolder == null && mSurfaceHolder != null) {
      sActiveSurfaceHolder = mSurfaceHolder;
    }
    mStarted = true;
    mHandler.postDelayed(
        () -> {
          if (!mVideoSurfaceCreated && !sTestsPosted) {
            Log.w(TAG, "Video surface not created, running tests without it.");
            mVideoSurfaceCreated = true;
            maybePostTests();
          }
        },
        VIDEO_SURFACE_TIMEOUT_MS);
    maybePostTests();
  }

  private void maybePostTests() {
    if (!isFinishing()
        && !isDestroyed()
        && mStarted
        && mVideoSurfaceCreated
        && mDrmProvisioningComplete
        && !sTestsPosted) {
      postTests();
    }
  }

  private void postTests() {
    sTestsPosted = true;
    sTest.postStart(this, true);
  }

  @Override
  public void onDestroy() {
    mHandler.removeCallbacksAndMessages(null);
    // Drop the static reference to this activity. The bridge itself stays, since the native tests
    // may still be running and a recreated activity reuses it.
    if (sActivityHolder.get() == this) {
      sActivityHolder.set(null);
    }
    if (sActiveSurfaceHolder == mSurfaceHolder) {
      // surfaceDestroyed() may only be dispatched after this point, when it is ignored.
      markSurfaceLostIfLive();
      sActiveSurfaceHolder = null;
    }
    super.onDestroy();
  }
}
