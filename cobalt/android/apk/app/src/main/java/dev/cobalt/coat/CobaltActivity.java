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

import android.content.Intent;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.text.TextUtils;
import android.view.Display;
import android.view.KeyEvent;
import android.view.View;
import android.view.ViewGroup.LayoutParams;
import android.widget.Toast;
import android.window.OnBackInvokedCallback;
import android.window.OnBackInvokedDispatcher;
import androidx.annotation.NonNull;
import androidx.annotation.Nullable;
import androidx.annotation.RequiresApi;
import androidx.annotation.VisibleForTesting;
import dev.cobalt.browser.CobaltContentBrowserClient;
import dev.cobalt.coat.javabridge.CobaltJavaScriptAndroidObject;
import dev.cobalt.coat.javabridge.CobaltJavaScriptInterface;
import dev.cobalt.coat.javabridge.HTMLMediaElementExtension;
import dev.cobalt.features.CobaltFeatureList;
import dev.cobalt.media.AudioOutputManager;
import dev.cobalt.media.MediaCodecCapabilitiesLogger;
import dev.cobalt.media.PerformancePointsMetrics;
import dev.cobalt.media.VideoSurfaceView;
import dev.cobalt.shell.Shell;
import dev.cobalt.shell.ShellManager;
import dev.cobalt.shell.ShellManagerJni;
import dev.cobalt.shell.StartupGuard;
import dev.cobalt.util.DisplayUtil;
import dev.cobalt.util.JavaSwitches;
import dev.cobalt.util.Log;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.HashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.concurrent.atomic.AtomicInteger;
import org.chromium.base.ActivityState;
import org.chromium.base.ApplicationStatus;
import org.chromium.base.BaseSwitches;
import org.chromium.base.CommandLine;
import org.chromium.base.FeatureList;
import org.chromium.base.library_loader.LibraryLoader;
import org.chromium.base.library_loader.LibraryProcessType;
import org.chromium.base.memory.MemoryPressureMonitor;
import org.chromium.base.memory.MemoryPressureUma;
import org.chromium.base.metrics.RecordHistogram;
import org.chromium.content.browser.input.ImeAdapterImpl;
import org.chromium.content_public.browser.BrowserStartupController;
import org.chromium.content_public.browser.DeviceUtils;
import org.chromium.content_public.browser.JavascriptInjector;
import org.chromium.content_public.browser.WebContents;
import org.chromium.net.NetworkChangeNotifier;
import org.chromium.ui.base.ActivityWindowAndroid;
import org.chromium.ui.base.IntentRequestTracker;

/* Abstract activity used by AndroidTV. Extends the base with the Chromium content-shell wiring. */
public abstract class CobaltActivity extends BaseCobaltActivity {
  private static final String META_DATA_ENABLE_SPLASH_SCREEN = "cobalt.ENABLE_SPLASH_SCREEN";
  private static final String META_DATA_ENABLE_FEATURES = "cobalt.ENABLE_FEATURES";
  private static final String YOUTUBE_URL = "https://www.youtube.com/tv";
  private static final String COBALT_USING_ANDROID_OVERLAY = "cobalt-using-android-overlay";

  // How many seconds before the app exits if it fails to land YouTube home page.
  private static final int DEFAULT_HANG_APP_CRASH_TIMEOUT_SECONDS = 120;

  // Maintain the list of JavaScript-exposed objects as a member variable
  // to prevent them from being garbage collected prematurely.
  private final List<CobaltJavaScriptAndroidObject> mJavaScriptAndroidObjectList =
      new ArrayList<>();
  private final Map<String, String> mJavaSwitches = new HashMap<>();

  @SuppressWarnings("unused")
  private CobaltA11yHelper mA11yHelper;

  private ShellManager mShellManager;
  private ActivityWindowAndroid mWindowAndroid;
  private Intent mLastSentIntent;
  private String mStartupUrl;
  private IntentRequestTracker mIntentRequestTracker;
  private Runnable mFreezeRunnable;
  private final Handler mHandler = new Handler(Looper.getMainLooper());

  // Delay between visibility:hidden and the freeze event on NVIDIA Shield, which always freezes
  // with a delay regardless of the CobaltFreezeOnBackground feature.
  private static final long SHIELD_FREEZE_DELAY_MS = 1500L;

  private boolean mIsCobaltUsingAndroidOverlay;

  private NetworkChangeNotifier.ConnectionTypeObserver mNetworkRecoveryObserver;
  private boolean mIsNetworkRecoveryObserverRegistered = false;

  private volatile boolean mHasHiddenSplashScreen = false;

  public boolean hasHiddenSplashScreen() {
    return mHasHiddenSplashScreen;
  }

  private static final long MIN_RETRY_INTERVAL_MS = 1000L;
  private long mLastRetryTimestampMs = 0L;

  private static final String RETRY_PARAM_KEY = "netdialog_retry";
  private static final AtomicInteger sRetryCount = new AtomicInteger(0);

  private String mStartDeepLink;

  private Object mBackInvokedCallback;

  // Tracks if a physical/hardware back button press is currently in progress.
  // On Android 13+ (API >= 33) with predictive back gesture enabled, the OS dispatches physical
  // back button presses as both key events (onKeyDown/onKeyUp) and OnBackInvokedCallback.
  // To prevent double-triggering back navigation in the web application (which maps back keys
  // to Escape), this flag is used by OnBackInvokedCallback to detect physical key presses and
  // bypass simulated key dispatching.
  private boolean mPhysicalBackKeyPressed = false;
  private final DisplayUtil.Listener mDisplayListener =
      new DisplayUtil.Listener() {
        @Override
        public void onDisplayChanged(int displayId) {
          if (displayId == Display.DEFAULT_DISPLAY) {
            checkDisplayState();
          }
        }
      };
  private boolean mWasDisplayOn = true;
  private static boolean sIsMemoryPressureInitialized = false;

