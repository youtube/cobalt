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

import static dev.cobalt.util.Log.TAG;

import android.app.Activity;
import android.content.ComponentName;
import android.content.Intent;
import android.content.pm.ActivityInfo;
import android.content.pm.PackageManager;
import android.content.pm.PackageManager.NameNotFoundException;
import android.media.AudioManager;
import android.net.Uri;
import android.os.Bundle;
import android.os.Looper;
import android.util.SparseArray;
import android.view.Gravity;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.ViewGroup.LayoutParams;
import android.view.ViewParent;
import android.widget.FrameLayout;
import androidx.annotation.VisibleForTesting;
import dev.cobalt.media.VideoSurfaceView;
import dev.cobalt.util.Log;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.util.regex.Pattern;

/**
 * Base Activity shared by all Cobalt embedders. It owns the StarboardBridge lifecycle
 * notifications; and performs intent and command-line argument handling
 */
public abstract class BaseCobaltActivity extends Activity {
  static final String URL_ARG = "--url=";
  private static final String META_DATA_APP_URL = "cobalt.APP_URL";

  // This key differs in naming format for legacy reasons
  public static final String COMMAND_LINE_ARGS_KEY = "commandLineArgs";

  private static final Pattern URL_PARAM_PATTERN = Pattern.compile("^[a-zA-Z0-9_=]*$");

  protected long mTimeInNanoseconds;

  // The view whose surface punch-out video is rendered to. Subclasses create it. It stays null
  // when video uses an AndroidOverlay instead.
  protected VideoSurfaceView mVideoSurfaceView;

  // Set in onStop() when the video surface is still alive, so onStart() replaces the view.
  private boolean mForceCreateNewVideoSurfaceView;

  Bundle getActivityMetaData() {
    ComponentName componentName = getIntent().getComponent();
    if (componentName == null) {
      Log.w(TAG, "Activity intent has no component; cannot get metadata.");
      return null;
    }
    ActivityInfo ai;
    try {
      ai = getPackageManager().getActivityInfo(componentName, PackageManager.GET_META_DATA);
    } catch (NameNotFoundException e) {
      Log.e(TAG, "Error getting activity info", e);
      return null;
    }
    if (ai == null) {
      return null;
    }
    return ai.metaData;
  }

  static String[] getCommandLineParamsFromIntent(Intent intent, String key) {
    return intent != null ? intent.getStringArrayExtra(key) : null;
  }

  /**
   * Instantiates the BaseStarboardBridge. Apps may subclass BaseStarboardBridge if they need to
   * override anything.
   */
  protected abstract BaseStarboardBridge createStarboardBridge(String[] args, String startDeepLink);

  protected BaseStarboardBridge getStarboardBridge() {
    return ((BaseStarboardBridge.HostApplication) getApplication()).getStarboardBridge();
  }

  @Override
  protected void onCreate(Bundle savedInstanceState) {
    BaseStarboardBridge bridge = getStarboardBridge();
    if (bridge != null) {
      bridge.onActivityCreate(this);
    }

    // Record the application start timestamp.
    mTimeInNanoseconds = System.nanoTime();

    // To ensure that volume controls adjust the correct stream, make this call
    // early in the app's lifecycle. This connects the volume controls to
    // STREAM_MUSIC whenever the target activity or fragment is visible.
    setVolumeControlStream(AudioManager.STREAM_MUSIC);

    super.onCreate(savedInstanceState);
  }

  @Override
  protected void onStart() {
    if (mForceCreateNewVideoSurfaceView) {
      Log.w(TAG, "Force to create a new video surface.");
      createNewSurfaceView();
    }
    getStarboardBridge().onActivityStart(this);
    super.onStart();
  }

  @Override
  protected void onStop() {
    getStarboardBridge().onActivityStop(this);
    super.onStop();

    if (VideoSurfaceView.getCurrentSurface() != null) {
      mForceCreateNewVideoSurfaceView = true;
    }

    // Set the SurfaceView to fullscreen.
    View rootView = getWindow().getDecorView();
    setVideoSurfaceBounds(0, 0, rootView.getWidth(), rootView.getHeight());
  }

  @Override
  protected void onDestroy() {
    try {
      super.onDestroy();
    } catch (Throwable t) {
      Log.e(TAG, "Error in super.onDestroy()", t);
      throw t;
    } finally {
      BaseStarboardBridge bridge = getStarboardBridge();
      if (bridge != null) {
        bridge.onActivityDestroy(this);
      }
    }
  }

  @Override
  public boolean onSearchRequested() {
    return getStarboardBridge().onSearchRequested();
  }

  /** Returns true if the argument list contains an arg starting with argName. */
  static boolean hasArg(List<String> args, String argName) {
    for (String arg : args) {
      if (arg.startsWith(argName)) {
        return true;
      }
    }
    return false;
  }

