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

package dev.cobalt.app;

import static dev.cobalt.util.Log.TAG;

import android.app.Activity;
import android.app.Service;
import android.content.pm.ApplicationInfo;
import android.content.pm.PackageManager;
import android.graphics.PixelFormat;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.view.KeyEvent;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.Window;
import android.window.OnBackInvokedCallback;
import android.window.OnBackInvokedDispatcher;
import androidx.annotation.RequiresApi;
import dev.cobalt.coat.BaseCobaltActivity;
import dev.cobalt.coat.BaseStarboardBridge;
import dev.cobalt.coat.CobaltService;
import dev.cobalt.coat.StarboardBridge;
import dev.cobalt.libraries.services.clientloginfo.ClientLogInfoModule;
import dev.cobalt.media.VideoSurfaceView;
import dev.cobalt.util.DisplayUtil;
import dev.cobalt.util.Holder;
import dev.cobalt.util.Log;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import org.chromium.base.metrics.UmaRecorderHolder;
import org.jni_zero.JNINamespace;
import org.jni_zero.NativeMethods;

/**
 * Main Activity for the "Cobalt on AOSP" app.
 *
 * <p>The lifecycle is handled by the base class. MainActivity loads the apk's loader library,
 * creates the BaseStarboardBridge, and spawns the native Starboard thread.
 */
@JNINamespace("starboard")
public class MainActivity extends BaseCobaltActivity {
  // Manifest meta-data holding the apk's loader arguments, written by modular_apk.gni.
  private static final String META_DATA_LOADER_ARGS = "dev.cobalt.app.LoaderArgs";

  static {
    // Each aosp apk ships exactly one app loader under its natural name
    // via android_apk shared_libraries: libloader_app.so for the production
    // app or libelf_loader_sandbox.so for everything else in Evergreen builds,
    // and libstarboard.so in non-Evergreen builds. Load whichever is present.
    UnsatisfiedLinkError loadError = null;
    for (String lib : new String[] {"loader_app", "elf_loader_sandbox", "starboard"}) {
      try {
        System.loadLibrary(lib);
        loadError = null;
        break;
      } catch (UnsatisfiedLinkError e) {
        loadError = e;
      }
    }
    if (loadError != null) {
      throw loadError;
    }

    // TODO(https://crbug.com/579280290): Discard Java UMA samples, which would otherwise fill up
    // the cache and assert, until they can be forwarded to libcobalt.
    UmaRecorderHolder.setNonNativeDelegate(new DiscardingUmaRecorder());
  }

  // Uptime (ms) of the last physical/hardware back key event that dispatchKeyEvent() forwarded
  // to Starboard, or 0 if there is none. On Android 13+ (API >= 33) with predictive back enabled,
  // a physical back press can reach the app both as key events and as an OnBackInvokedCallback,
  // and the callback may run after the ACTION_UP has already been dispatched. To avoid
  // double-triggering back navigation in the web app (which maps back to Escape), the callback
  // ignores invocations that arrive within PHYSICAL_BACK_KEY_WINDOW_MS.
  private static final long PHYSICAL_BACK_KEY_WINDOW_MS = 500;
  private long mLastPhysicalBackKeyTime;

  private Object mBackInvokedCallback;

  @NativeMethods
  interface Natives {
    // Spawns the loader thread, whose main() runs the app loader.
    void startLoader();

    // Tells if the Starboard thread has already been started
    boolean isLoaderStarted();

    // Tells if Android currently has a surface for the app's window
    boolean hasSurface();

    void nativeOnSurfaceCreated(Surface surface);

    // Blocks until the engine has let go of the surface
    void nativeOnSurfaceDestroyed();

    boolean nativeSendKeyEvent(int keyCode, int action, int unicodeChar, int metaState);

    void nativeSendBlurEvent();

    void nativeSendFocusEvent();

    void nativeSendFreezeEvent();

    void nativeSendStopEvent();
  }