  @VisibleForTesting
  static void appendMetaDataArgs(@NonNull List<String> args, @Nullable Bundle metaData) {
    if (metaData == null) {
      return;
    }

    boolean enableSplashScreen = metaData.getBoolean(META_DATA_ENABLE_SPLASH_SCREEN, true);
    if (!enableSplashScreen) {
      args.add("--enable-features=DisableSplashScreen");
    }

    String enableFeatures = metaData.getString(META_DATA_ENABLE_FEATURES);
    if (TextUtils.isEmpty(enableFeatures)) {
      return;
    }

    // CommandLineOverrideHelper will merge this with other --enable-features flags
    // It also accepts semi-colon-separated list of features.
    // https://github.com/youtube/cobalt/blob/6407cbdf6573f0b5fcae4a8fa6f46a3198b3d42b/cobalt/android/apk/app/src/main/java/dev/cobalt/coat/CommandLineOverrideHelper.java#L139-L167
    args.add("--enable-features=" + enableFeatures);
  }

  private void appendIntentArgs(@NonNull List<String> args) {
    if (isReleaseBuild()) {
      return;
    }

    String[] intentArgs = getCommandLineParamsFromIntent(getIntent(), COMMAND_LINE_ARGS_KEY);
    if (intentArgs == null) {
      return;
    }
    Collections.addAll(args, intentArgs);
  }

  @VisibleForTesting
  @NonNull
  List<String> getCommandLineArgs() {
    List<String> args = new ArrayList<>();
    if (isDevelopmentBuild()) {
      args.add("--remote-allow-origins=https://chrome-devtools-frontend.appspot.com");
    }
    appendMetaDataArgs(args, getActivityMetaData());
    JavaSwitches.apply(getJavaSwitches(), args);
    appendIntentArgs(args);
    return args;
  }

  // Initially copied from ContentShellActiviy.java
  protected void createContent(final Bundle savedInstanceState) {
    StartupGuard.getInstance().setStartupMilestone(StartupGuard.JAVA_ACTIVITY_CREATED);

    // Initializing the command line must occur before loading the library.
    if (!CommandLine.isInitialized()) {
      CommandLine.init(null);
      CommandLineOverrideHelper.getFlagOverrides(getCommandLineArgs());
    }
    mIsCobaltUsingAndroidOverlay =
        CommandLine.getInstance().hasSwitch(COBALT_USING_ANDROID_OVERLAY);

    DeviceUtils.updateDeviceSpecificUserAgentSwitch(this);

    // Apply feature params cached by the previous launch that must take effect before native code
    // runs, e.g., the low-end device threshold used by base::SysInfo::IsLowEndDevice(), which is
    // evaluated during library loading, before the FeatureList is initialized.
    CobaltFeatureList.applyCachedValuesBeforeNative();

    StartupGuard.getInstance().setStartupMilestone(StartupGuard.PRE_LIBRARY_LOADER_INIT);
    // This initializes JNI and ends up calling JNI_OnLoad in native code
    LibraryLoader.getInstance().ensureInitialized();
    StartupGuard.getInstance().setStartupMilestone(StartupGuard.POST_LIBRARY_LOADER_INIT);

    // StarboardBridge initialization must happen right after library loading,
    // before Browser/Content module is started. It currently tracks its own JNI state
    // variables, and needs to set up an early copy.

    // TODO(b/374147993): how to handle deeplink in Chrobalt?
    mStartDeepLink = getIntentUrlAsString(getIntent());
    if (mStartDeepLink == null) {
      Log.w(TAG, "startDeepLink cannot be null, set it to empty string.");
      mStartDeepLink = "";
    }

    StartupGuard.getInstance().setStartupMilestone(StartupGuard.PRE_STARBOARD_BRIDGE_INIT);
    if (getStarboardBridge() == null) {
      // Cold start - Instantiate the singleton StarboardBridge.
      RecordHistogram.recordBooleanHistogram("Cobalt.Android.ColdStart", true);
      if (CommandLine.getInstance().hasSwitch(BaseSwitches.USE_CUSTOM_ANDROID_FONTS_XML)) {
        FontUtil.copyFontsXml(getApplicationContext());
      }
      StarboardBridge starboardBridge = createStarboardBridge(getArgs(), mStartDeepLink);
      ((StarboardBridge.HostApplication) getApplication()).setStarboardBridge(starboardBridge);
      starboardBridge.onActivityCreate(this);
    } else {
      // Warm start - Pass the deep link to the running Starboard app.
      if (savedInstanceState == null) {
        RecordHistogram.recordBooleanHistogram("Cobalt.Android.ColdStart", false);
      }
      getStarboardBridge().handleDeepLink(mStartDeepLink);
    }
    StartupGuard.getInstance().setStartupMilestone(StartupGuard.POST_STARBOARD_BRIDGE_INIT);

    mShellManager = new ShellManager(this);
    final boolean listenToActivityState = true;
    mIntentRequestTracker = IntentRequestTracker.createFromActivity(this);
    mWindowAndroid =
        new ActivityWindowAndroid(
            this,
            listenToActivityState,
            mIntentRequestTracker,
            /* insetObserver= */ null,
            /* trackOcclusion= */ false);
    mIntentRequestTracker.restoreInstanceState(savedInstanceState);
    mShellManager.setWindow(mWindowAndroid);
    // Set up the animation placeholder to be the SurfaceView. This disables the
    // SurfaceView's 'hole' clipping during animations that are notified to the window.
    mWindowAndroid.setAnimationPlaceholderView(
        mShellManager.getContentViewRenderView().getAnchorView());
    mA11yHelper =
        new CobaltA11yHelper(this, mShellManager.getContentViewRenderView().getAnchorView());

    maybeRegisterNetworkRecoveryObserver();

    if (mStartupUrl == null || mStartupUrl.isEmpty()) {
      String[] args = getStarboardBridge().getArgs();
      mStartupUrl =
          Arrays.stream(args)
              .filter(line -> line.contains(URL_ARG))
              .findAny()
              .map(arg -> arg.substring(arg.indexOf(URL_ARG) + URL_ARG.length()))
              .orElse(null);
    }

    // META_DATA_APP_URL is configured to be the same as hardcoded YOUTUBE_URL.
    // If the app is used to start other web applications e.g google.com, because there will have no
    // Kabuki web application code to call h5vcc.system.HideSplashScreen().
    // We should disarm Startup Guard now.
    if (TextUtils.isEmpty(mStartupUrl) || !mStartupUrl.startsWith(YOUTUBE_URL)) {
      Log.i(TAG, "Non-Youtube startup URL detected.");
      StartupGuard.getInstance().disarm();
    }

    StartupGuard.getInstance().setStartupMilestone(StartupGuard.ACTIVITY_WINDOW_CONFIGURED);
    // TODO(b/377025559): Bring back WebTests launch capability
    if (useStarboardLifeCycle()) {
      AppEventBridge.handleStartEvent(
          getStarboardBridge().getArgs(), mStartDeepLink, mTimeInNanoseconds / 1000L);
      // NOTE: This log message is hard-coded in smoke tests to detect browser startup success.
      // See ManekiBaseDeviceUtil.CHROBALT_BROWSER_READY_REGEX in the internal test suite.
      Log.i(TAG, "Browser process init succeeded");

      if (isDestroyed() || isFinishing()) {
        Log.w(TAG, "Activity is finishing or destroyed; skipping finishInitialization.");
        return;
      }
      finishInitialization(savedInstanceState);
    } else {
      BrowserStartupController.getInstance()
          .startBrowserProcessesAsync(
              LibraryProcessType.PROCESS_BROWSER,
              false, // Do not start a separate GPU process
              // TODO(b/377025565): Figure out what this means
              false, // Do not start in "minimal" or paused mode
              new BrowserStartupController.StartupCallback() {
                @Override
                public void onSuccess() {
                  // NOTE: This log message is hard-coded in smoke tests to detect browser startup
                  // success.
                  // See ManekiBaseDeviceUtil.CHROBALT_BROWSER_READY_REGEX in the internal test
                  // suite.
                  Log.i(TAG, "Browser process init succeeded");

                  if (isDestroyed() || isFinishing()) {
                    Log.w(
                        TAG, "Activity is finishing or destroyed; skipping finishInitialization.");
                    return;
                  }

                  finishInitialization(savedInstanceState);
                  getStarboardBridge().measureAppStartTimestamp();
                }

                @Override
                public void onFailure() {
                  Log.e(TAG, "Browser process init failed");
                  initializationFailed();
                }
              });
    }
  }