  /**
   * Get argv/argc style args, if any from intent extras. Returns empty array if there are none.
   *
   * <p>To use, invoke application via, eg, adb shell am start --esa commandLineArgs arg1,arg2 \
   * dev.cobalt.coat/dev.cobalt.app.MainActivity
   */
  protected String[] getArgs() {
    String[] commandLineArgs = null;
    Intent intent = getIntent();
    if (!isReleaseBuild()) {
      commandLineArgs = getCommandLineParamsFromIntent(intent, COMMAND_LINE_ARGS_KEY);
    }
    return constructArgs(commandLineArgs, getActivityMetaData(), intent.getExtras());
  }

  @VisibleForTesting
  static String[] constructArgs(String[] commandLineArgs, Bundle metaData, Bundle extras) {
    ArrayList<String> args = new ArrayList<>();
    if (commandLineArgs != null) {
      args.addAll(Arrays.asList(commandLineArgs));
    }

    // If the URL arg isn't specified, get it from AndroidManifest.xml.
    if (!hasArg(args, URL_ARG) && metaData != null) {
      String url = metaData.getString(META_DATA_APP_URL);
      if (url != null) {
        args.add(URL_ARG + url);
      }
    }

    CharSequence[] urlParams = (extras == null) ? null : extras.getCharSequenceArray("url_params");
    if (urlParams != null) {
      appendUrlParamsToUrl(args, urlParams);
    }

    return args.toArray(new String[0]);
  }

  @VisibleForTesting
  static void appendUrlParamsToUrl(List<String> args, CharSequence[] urlParams) {
    int idx = -1;
    for (int i = 0; i < args.size(); i++) {
      if (args.get(i).startsWith(URL_ARG)) {
        idx = i;
        break;
      }
    }

    if (idx >= 0) {
      StringBuilder urlBuilder = new StringBuilder();
      urlBuilder.append(args.get(idx));
      // append & if ? is already in the url, otherwise append ?
      if (urlBuilder.indexOf("?") > 0) {
        urlBuilder.append("&");
      } else {
        urlBuilder.append("?");
      }

      for (int j = 0; j < urlParams.length; j++) {
        // sanitize the input before append to the url.
        String paramKeyValuePair = urlParams[j].toString();
        if (URL_PARAM_PATTERN.matcher(paramKeyValuePair).matches()) {
          urlBuilder.append(paramKeyValuePair);
          urlBuilder.append('&');
        }
      }

      urlBuilder.deleteCharAt(urlBuilder.length() - 1);
      args.set(idx, urlBuilder.toString());
    }
  }

  /**
   * Returns true if compiled for release (i.e. 'gold' build; false for 'qa'). Subclasses may
   * override this (e.g. to allow dev args on dogfood builds).
   */
  protected boolean isReleaseBuild() {
    return CobaltBuildInfo.IS_RELEASE_BUILD;
  }

  /**
   * Returns true if compiled for development (i.e. 'devel' or 'debug' build; false for 'qa' and
   * 'gold'). Subclasses may override this.
   */
  protected boolean isDevelopmentBuild() {
    return !CobaltBuildInfo.IS_OFFICIAL_BUILD;
  }

  @Override
  protected void onNewIntent(Intent intent) {
    getStarboardBridge().handleDeepLink(getIntentUrlAsString(intent));
  }

  /**
   * Returns the URL from an Intent as a string. This may be overridden for additional processing.
   */
  protected String getIntentUrlAsString(Intent intent) {
    Uri intentUri = intent.getData();
    return (intentUri == null) ? "" : intentUri.toString();
  }

  /** Replaces the video surface view with a new one, which gets a new surface. */
  public void resetVideoSurface() {
    runOnUiThread(this::createNewSurfaceView);
  }

  /** Moves and resizes the video surface view to the player's bounds, in screen pixels. */
  public void setVideoSurfaceBounds(final int x, final int y, final int width, final int height) {
    if (width == 0 || height == 0) {
      // The SurfaceView should be covered by our UI layer in this case.
      return;
    }
    runOnUiThread(
        () -> {
          if (mVideoSurfaceView == null) {
            return;
          }
          LayoutParams layoutParams = mVideoSurfaceView.getLayoutParams();
          // Since mVideoSurfaceView is added directly to the Activity's content view, which is a
          // FrameLayout, we expect its layout params to become FrameLayout.LayoutParams.
          if (layoutParams instanceof FrameLayout.LayoutParams frameLayoutParams) {
            // The bounds are screen coordinates, so anchor the view at the top left.
            frameLayoutParams.gravity = Gravity.TOP | Gravity.LEFT;
            frameLayoutParams.setMargins(x, y, x + width, y + height);
          } else {
            Log.w(
                TAG,
                "Unexpected video surface layout params class "
                    + layoutParams.getClass().getName());
          }
          layoutParams.width = width;
          layoutParams.height = height;
          // Even though as a NativeActivity we're not using the Android UI framework, by setting
          // the  layout params it will force a layout to be requested. That will cause the
          // SurfaceView to position its underlying Surface to match the screen coordinates of
          // where the view would be in a UI layout and to set the surface transform matrix to
          // match the view's size.
          mVideoSurfaceView.setLayoutParams(layoutParams);
        });
  }