  @Override
  protected void onCreate(Bundle savedInstanceState) {
    super.onCreate(savedInstanceState);
    if (isFinishing()) {
      return;
    }

    // BaseStarboardBridge.getDisplaySize()/getDisplayDpi() read the DisplayMetrics DisplayUtil
    // caches, which stays null until cacheDefaultDisplay() runs. CobaltActivity does this from
    // onStart(); the AOSP app doesn't build CobaltActivity, so do it here.
    DisplayUtil.cacheDefaultDisplay(this);

    String startDeepLink = getIntentUrlAsString(getIntent());
    boolean coldStart = getStarboardBridge() == null;
    if (coldStart) {
      // Cold start - Instantiate the singleton BaseStarboardBridge.
      BaseStarboardBridge starboardBridge =
          createStarboardBridge(getArgsWithDeepLink(getArgs(), startDeepLink), startDeepLink);
      ((BaseStarboardBridge.HostApplication) getApplication()).setStarboardBridge(starboardBridge);
      notifyActivityCreate(starboardBridge);
      if (isFinishing()) {
        return;
      }
    } else if (savedInstanceState == null) {
      // Warm start - Pass the deep link to the running Starboard app.
      getStarboardBridge().handleDeepLink(startDeepLink);
    }

    // The NDK uses an ANativeWindow to represent a producer of an image queue - it can send the
    // produced images to other consumers or it can be displayed on screen. The Activity's
    // window
    // already owns such a surface, so instead of stacking a dedicated SurfaceView on top of the
    // view hierarchy we take that surface over and render the Cobalt UI into it.
    Window window = getWindow();

    // Punch-out video needs SurfaceFlinger to blend this window over the VideoSurfaceView below
    window.setFormat(PixelFormat.TRANSLUCENT);

    // The surface isn't available immediately, so we wait for the callback, store the surface
    // and only then start the loader.
    window.takeSurface(
        new SurfaceHolder.Callback2() {
          @Override
          public void surfaceCreated(SurfaceHolder holder) {
            // ViewRootImpl resets the window format to the theme default when it
            // installs its
            // holder, so the translucent PixelFormat needs to be set again
            holder.setFormat(PixelFormat.TRANSLUCENT);
            MainActivityJni.get().nativeOnSurfaceCreated(holder.getSurface());
            if (!MainActivityJni.get().isLoaderStarted()) {
              // Spawn the loader thread.
              MainActivityJni.get().startLoader();
              // Required for CI test automation to detect browser process initialization.
              Log.i(TAG, "Browser process init succeeded");
            } else {
              // Coming back from background. Reveal and focus only after the new
              // surface is in place
              MainActivityJni.get().nativeSendFocusEvent();
            }
          }

          @Override
          public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {
            Log.i(TAG, "Window surface changed: %dx%d format=%d", width, height, format);
            // TODO(b/532068409): forward this as kSbEventTypeWindowSizeChanged. Ozone
            // already
            // consumes it (PlatformEventSourceStarboard::HandleWindowSizeChangedEvent)
          }

          @Override
          public void surfaceDestroyed(SurfaceHolder holder) {
            // From the SurfaceHolder surfaceDestroyed() callback:
            // "This is called immediately before a surface is being destroyed.
            // After returning from this call, you should no longer try to access
            // this surface.  If you have a rendering thread that directly accesses
            // the surface, you must ensure that thread is no longer touching the
            // Surface before returning from this function."
            //
            // The native side blocks until the engine has released the surface,
            // so nothing touches it after this returns.
            MainActivityJni.get().nativeOnSurfaceDestroyed();
          }

          @Override
          public void surfaceRedrawNeeded(SurfaceHolder holder) {
            // Starboard renders continuously, so there is nothing to redraw on demand.
          }
        });

    mVideoSurfaceView = new VideoSurfaceView(this);
    setContentView(mVideoSurfaceView);

    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
      mBackInvokedCallback = OnBackInvokedHelper.register(this);
    }
  }

  /**
   * Forwards predictive back (OnBackInvokedCallback) to Starboard as a BACK key press, so BACK
   * doesn't finish the Activity. It is isolated in a {@code @RequiresApi(api = 33)} because it's
   * the minimum level required for using the OnBackInvokedCallback to handle predictive back
   * events. The helper class itself is stateless and never instantiated; each registered {@link
   * Callback} lives from MainActivity.onCreate() until MainActivity.onDestroy().
   */
  @RequiresApi(api = 33)
  private static class OnBackInvokedHelper {
    private static final Handler sHandler = new Handler(Looper.getMainLooper());

    // Delay before the ACTION_UP, so the web page's focus manager doesn't see the key-up before
    // a page transition finishes.
    private static final long KEY_UP_DELAY_MS = 100;

    private static final class Callback implements OnBackInvokedCallback {
      private final MainActivity mActivity;
      private Runnable mPendingKeyUp;

      Callback(MainActivity activity) {
        mActivity = activity;
      }

      @Override
      public void onBackInvoked() {
        long lastPhysicalBackKeyTime = mActivity.mLastPhysicalBackKeyTime;
        if (lastPhysicalBackKeyTime != 0
            && SystemClock.uptimeMillis() - lastPhysicalBackKeyTime < PHYSICAL_BACK_KEY_WINDOW_MS) {
          return; // dispatchKeyEvent() already forwards this press.
        }
        // Flush the previous press's ACTION_UP first, so a quick double BACK reaches Starboard
        // as two DOWN/UP pairs instead of DOWN, DOWN, UP, UP.
        if (cancelPendingKeyUp()) {
          mActivity.sendBackKey(KeyEvent.ACTION_UP);
        }
        mActivity.sendBackKey(KeyEvent.ACTION_DOWN);
        mPendingKeyUp =
            () -> {
              mPendingKeyUp = null;
              if (!mActivity.isDestroyed() && !mActivity.isFinishing()) {
                mActivity.sendBackKey(KeyEvent.ACTION_UP);
              }
            };
        sHandler.postDelayed(mPendingKeyUp, KEY_UP_DELAY_MS);
      }

      /** Cancels the pending ACTION_UP, if any. Returns whether one was pending. */
      boolean cancelPendingKeyUp() {
        if (mPendingKeyUp == null) {
          return false;
        }
        sHandler.removeCallbacks(mPendingKeyUp);
        mPendingKeyUp = null;
        return true;
      }
    }

    static Object register(MainActivity activity) {
      Callback callback = new Callback(activity);
      activity
          .getOnBackInvokedDispatcher()
          .registerOnBackInvokedCallback(OnBackInvokedDispatcher.PRIORITY_DEFAULT, callback);
      return callback;
    }

    static void unregister(MainActivity activity, Object callback) {
      Callback cb = (Callback) callback;
      // Drop the pending ACTION_UP so the main looper doesn't keep the destroyed Activity alive.
      cb.cancelPendingKeyUp();
      activity.getOnBackInvokedDispatcher().unregisterOnBackInvokedCallback(cb);
    }
  }

  private void sendBackKey(int action) {
    MainActivityJni.get().nativeSendKeyEvent(KeyEvent.KEYCODE_BACK, action, 0, 0);
  }

  @Override
  protected String[] getArgs() {
    ArrayList<String> args = new ArrayList<>(getLoaderArgs());
    args.addAll(Arrays.asList(super.getArgs()));
    return args.toArray(new String[0]);
  }

  /**
   * Returns the arguments the apk's loader needs, such as the module to load, which modular_apk.gni
   * writes into the manifest meta-data.
   */
  protected List<String> getLoaderArgs() {
    String loaderArgs = getApplicationMetaData().getString(META_DATA_LOADER_ARGS, "").trim();
    if (loaderArgs.isEmpty()) {
      return new ArrayList<>();
    }
    return Arrays.asList(loaderArgs.split("\\s+"));
  }

  /** Returns the application meta-data, or an empty bundle if it cannot be read. */
  private Bundle getApplicationMetaData() {
    try {
      ApplicationInfo info =
          getPackageManager().getApplicationInfo(getPackageName(), PackageManager.GET_META_DATA);
      if (info.metaData != null) {
        return info.metaData;
      }
    } catch (PackageManager.NameNotFoundException e) {
      Log.e(TAG, "Failed to read the application meta-data", e);
    }
    return new Bundle();
  }

  /**
   * Returns {@code args} with a "--link=<deepLink>" entry appended when {@code deepLink} is
   * non-empty, so Application::Run() can thread it to DeepLinkManager on startup. AOSP can't call
   * DeepLinkManager directly here (b/492704919), so this is the cold-start path instead.
   */
  private static String[] getArgsWithDeepLink(String[] args, String deepLink) {
    if (deepLink == null || deepLink.isEmpty()) {
      return args;
    }
    int argsLength = (args == null) ? 0 : args.length;
    String[] argsWithLink = new String[argsLength + 1];
    if (args != null) {
      System.arraycopy(args, 0, argsWithLink, 0, argsLength);
    }
    argsWithLink[argsLength] = "--link=" + deepLink;
    return argsWithLink;
  }

  @Override
  protected void onResume() {
    super.onResume();
    // When the Activity is only partially obscured (a dialog or a translucent Activity on
    // top) Android pauses and resumes it without destroying the surface, so surfaceCreated()
    // never runs and this is the only place the focus event can come from. A resume that lost
    // its surface is focused by surfaceCreated() instead.
    if (MainActivityJni.get().hasSurface()) {
      MainActivityJni.get().nativeSendFocusEvent();
    }
  }

  @Override
  protected void onPause() {
    mLastPhysicalBackKeyTime = 0;
    // Blurred, not concealed, the surface is still alive.
    MainActivityJni.get().nativeSendBlurEvent();
    super.onPause();
  }

  @Override
  protected void onStop() {
    // The app is no longer visible, so freeze it. Starboard first conceals it
    // if surfaceDestroyed() hasn't already done so, which covers stopping
    // without dropping the surface. Coming back, the focus event sent once a
    // surface is available unfreezes and reveals it again.
    MainActivityJni.get().nativeSendFreezeEvent();
    super.onStop();
  }

  @Override
  protected void onDestroy() {
    // The Activity may be destroyed and re-created, for instance on
    // configuration change events. Only tear down the starboard process if
    // the activity is really being closed.
    if (isFinishing()) {
      MainActivityJni.get().nativeSendStopEvent();
    }
    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU && mBackInvokedCallback != null) {
      OnBackInvokedHelper.unregister(this, mBackInvokedCallback);
      mBackInvokedCallback = null;
    }
    super.onDestroy();
  }

  @Override
  public boolean dispatchKeyEvent(KeyEvent event) {
    boolean handled =
        MainActivityJni.get()
            .nativeSendKeyEvent(
                event.getKeyCode(),
                event.getAction(),
                event.getUnicodeChar(),
                event.getMetaState());
    // Only a press Starboard actually received should suppress the predictive back callback.
    // During cold start, before ApplicationAOSP exists, nativeSendKeyEvent() returns false.
    if (handled && event.getKeyCode() == KeyEvent.KEYCODE_BACK) {
      mLastPhysicalBackKeyTime = SystemClock.uptimeMillis();
    }
    return handled || super.dispatchKeyEvent(event);
  }

  @Override
  protected BaseStarboardBridge createStarboardBridge(String[] args, String startDeepLink) {
    Holder<Activity> activityHolder = new Holder<>();
    Holder<Service> serviceHolder = new Holder<>();
    BaseStarboardBridge bridge =
        new StarboardBridge(
            getApplicationContext(), activityHolder, serviceHolder, args, startDeepLink);

    CobaltService.Factory clientLogInfoFactory =
        new ClientLogInfoModule().provideFactory(getApplicationContext());
    bridge.registerCobaltService(clientLogInfoFactory);

    return bridge;
  }
}