  // Initially copied from ContentShellActiviy.java
  private void finishInitialization(Bundle savedInstanceState) {

    // Initialize the platform's AudioSinkImpl. This is called here as this must come after the
    // browser client's feature list and field trials are initialized. The feature list and field
    // trials are initialized in CobaltContentBrowserClient::CreateFeatureListAndFieldTrials().
    getStarboardBridge().initializePlatformAudioSink();

    // Persist feature params (from Finch or --enable-features) for the next launch, see
    // CobaltFeatureList.applyCachedValuesBeforeNative(). Like the call above, this must come after
    // CobaltContentBrowserClient::CreateFeatureListAndFieldTrials().
    CobaltFeatureList.cacheNativeValues();

    // Load an empty page to let shell create WebContents. Override Shell.java's
    // onWebContentsReady()
    // to only continue with initializeJavaBridge() and setting the webContents once it's confirmed
    // that the webContents are correctly created not null.
    mShellManager.launchShell(
        "",
        mStartDeepLink,
        new Shell.OnWebContentsReadyListener() {
          @Override
          public void onWebContentsReady() {
            // Inject JavaBridge objects to the WebContents.
            initializeJavaBridge();
            getStarboardBridge().setWebContents(getActiveWebContents());

            // Load the `url` with the same shell we created above.
            mStartupUrl = ShellManagerJni.get().appendMigrationStatus(mStartupUrl);
            Log.i(TAG, "shellManager load url:" + mStartupUrl);
            mShellManager.getActiveShell().loadUrl(mStartupUrl);

            // Load splash screen.
            mShellManager.getActiveShell().loadSplashScreenWebContents();
          }
        });
  }

  // Initially copied from ContentShellActiviy.java
  private void initializationFailed() {
    Log.e(TAG, "ContentView initialization failed.");
    Toast.makeText(
            CobaltActivity.this, R.string.browser_process_initialization_failed, Toast.LENGTH_SHORT)
        .show();
    finish();
  }

  protected boolean dispatchKeyEventToIme(int keyCode, int action) {
    ImeAdapterImpl imeAdapter = getImeAdapterImpl();
    if (imeAdapter == null) {
      return false;
    }

    // |KeyEvent| needs to be created with |downTime| and |eventTime| set. If they are not set the
    // app closes.
    long eventTime = SystemClock.uptimeMillis();
    return imeAdapter.dispatchKeyEvent(new KeyEvent(eventTime, eventTime, action, keyCode, 0));
  }

  @Override
  public boolean onKeyDown(int keyCode, KeyEvent event) {
    if (keyCode == KeyEvent.KEYCODE_BACK) {
      mPhysicalBackKeyPressed = true;
    }
    // Gamepad buttons and certain partner-handled keys should bypass IME. The IME incorrectly
    // consumes the events as VKEY_UNKNOWN and prevent proper handling by the OS.
    if (KeyEvent.isGamepadButton(keyCode) || KeyboardUtils.isPartnerFallbackKey(keyCode)) {
      return super.onKeyDown(keyCode, event);
    }
    return dispatchKeyEventToIme(keyCode, KeyEvent.ACTION_DOWN) || super.onKeyDown(keyCode, event);
  }