  // Extra video surfaces for a second punch-out player (e.g. a second
  // hardware-protected video), one SurfaceView per player, see
  // starboard/android/shared/video_surface_registry.h. Each sits above the
  // shared mVideoSurfaceView (setZOrderMediaOverlay) and below the app UI, the
  // usual picture-in-picture layering. Only accessed on the UI thread.
  private static final long EXTRA_VIDEO_SURFACE_TIMEOUT_MS = 2000;
  private final SparseArray<SurfaceView> mExtraVideoSurfaceViews = new SparseArray<>();

  /**
   * Adds a SurfaceView for extra video surface |id| and returns its Surface, or null. Waits for
   * the UI thread, so it must not be called on it.
   */
  public Surface createExtraVideoSurface(final int id) {
    if (Looper.myLooper() == Looper.getMainLooper()) {
      Log.e(TAG, "createExtraVideoSurface() called on the UI thread");
      return null;
    }
    final CountDownLatch created = new CountDownLatch(1);
    final Surface[] surface = new Surface[1];
    runOnUiThread(
        () -> {
          if (mVideoSurfaceView == null
              || !(mVideoSurfaceView.getParent() instanceof FrameLayout parent)) {
            Log.w(TAG, "No video surface view to add extra video surface " + id + " next to");
            created.countDown();
            return;
          }
          SurfaceView view = new SurfaceView(this);
          view.setZOrderMediaOverlay(true);
          view.getHolder()
              .addCallback(
                  new SurfaceHolder.Callback() {
                    @Override
                    public void surfaceCreated(SurfaceHolder holder) {
                      surface[0] = holder.getSurface();
                      created.countDown();
                    }

                    @Override
                    public void surfaceChanged(
                        SurfaceHolder holder, int format, int width, int height) {}

                    @Override
                    public void surfaceDestroyed(SurfaceHolder holder) {
                      Log.i(TAG, "Extra video surface " + id + " destroyed");
                    }
                  });
          // A tiny size until the player sets its bounds, so it never covers the screen.
          FrameLayout.LayoutParams params = new FrameLayout.LayoutParams(1, 1);
          params.gravity = Gravity.TOP | Gravity.LEFT;
          parent.addView(view, parent.indexOfChild(mVideoSurfaceView) + 1, params);
          mExtraVideoSurfaceViews.put(id, view);
          Log.i(TAG, "Added extra video surface view " + id);
        });
    try {
      if (!created.await(EXTRA_VIDEO_SURFACE_TIMEOUT_MS, TimeUnit.MILLISECONDS)) {
        Log.w(TAG, "Timed out waiting for extra video surface " + id);
        // The view may still be added (or created) after the timeout. Remove it
        // from the UI thread, which runs this after the runnable above.
        releaseExtraVideoSurface(id);
        return null;
      }
    } catch (InterruptedException e) {
      Thread.currentThread().interrupt();
      releaseExtraVideoSurface(id);
      return null;
    }
    return surface[0];
  }

  /** Moves extra video surface |id| to the player's bounds, in screen pixels. */
  public void setExtraVideoSurfaceBounds(
      final int id, final int x, final int y, final int width, final int height) {
    if (width <= 0 || height <= 0) {
      return;
    }
    runOnUiThread(
        () -> {
          SurfaceView view = mExtraVideoSurfaceViews.get(id);
          if (view == null
              || !(view.getLayoutParams() instanceof FrameLayout.LayoutParams params)) {
            return;
          }
          params.gravity = Gravity.TOP | Gravity.LEFT;
          params.setMargins(x, y, 0, 0);
          params.width = width;
          params.height = height;
          view.setLayoutParams(params);
        });
  }

  /** Removes extra video surface |id|. Called after its player's decoder is gone. */
  public void releaseExtraVideoSurface(final int id) {
    runOnUiThread(
        () -> {
          SurfaceView view = mExtraVideoSurfaceViews.get(id);
          if (view == null) {
            return;
          }
          mExtraVideoSurfaceViews.remove(id);
          if (view.getParent() instanceof FrameLayout parent) {
            parent.removeView(view);
          }
          Log.i(TAG, "Removed extra video surface view " + id);
        });
  }

  protected void createNewSurfaceView() {
    if (mVideoSurfaceView == null) {
      return;
    }
    ViewParent parent = mVideoSurfaceView.getParent();
    if (parent instanceof FrameLayout frameLayout) {
      int index = frameLayout.indexOfChild(mVideoSurfaceView);
      frameLayout.removeView(mVideoSurfaceView);
      Log.i(TAG, "removed mVideoSurfaceView at index:" + index);

      mVideoSurfaceView = new VideoSurfaceView(this);
      frameLayout.addView(
          mVideoSurfaceView,
          index,
          new LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.MATCH_PARENT));
      Log.i(TAG, "inserted new mVideoSurfaceView at index:" + index);
    } else {
      Log.w(TAG, "Unexpected surface view parent class " + parent.getClass().getName());
    }
  }

  public long getAppStartTimestamp() {
    return mTimeInNanoseconds;
  }

  public boolean useStarboardLifeCycle() {
    return false;
  }
}