  @Override
  public boolean onKeyUp(int keyCode, KeyEvent event) {
    if (KeyEvent.isGamepadButton(keyCode) || KeyboardUtils.isPartnerFallbackKey(keyCode)) {
      return super.onKeyUp(keyCode, event);
    }
    if (keyCode == KeyEvent.KEYCODE_BACK) {
      mPhysicalBackKeyPressed = false;
    }
    return dispatchKeyEventToIme(keyCode, KeyEvent.ACTION_UP) || super.onKeyUp(keyCode, event);
  }

  // Initially copied from ContentShellActiviy.java
  @Override
  public void onActivityResult(int requestCode, int resultCode, Intent data) {
    super.onActivityResult(requestCode, resultCode, data);
    mIntentRequestTracker.onActivityResult(requestCode, resultCode, data);
  }

  // Initially copied from ContentShellActiviy.java
  @Override
  public void startActivity(Intent i) {
    mLastSentIntent = i;
    super.startActivity(i);
  }

  public Intent getLastSentIntent() {
    return mLastSentIntent;
  }

  /**
   * @return The {@link ShellManager} configured for the activity or null if it has not been created
   *     yet.
   */
  public ShellManager getShellManager() {
    return mShellManager;
  }

  /**
   * @return The currently visible {@link Shell} or null if one is not showing.
   */
  public Shell getActiveShell() {
    return mShellManager != null ? mShellManager.getActiveShell() : null;
  }

  /**
   * @return The {@link WebContents} owned by the currently visible {@link Shell} or null if one is
   *     not showing.
   */
  @Nullable
  public WebContents getActiveWebContents() {
    Shell shell = getActiveShell();
    return shell != null ? shell.getWebContents() : null;
  }

  @Nullable
  protected ImeAdapterImpl getImeAdapterImpl() {
    WebContents webContents = getActiveWebContents();
    return webContents != null ? ImeAdapterImpl.fromWebContents(webContents) : null;
  }

  @VisibleForTesting
  void setupStartupGuard() {
    StartupGuard.getInstance()
        .setObserver(
            new StartupGuard.Observer() {
              @Override
              public void onMilestoneReached(int milestone) {
                CobaltProcessStateSummary.onStartupMilestoneReached(
                    milestone,
                    StartupGuard.getInstance().getStartupStatus(),
                    StartupGuard.getInstance().isArmed());
              }

              @Override
              public void onArmedChanged(boolean armed) {
                CobaltProcessStateSummary.onStartupGuardArmedChanged(
                    armed, StartupGuard.getInstance().getStartupStatus());
              }
            });
    Map<String, String> switches = getJavaSwitches();
    if (switches.containsKey(JavaSwitches.DISABLE_STARTUP_GUARD)) {
      Log.i(TAG, "StartupGuard is disabled by Java switch.");
      return;
    }

    long timeout = DEFAULT_HANG_APP_CRASH_TIMEOUT_SECONDS;
    // DISABLE_STARTUP_GUARD above is honored even in crash-streak safe mode, since disabling the
    // watchdog cannot cause crashes. A custom interval can (e.g. one that is too short kills every
    // launch), so ignore it in safe mode and use the default timeout.
    String intervalStr =
        JavaSwitches.shouldApplyExperimentConfigs()
            ? switches.get(JavaSwitches.STARTUP_GUARD_INTERVAL_IN_SECONDS)
            : null;
    if (intervalStr != null) {
      try {
        long parsedTimeout = Long.parseLong(intervalStr);
        if (parsedTimeout > 0) {
          timeout = parsedTimeout;
        } else {
          Log.w(TAG, "Invalid StartupGuard interval (must be positive): " + intervalStr);
        }
      } catch (NumberFormatException e) {
        Log.w(TAG, "Invalid StartupGuard interval string: " + intervalStr);
      }
    }
    Log.i(TAG, "Arming StartupGuard with " + timeout + " second timeout.");
    StartupGuard.getInstance()
        .setPreCrashHook(
            () ->
                CobaltProcessStateSummary.setStartupGuardTriggeredKill(
                    StartupGuard.getInstance().getStartupStatus(),
                    StartupGuard.getInstance().getHighestMilestone()));
    StartupGuard.getInstance().scheduleCrash(timeout);
  }

  @Override
  protected void onCreate(Bundle savedInstanceState) {
    super.onCreate(savedInstanceState);

    setupStartupGuard();
    createContent(savedInstanceState);

    NetworkChangeNotifier.init();
    NetworkChangeNotifier.setAutoDetectConnectivityState(true);
    if (!sIsMemoryPressureInitialized) {
      MemoryPressureUma.initializeForBrowser();
      MemoryPressureMonitor.INSTANCE.registerComponentCallbacks();
      sIsMemoryPressureInitialized = true;
    }

    if (!mIsCobaltUsingAndroidOverlay) {
      mVideoSurfaceView = new VideoSurfaceView(this);
      addContentView(
          mVideoSurfaceView,
          new LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.MATCH_PARENT));
    } else {
      Log.i(TAG, "Do not create VideoSurfaceView.");
    }
    StartupGuard.getInstance().setStartupMilestone(StartupGuard.POST_ACTIVITY_ON_CREATE);

    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
      mBackInvokedCallback = OnBackInvokedHelper.register(this);
    }
  }

  /**
   * Initializes the Java Bridge to allow communication between Java and JavaScript. This method
   * injects Java objects into the WebView and loads corresponding JavaScript code.
   */
  private void initializeJavaBridge() {
    Log.i(TAG, "initializeJavaBridge");

    WebContents webContents = getActiveWebContents();
    if (webContents == null) {
      throw new RuntimeException(
          "webContents is null in initializeJavaBridge. This should never happen.");
    }

    // --- Initialize the Java Bridge ---

    // 1. Gather all Java objects that need to be exposed to JavaScript.
    // TODO(b/379701165): consider to refine the way to add JavaScript interfaces.
    mJavaScriptAndroidObjectList.add(new HTMLMediaElementExtension(this));

    // 2. Use JavascriptInjector to inject Java objects into the WebContents.
    //    This makes the annotated methods in these objects accessible from JavaScript.
    JavascriptInjector javascriptInjector = JavascriptInjector.fromWebContents(webContents);

    javascriptInjector.setAllowInspection(true);
    for (CobaltJavaScriptAndroidObject javascriptAndroidObject : mJavaScriptAndroidObjectList) {
      Log.d(
          TAG,
          "Add JavaScriptAndroidObject:" + javascriptAndroidObject.getJavaScriptInterfaceName());
      javascriptInjector.addPossiblyUnsafeInterface(
          javascriptAndroidObject,
          javascriptAndroidObject.getJavaScriptInterfaceName(),
          CobaltJavaScriptInterface.class,
          // An empty allowlist matches no origin at all, which silently disables every
          // injected Java object. "*" restores the pre-M138 behaviour of allowing all
          // origins.
          // TODO(b/543808733): consider a stricter allowlist than "*".
          /* originAllowlist= */ List.of("*"));
    }
  }

  /**
   * Instantiates the StarboardBridge. Apps not supporting sign-in should inject an instance of
   * NoopUserAuthorizer. Apps may subclass StarboardBridge if they need to override anything.
   */
  protected abstract StarboardBridge createStarboardBridge(String[] args, String startDeepLink);

  @Override
  protected StarboardBridge getStarboardBridge() {
    return ((StarboardBridge.HostApplication) getApplication()).getStarboardBridge();
  }

  @Override
  protected void onStart() {
    StartupGuard.getInstance().setStartupMilestone(StartupGuard.PRE_ACTIVITY_ON_START);
    if (isDevelopmentBuild()) {
      getStarboardBridge().getAudioOutputManager().dumpAllOutputDevices();
      MediaCodecCapabilitiesLogger.dumpAllDecoders();
    }
    PerformancePointsMetrics.maybeRecordAsync();
    if (mIsCobaltUsingAndroidOverlay) {
      Log.i(TAG, "Use AndroidOverlay for Video SurfaceView.");
    }

    DisplayUtil.cacheDefaultDisplay(this);
    DisplayUtil.addDisplayListener(this);
    AudioOutputManager.addAudioDeviceListener(this);

    if (isNvidiaShield()) {
      mWasDisplayOn = isDisplayOn();
      registerDisplayListener();
    }

    super.onStart();

    // Cancel any freeze that was queued in onStop() but has not fired yet (e.g. the app was
    // brought back to the foreground within the delay).
    cancelPendingFreeze();

    if (useStarboardLifeCycle()) {
      AppEventBridge.handleRevealEvent(System.nanoTime() / 1000L);
    } else {
      WebContents webContents = getActiveWebContents();
      if (webContents != null && shouldFreezeOnBackground()) {
        // document.onresume event
        webContents.onResume();
      }
      // visibility:visible event
      if (isNvidiaShield()) {
        updateShellActivityVisible(mWasDisplayOn);
      } else {
        updateShellActivityVisible(true);
      }
    }
    MemoryPressureMonitor.INSTANCE.enablePolling(false);

    StartupGuard.getInstance().setStartupMilestone(StartupGuard.POST_ACTIVITY_ON_START);
  }

  private List<android.view.SurfaceView> getAllSurfaceViews(View root) {
    List<android.view.SurfaceView> result = new ArrayList<>();
    if (root instanceof android.view.SurfaceView) {
      result.add((android.view.SurfaceView) root);
    }
    if (root instanceof android.view.ViewGroup) {
      android.view.ViewGroup group = (android.view.ViewGroup) root;
      for (int i = 0; i < group.getChildCount(); i++) {
        result.addAll(getAllSurfaceViews(group.getChildAt(i)));
      }
    }
    return result;
  }

  @RequiresApi(Build.VERSION_CODES.Q)
  private void makeUiSurfaceTransparent() {
    if (getWindow() == null) {
      return;
    }
    View decorView = getWindow().getDecorView();
    if (decorView == null) {
      return;
    }

    try {
      List<android.view.SurfaceView> surfaceViews = getAllSurfaceViews(decorView);
      if (surfaceViews.isEmpty()) {
        Log.i(TAG, "[SurfaceControl-Fix] No SurfaceView handles found under DecorView");
        return;
      }

      android.view.SurfaceControl.Transaction transaction =
          new android.view.SurfaceControl.Transaction();
      int clearedCount = 0;
      for (android.view.SurfaceView sv : surfaceViews) {
        if (sv == mVideoSurfaceView) {
          continue;
        }
        android.view.SurfaceControl sc = sv.getSurfaceControl();
        if (sc == null || !sc.isValid()) {
          continue;
        }

        transaction.setAlpha(sc, 0.0f);
        clearedCount++;
      }

      if (clearedCount == 0) {
        Log.i(TAG, "[SurfaceControl-Fix] No valid SurfaceControl handles found under DecorView");
        return;
      }

      transaction.apply();
      Log.i(
          TAG,
          "[SurfaceControl-Fix] Applied synchronous alpha=0.0f on UI Surfaces: count="
              + clearedCount);
    } catch (Exception e) {
      Log.w(TAG, "[SurfaceControl-Fix] Failed to set SurfaceControl alpha: " + e.getMessage());
    }
  }

  @Override
  protected void onPause() {
    Log.i(TAG, "[SurfaceControl-Fix] onPause");

    mPhysicalBackKeyPressed = false;
    if (useStarboardLifeCycle()) {
      AppEventBridge.handleBlurEvent(System.nanoTime() / 1000L);
    } else {
      CobaltContentBrowserClient.dispatchBlur();
    }
    super.onPause();

    // Make the old SurfaceView's hardware surface transparent to ensure that,
    // even if it becomes orphaned, it does not block the new video surface.
    // We can use this workaround starting in Android 10, which introduced public SurfaceControl
    // access.
    // Android 12+ (API 31+) uses BLAST sync, making this manual transaction unnecessary.
    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q
        && Build.VERSION.SDK_INT < Build.VERSION_CODES.S) {
      makeUiSurfaceTransparent();
    }
  }

  @Override
  protected void onStop() {
    long stopTimestamp = System.nanoTime() / 1000L;
    if (isNvidiaShield()) {
      unregisterDisplayListener();
    }
    DisplayUtil.removeDisplayListener(this);
    AudioOutputManager.removeAudioDeviceListener(this);
    super.onStop();

    if (useStarboardLifeCycle()) {
      // Going to the background is Conceal in the Starboard lifecycle (see
      // cobalt/doc/lifecycle.md). Freeze there is a blocking transition that releases SbPlayer and
      // flushes storage ahead of a process suspend, so it is deliberately not driven by
      // CobaltFreezeOnBackground, which only controls the lightweight page freeze below.
      AppEventBridge.handleConcealEvent(stopTimestamp);
    } else {
      // visibility:hidden event
      updateShellActivityVisible(false);
      WebContents webContents = getActiveWebContents();
      if (webContents != null && shouldFreezeOnBackground()) {
        long delayMs = getFreezeOnBackgroundDelayMs();
        if (delayMs > 0) {
          scheduleFreeze(delayMs);
        } else {
          // Fire freeze event immediately.
          webContents.onFreeze();
        }
      }
    }

    // Persist pending cookie and DOM storage writes so they are not lost if the
    // process is killed while the app is in the background.
    CobaltContentBrowserClient.flushCookiesAndLocalStorage();

    MemoryPressureMonitor.INSTANCE.disablePolling();
  }

  @Override
  protected void onResume() {
    super.onResume();
    StartupGuard.getInstance().setStartupMilestone(StartupGuard.PRE_ACTIVITY_ON_RESUME);
    checkAndRetryOnNetworkOnline();
    View rootView = getWindow().getDecorView().getRootView();
    if (rootView != null && rootView.isAttachedToWindow() && !rootView.hasFocus()) {
      rootView.requestFocus();
      Log.i(TAG, "Request focus on the root view on resume.");
    }
    if (useStarboardLifeCycle()) {
      AppEventBridge.handleFocusEvent(System.nanoTime() / 1000L);
    } else {
      CobaltContentBrowserClient.dispatchFocus();
    }
    StartupGuard.getInstance().setStartupMilestone(StartupGuard.POST_ACTIVITY_ON_RESUME);
  }

  @Override
  protected void onDestroy() {
    unregisterNetworkRecoveryObserver();
    if (isNvidiaShield()) {
      unregisterDisplayListener();
    }
    cancelPendingFreeze();
    if (mShellManager != null) {
      mShellManager.destroy();
    }
    if (mWindowAndroid != null) {
      mWindowAndroid.destroy();
    }
    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
      OnBackInvokedHelper.unregister(this, mBackInvokedCallback);
      mBackInvokedCallback = null;
    }
    super.onDestroy();
  }

  public void onSplashScreenHidden() {
    mHasHiddenSplashScreen = true;
    unregisterNetworkRecoveryObserver();
  }

  public void onPrimaryMainFrameNavigationStarted() {
    mHasHiddenSplashScreen = false;
    maybeRegisterNetworkRecoveryObserver();
  }

  private void maybeRegisterNetworkRecoveryObserver() {
    if (mIsNetworkRecoveryObserverRegistered || mHasHiddenSplashScreen) {
      return;
    }
    if (mNetworkRecoveryObserver == null) {
      mNetworkRecoveryObserver =
          new NetworkChangeNotifier.ConnectionTypeObserver() {
            @Override
            public void onConnectionTypeChanged(int connectionType) {
              checkAndRetryOnNetworkOnline();
            }
          };
    }
    NetworkChangeNotifier.init();
    NetworkChangeNotifier.addConnectionTypeObserver(mNetworkRecoveryObserver);
    mIsNetworkRecoveryObserverRegistered = true;
  }

  private void unregisterNetworkRecoveryObserver() {
    if (!mIsNetworkRecoveryObserverRegistered || mNetworkRecoveryObserver == null) {
      return;
    }
    mIsNetworkRecoveryObserverRegistered = false;
    NetworkChangeNotifier.removeConnectionTypeObserver(mNetworkRecoveryObserver);
  }

  /**
   * Retries the startup URL load once the device is back online, if that load failed and hasn't
   * been retried yet. Called on connection-type changes and on resume; does nothing unless the
   * network error dialog has been raised and the activity is resumed.
   */
  public void checkAndRetryOnNetworkOnline() {
    if (mHasHiddenSplashScreen) {
      unregisterNetworkRecoveryObserver();
      return;
    }
    StarboardBridge bridge = getStarboardBridge();
    PlatformError platformError = bridge != null ? bridge.getPlatformError() : null;
    if (platformError == null || !platformError.isRetryPending()) {
      return;
    }
    // Only retry while the activity is resumed. NetworkChangeNotifier re-registers its
    // connectivity callback as soon as ApplicationStatus sees an activity become visible, so a
    // change that happened while the app was in the background is reported from inside
    // super.onStart(), before the WebContents is shown; a load started there leaves the app on a
    // blank page (b/576591970). onResume() retries instead.
    if (ApplicationStatus.getStateForActivity(this) != ActivityState.RESUMED) {
      return;
    }
    if (!NetworkChangeNotifier.isOnline()) {
      return;
    }
    WebContents webContents = getActiveWebContents();
    if (webContents != null && webContents.isLoading()) {
      return;
    }

    long now = SystemClock.elapsedRealtime();
    if (now - mLastRetryTimestampMs < MIN_RETRY_INTERVAL_MS) {
      // Avoid Network Flapping Retry Storms
      return;
    }
    mLastRetryTimestampMs = now;

    Log.i(TAG, "Network is online and platform error is active; retrying URL load.");
    platformError.retry();
  }

  /** Performs reload of the target/current URL or active WebContents. */
  public void reloadUrl(@Nullable String targetUrl) {
    if (Looper.myLooper() != Looper.getMainLooper()) {
      mHandler.post(() -> reloadUrl(targetUrl));
      return;
    }

    WebContents webContents = getActiveWebContents();
    String currentUrl = targetUrl != null ? targetUrl : "";
    if (currentUrl.isEmpty() && webContents != null && webContents.getVisibleUrl() != null) {
      Log.i(TAG, "No URL provided, using visible URL");
      currentUrl = webContents.getVisibleUrl().getSpec();
    }

    if ((currentUrl.isEmpty() || "about:blank".equals(currentUrl))
        && !TextUtils.isEmpty(mStartupUrl)) {
      Log.i(TAG, "URL is blank or empty, falling back to startup URL: " + mStartupUrl);
      currentUrl = mStartupUrl;
    }

    int retryCount = sRetryCount.incrementAndGet();

    if (currentUrl.isEmpty()) {
      if (webContents != null) {
        Log.i(TAG, "Visible URL and fallback URL are empty, reloading without adding retry param");
        webContents.getNavigationController().reload(/* checkForRepost= */ true);
      }
    } else {
      if (getActiveShell() != null) {
        getActiveShell().loadUrl(addRetryUrlParam(currentUrl, retryCount));
      }
    }
  }

  /**
   * Adds a retry param to the URL if not already present to differentiate bootstrap requests that
   * originate from a network dialog retry. Note: Uri.Builder handles appending query parameters
   * before the fragment (hash) correctly.
   */
  @VisibleForTesting
  static String addRetryUrlParam(String url, int count) {
    Uri parsedUri = Uri.parse(url);
    if (!parsedUri.isHierarchical()) {
      return url;
    }
    Uri.Builder uriBuilder = parsedUri.buildUpon();

    uriBuilder.query(null);
    boolean retryParamAdded = false;

    for (String key : parsedUri.getQueryParameterNames()) {
      if (RETRY_PARAM_KEY.equals(key)) {
        if (!retryParamAdded) {
          uriBuilder.appendQueryParameter(key, String.valueOf(count));
          retryParamAdded = true;
        }
      } else {
        for (String value : parsedUri.getQueryParameters(key)) {
          uriBuilder.appendQueryParameter(key, value);
        }
      }
    }

    if (!retryParamAdded) {
      uriBuilder.appendQueryParameter(RETRY_PARAM_KEY, String.valueOf(count));
    }

    String result = uriBuilder.build().toString();
    Log.i(TAG, "Reloading URL with retry param: " + result);
    return result;
  }

  @VisibleForTesting
  static void resetRetryCount() {
    sRetryCount.set(0);
  }

  /** Overridden by Kimono to provide specific Java switch configurations. */
  protected Map<String, String> getJavaSwitches() {
    return this.mJavaSwitches;
  }

  /**
   * Returns whether the Starboard lifecycle is in use.
   *
   * <p>Reads only the command-line switch, which C++ sets from the USE_STARBOARD_LIFECYCLE Java
   * switch. Do not read the Java switch key directly: in crash-streak safe mode the key is still
   * present but no experiment switches are applied, so native starts with the default lifecycle.
   * Driving the Starboard lifecycle from Java in that state crashes the browser on every launch.
   * All callers run after the native library is loaded, when CommandLine is native-backed.
   */
  @Override
  public boolean useStarboardLifeCycle() {
    return CommandLine.isInitialized()
        && CommandLine.getInstance().hasSwitch(JavaSwitches.USE_STARBOARD_LIFECYCLE_SWITCH);
  }

  /**
   * Returns whether the CobaltFreezeOnBackground Finch feature is enabled. Finch state lives in
   * native, so this is false until the native library and base::FeatureList are initialized.
   */
  @VisibleForTesting
  protected boolean isFreezeOnBackgroundFeatureEnabled() {
    return FeatureList.isNativeInitialized()
        && CobaltContentBrowserClient.isFreezeOnBackgroundEnabled();
  }

  /**
   * Returns whether the CobaltFlushStorageOnFreeze Finch feature is enabled. Finch state lives in
   * native, so this is false until the native library and base::FeatureList are initialized.
   */
  @VisibleForTesting
  protected boolean isFlushStorageOnFreezeFeatureEnabled() {
    return FeatureList.isNativeInitialized()
        && CobaltContentBrowserClient.isFlushStorageOnFreezeEnabled();
  }

  /**
   * Returns whether the web app should receive a freeze event when the Activity is stopped. NVIDIA
   * Shield always freezes (see {@link #SHIELD_FREEZE_DELAY_MS}); every other device follows the
   * CobaltFreezeOnBackground Finch feature.
   */
  @VisibleForTesting
  protected boolean shouldFreezeOnBackground() {
    return isNvidiaShield() || isFreezeOnBackgroundFeatureEnabled();
  }

  /**
   * Returns the delay in milliseconds between the hidden/conceal event and the freeze event. NVIDIA
   * Shield always uses {@link #SHIELD_FREEZE_DELAY_MS} and ignores the Finch param; other devices
   * use CobaltFreezeOnBackground_delay_ms, or 0 when the feature is disabled.
   */
  @VisibleForTesting
  protected long getFreezeOnBackgroundDelayMs() {
    if (isNvidiaShield()) {
      return SHIELD_FREEZE_DELAY_MS;
    }
    if (!isFreezeOnBackgroundFeatureEnabled()) {
      return 0L;
    }
    return Math.max(0, CobaltContentBrowserClient.getFreezeOnBackgroundDelayMs());
  }

  /** Queues the document freeze to run after {@code delayMs}, replacing any pending freeze. */
  private void scheduleFreeze(long delayMs) {
    cancelPendingFreeze();
    mFreezeRunnable =
        () -> {
          mFreezeRunnable = null;
          freezeActiveWebContents();
        };
    mHandler.postDelayed(mFreezeRunnable, delayMs);
  }

  /** Cancels a freeze queued by {@link #scheduleFreeze} that has not fired yet, if any. */
  private void cancelPendingFreeze() {
    if (mFreezeRunnable != null) {
      mHandler.removeCallbacks(mFreezeRunnable);
      mFreezeRunnable = null;
    }
  }

  /** Dispatches the document freeze event to the active WebContents, if there still is one. */
  private void freezeActiveWebContents() {
    WebContents webContents = getActiveWebContents();
    if (isFlushStorageOnFreezeFeatureEnabled()) {
      CobaltContentBrowserClient.freezeAndFlushCookiesAndLocalStorage(webContents);
      return;
    }
    if (webContents != null) {
      webContents.onFreeze();
    }
  }

  @Override
  public void onRequestPermissionsResult(
      int requestCode, String[] permissions, int[] grantResults) {
    getStarboardBridge().onRequestPermissionsResult(requestCode, permissions, grantResults);
  }

  public void evaluateJavaScript(String jsCode) {
    // evaluateJavaScript must run on UI thread.
    runOnUiThread(
        new Runnable() {
          @Override
          public void run() {
            WebContents webContents = getActiveWebContents();
            if (webContents != null) {
              webContents.evaluateJavaScript(jsCode, null);
            }
          }
        });
  }

  private void updateShellActivityVisible(boolean isVisible) {
    if (mShellManager != null) {
      mShellManager.onActivityVisible(isVisible);
    }
  }

  @VisibleForTesting
  protected boolean isNvidiaShield() {
    return "NVIDIA".equalsIgnoreCase(Build.MANUFACTURER)
        || "NVIDIA".equalsIgnoreCase(Build.BRAND)
        || (Build.MODEL != null && Build.MODEL.toLowerCase(Locale.US).contains("shield"));
  }

  private boolean isDisplayOn() {
    Display defaultDisplay = DisplayUtil.getDefaultDisplay();
    if (defaultDisplay == null) {
      DisplayUtil.cacheDefaultDisplay(this);
      defaultDisplay = DisplayUtil.getDefaultDisplay();
    }
    if (defaultDisplay == null) {
      // Fail-safe: assume display is ON if we cannot query it
      return true;
    }
    int state = defaultDisplay.getState();
    // If the state is unknown, we fail-safe to true (display ON) to prevent
    // rendering freezes or black screens on devices that do not report display state correctly.
    return state == Display.STATE_ON || state == Display.STATE_UNKNOWN;
  }

  private void checkDisplayState() {
    boolean isDisplayOn = isDisplayOn();
    if (isDisplayOn != mWasDisplayOn) {
      mWasDisplayOn = isDisplayOn;
      Log.i(TAG, "Display state changed: isDisplayOn = " + isDisplayOn);
      if (!useStarboardLifeCycle()) {
        updateShellActivityVisible(isDisplayOn);
      }
    }
  }

  private void registerDisplayListener() {
    DisplayUtil.registerListener(mDisplayListener);
  }

  private void unregisterDisplayListener() {
    DisplayUtil.unregisterListener(mDisplayListener);
  }

  @RequiresApi(api = 33)
  private static class OnBackInvokedHelper {
    private static final Handler sHandler = new Handler(Looper.getMainLooper());

    static Object register(final CobaltActivity activity) {
      OnBackInvokedCallback callback =
          new OnBackInvokedCallback() {
            @Override
            public void onBackInvoked() {
              if (activity.mPhysicalBackKeyPressed) {
                return; // Bypassed: physical key events are already driving this navigation
              }

              // 1. Dispatch keydown to initiate navigation immediately.
              activity.dispatchKeyEventToIme(KeyEvent.KEYCODE_BACK, KeyEvent.ACTION_DOWN);

              // 2. Simulate physical key release with a 100ms delay.
              // This mimics natural user latency and prevents the web page's focus manager
              // from receiving 'keyup' prematurely during asynchronous page transitions
              // (which would otherwise disrupt cursor/spatial navigation focus restoration).
              sHandler.postDelayed(
                  new Runnable() {
                    @Override
                    public void run() {
                      if (activity.isDestroyed() || activity.isFinishing()) {
                        return; // Avoid memory leaks or dispatching keyup to a destroyed activity
                      }
                      activity.dispatchKeyEventToIme(KeyEvent.KEYCODE_BACK, KeyEvent.ACTION_UP);
                    }
                  },
                  100);
            }
          };
      activity
          .getOnBackInvokedDispatcher()
          .registerOnBackInvokedCallback(OnBackInvokedDispatcher.PRIORITY_DEFAULT, callback);
      return callback;
    }

    static void unregister(CobaltActivity activity, Object callback) {
      if (callback instanceof OnBackInvokedCallback) {
        activity
            .getOnBackInvokedDispatcher()
            .unregisterOnBackInvokedCallback((OnBackInvokedCallback) callback);
      }
    }
  }
}
