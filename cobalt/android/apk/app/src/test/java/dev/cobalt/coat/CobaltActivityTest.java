// Copyright 2024 The Cobalt Authors. All Rights Reserved.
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

import static org.junit.Assert.assertArrayEquals;
import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertThrows;
import static org.junit.Assert.assertTrue;
import static org.mockito.ArgumentMatchers.any;
import static org.mockito.ArgumentMatchers.argThat;
import static org.mockito.Mockito.doCallRealMethod;
import static org.mockito.Mockito.mock;
import static org.mockito.Mockito.never;
import static org.mockito.Mockito.times;
import static org.mockito.Mockito.verify;
import static org.mockito.Mockito.when;

import android.content.Intent;
import android.os.Bundle;
import android.view.KeyEvent;
import dev.cobalt.browser.CobaltContentBrowserClient;
import dev.cobalt.browser.CobaltContentBrowserClientJni;
import dev.cobalt.media.AudioOutputManager;
import dev.cobalt.media.AudioOutputManagerJni;
import dev.cobalt.shell.StartupGuard;
import dev.cobalt.util.AndroidTvFlags;
import dev.cobalt.util.DisplayUtil;
import dev.cobalt.util.DisplayUtilJni;
import dev.cobalt.util.JavaSwitches;
import java.time.Duration;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.concurrent.TimeUnit;
import org.chromium.base.ActivityState;
import org.chromium.base.ApplicationStatus;
import org.chromium.base.CommandLine;
import org.chromium.base.ContextUtils;
import org.chromium.content.browser.input.ImeAdapterImpl;
import org.chromium.net.NetworkChangeNotifier;
import org.junit.After;
import org.junit.Before;
import org.junit.Ignore;
import org.junit.Test;
import org.junit.runner.RunWith;
import org.robolectric.Robolectric;
import org.robolectric.RobolectricTestRunner;
import org.robolectric.RuntimeEnvironment;
import org.robolectric.android.controller.ActivityController;
import org.robolectric.shadows.ShadowLooper;
import org.robolectric.shadows.ShadowSystemClock;

/** CobaltActivityTest. */
@RunWith(RobolectricTestRunner.class)
public class CobaltActivityTest {
  public ImeAdapterImpl createImeAdapterImplForRemapTests() {
    ImeAdapterImpl mockImeAdapterImpl = mock(ImeAdapterImpl.class);
    when(mockImeAdapterImpl.dispatchKeyEvent(any())).thenReturn(true);
    return mockImeAdapterImpl;
  }

  public CobaltActivity createActivityForRemapTests(ImeAdapterImpl imeAdapterImpl) {
    CobaltActivity cobaltActivity =
        new CobaltActivity() {
          @Override
          protected ImeAdapterImpl getImeAdapterImpl() {
            return imeAdapterImpl;
          }

          @Override
          protected StarboardBridge createStarboardBridge(String[] args, String startDeepLink) {
            return null;
          }
        };
    return cobaltActivity;
  }

  public CobaltActivity createActivityForCommandLineTests(
      final boolean isDevBuild, final Intent intent) {
    final Intent actualIntent = intent != null ? intent : new Intent();
    return new CobaltActivity() {
      @Override
      protected boolean isDevelopmentBuild() {
        return isDevBuild;
      }

      @Override
      protected boolean isReleaseBuild() {
        return false;
      }

      @Override
      public Intent getIntent() {
        return actualIntent;
      }

      @Override
      protected ImeAdapterImpl getImeAdapterImpl() {
        return null;
      }

      @Override
      protected StarboardBridge createStarboardBridge(String[] args, String startDeepLink) {
        return null;
      }
    };
  }

  @Test
  public void testGetCommandLineArgs_DevelopmentBuild_AddsDefaultRemoteAllowOrigins() {
    CobaltActivity activity =
        createActivityForCommandLineTests(/* isDevBuild= */ true, /* intent= */ null);

    List<String> args = activity.getCommandLineArgs();

    assertTrue(
        args.contains("--remote-allow-origins=https://chrome-devtools-frontend.appspot.com"));
  }

  @Test
  public void testGetCommandLineArgs_NonDevelopmentBuild_DoesNotAddDefaultRemoteAllowOrigins() {
    CobaltActivity activity =
        createActivityForCommandLineTests(/* isDevBuild= */ false, /* intent= */ null);

    List<String> args = activity.getCommandLineArgs();

    assertFalse(
        args.contains("--remote-allow-origins=https://chrome-devtools-frontend.appspot.com"));
  }

  @Test
  public void testGetCommandLineArgs_UserRemoteAllowOriginsAppendedAfterDefault() {
    Intent intent = new Intent();
    intent.putExtra(
        CobaltActivity.COMMAND_LINE_ARGS_KEY, new String[] {"--remote-allow-origins=*"});
    CobaltActivity activity = createActivityForCommandLineTests(/* isDevBuild= */ true, intent);

    List<String> args = activity.getCommandLineArgs();

    int defaultIndex =
        args.indexOf("--remote-allow-origins=https://chrome-devtools-frontend.appspot.com");
    int userIndex = args.indexOf("--remote-allow-origins=*");
    assertTrue(defaultIndex >= 0);
    assertTrue(userIndex > defaultIndex);
  }

  @Test
  public void testGetCommandLineArgs_UserRemoteAllowOriginsOverridesDefaultInCommandLine() {
    Intent intent = new Intent();
    intent.putExtra(
        CobaltActivity.COMMAND_LINE_ARGS_KEY, new String[] {"--remote-allow-origins=*"});
    CobaltActivity activity = createActivityForCommandLineTests(/* isDevBuild= */ true, intent);

    CommandLine.resetForTesting(true);
    CommandLineOverrideHelper.getFlagOverrides(activity.getCommandLineArgs());

    assertEquals("*", CommandLine.getInstance().getSwitchValue("remote-allow-origins"));
  }

  @Test
  public void testAppendMetaDataArgs_NullMetaData() {
    List<String> args = new ArrayList<>();
    args.add("--arg1");
    CobaltActivity.appendMetaDataArgs(args, /* metaData= */ null);
    assertArrayEquals(new String[] {"--arg1"}, args.toArray(new String[0]));
  }

  @Test
  public void testAppendMetaDataArgs_EmptyMetaData() {
    Bundle metaData = mock(Bundle.class);
    when(metaData.getBoolean("cobalt.ENABLE_SPLASH_SCREEN", true)).thenReturn(true);
    when(metaData.getString("cobalt.ENABLE_FEATURES")).thenReturn(null);
    List<String> args = new ArrayList<>();
    args.add("--arg1");
    CobaltActivity.appendMetaDataArgs(args, metaData);
    assertArrayEquals(new String[] {"--arg1"}, args.toArray(new String[0]));
  }

  @Test
  public void testAppendMetaDataArgs_EmptyStringFeature() {
    Bundle metaData = mock(Bundle.class);
    when(metaData.getBoolean("cobalt.ENABLE_SPLASH_SCREEN", true)).thenReturn(true);
    when(metaData.getString("cobalt.ENABLE_FEATURES")).thenReturn("");
    List<String> args = new ArrayList<>();
    args.add("--arg1");
    CobaltActivity.appendMetaDataArgs(args, metaData);
    assertArrayEquals(new String[] {"--arg1"}, args.toArray(new String[0]));
  }

  @Test
  public void testAppendMetaDataArgs_WithFeature() {
    Bundle metaData = mock(Bundle.class);
    when(metaData.getBoolean("cobalt.ENABLE_SPLASH_SCREEN", true)).thenReturn(true);
    when(metaData.getString("cobalt.ENABLE_FEATURES")).thenReturn("FeatureA");
    List<String> args = new ArrayList<>();
    args.add("--arg1");
    CobaltActivity.appendMetaDataArgs(args, metaData);
    assertArrayEquals(
        new String[] {"--arg1", "--enable-features=FeatureA"}, args.toArray(new String[0]));
  }

  @Test
  public void testAppendMetaDataArgs_WithMultipleFeatures() {
    Bundle metaData = mock(Bundle.class);
    when(metaData.getBoolean("cobalt.ENABLE_SPLASH_SCREEN", true)).thenReturn(true);
    when(metaData.getString("cobalt.ENABLE_FEATURES")).thenReturn("FeatureA;FeatureB");
    List<String> args = new ArrayList<>();
    args.add("--arg1");
    CobaltActivity.appendMetaDataArgs(args, metaData);
    assertArrayEquals(
        new String[] {"--arg1", "--enable-features=FeatureA;FeatureB"},
        args.toArray(new String[0]));
  }

  @Test
  public void testAppendMetaDataArgs_EmptyArgs() {
    Bundle metaData = mock(Bundle.class);
    when(metaData.getBoolean("cobalt.ENABLE_SPLASH_SCREEN", true)).thenReturn(true);
    when(metaData.getString("cobalt.ENABLE_FEATURES")).thenReturn("FeatureA");
    List<String> args = new ArrayList<>();
    CobaltActivity.appendMetaDataArgs(args, metaData);
    assertArrayEquals(new String[] {"--enable-features=FeatureA"}, args.toArray(new String[0]));
  }

  @Test
  public void testAppendMetaDataArgs_DisableSplashScreen() {
    Bundle metaData = mock(Bundle.class);
    when(metaData.getBoolean("cobalt.ENABLE_SPLASH_SCREEN", true)).thenReturn(false);
    when(metaData.getString("cobalt.ENABLE_FEATURES")).thenReturn(null);
    List<String> args = new ArrayList<>();
    args.add("--arg1");
    CobaltActivity.appendMetaDataArgs(args, metaData);
    assertArrayEquals(
        new String[] {"--arg1", "--enable-features=DisableSplashScreen"},
        args.toArray(new String[0]));
  }

  @Test
  public void testAppendUrlParamsToUrl_NoUrlArg() {
    List<String> args = new ArrayList<>();
    args.add("--other-arg");
    CharSequence[] urlParams = new CharSequence[] {"p1=v1"};
    CobaltActivity.appendUrlParamsToUrl(args, urlParams);
    assertArrayEquals(new String[] {"--other-arg"}, args.toArray());
  }

  @Test
  public void testAppendUrlParamsToUrl_WithUrlArg_NoParams() {
    List<String> args = new ArrayList<>();
    args.add("--url=https://example.com");
    CharSequence[] urlParams = new CharSequence[] {"p1=v1"};
    CobaltActivity.appendUrlParamsToUrl(args, urlParams);
    assertArrayEquals(new String[] {"--url=https://example.com?p1=v1"}, args.toArray());
  }

  @Test
  public void testAppendUrlParamsToUrl_WithUrlArg_AlreadyHasParams() {
    List<String> args = new ArrayList<>();
    args.add("--url=https://example.com?existing=1");
    CharSequence[] urlParams = new CharSequence[] {"p1=v1", "p2=v2"};
    CobaltActivity.appendUrlParamsToUrl(args, urlParams);
    assertArrayEquals(
        new String[] {"--url=https://example.com?existing=1&p1=v1&p2=v2"}, args.toArray());
  }

  @Test
  public void testAppendUrlParamsToUrl_Sanitization() {
    List<String> args = new ArrayList<>();
    args.add("--url=https://example.com");
    CharSequence[] urlParams = new CharSequence[] {"p1=v1", "invalid!param", "p2=v2"};
    CobaltActivity.appendUrlParamsToUrl(args, urlParams);
    assertArrayEquals(new String[] {"--url=https://example.com?p1=v1&p2=v2"}, args.toArray());
  }

  @Test
  public void testGetArgs_ManifestUrlOnly() {
    Bundle metaData = new Bundle();
    metaData.putString("cobalt.APP_URL", "https://manifest.com");
    String[] result =
        CobaltActivity.constructArgs(/* commandLineArgs= */ null, metaData, /* extras= */ null);
    assertArrayEquals(new String[] {"--url=https://manifest.com"}, result);
  }

  @Test
  public void testGetArgs_IntentArgsOverrideManifest() {
    String[] commandLineArgs = new String[] {"--url=https://intent.com"};
    Bundle metaData = new Bundle();
    metaData.putString("cobalt.APP_URL", "https://manifest.com");
    String[] result = CobaltActivity.constructArgs(commandLineArgs, metaData, /* extras= */ null);
    // Intent args take precedence, and since URL is already present, manifest URL is ignored.
    assertArrayEquals(new String[] {"--url=https://intent.com"}, result);
  }

  @Test
  public void testGetArgs_WithUrlParams() {
    String[] commandLineArgs = new String[] {"--url=https://intent.com"};
    Bundle extras = new Bundle();
    extras.putCharSequenceArray("url_params", new CharSequence[] {"p1=v1"});
    Bundle metaData = new Bundle();
    String[] result = CobaltActivity.constructArgs(commandLineArgs, metaData, extras);
    assertArrayEquals(new String[] {"--url=https://intent.com?p1=v1"}, result);
  }

  @Test
  public void testGetArgs_NullMetaData_DoesNotThrow() {
    String[] result =
        CobaltActivity.constructArgs(
            /* commandLineArgs= */ null, /* metaData= */ null, /* extras= */ null);
    assertArrayEquals(new String[0], result);
  }

  @Test
  public void testGetArgs_NoUrlInIntentOrManifest_DoesNotThrow() {
    Bundle metaData = new Bundle(); // No cobalt.APP_URL
    String[] result =
        CobaltActivity.constructArgs(/* commandLineArgs= */ null, metaData, /* extras= */ null);
    // Should return empty array if no URL found and no other args
    assertArrayEquals(new String[0], result);
  }

  @Test
  @Ignore("Test failing - b/429212231")
  public void testOnKeyDownDispatchEscapeWhenKeyCodeBack() {
    ImeAdapterImpl mockImeAdapterImpl = createImeAdapterImplForRemapTests();
    CobaltActivity cobaltActivity = createActivityForRemapTests(mockImeAdapterImpl);

    cobaltActivity.onKeyDown(
        KeyEvent.KEYCODE_BACK, new KeyEvent(KeyEvent.KEYCODE_BACK, KeyEvent.ACTION_DOWN));
    verify(mockImeAdapterImpl, times(1))
        .dispatchKeyEvent(
            argThat(
                e -> {
                  return e.getKeyCode() == KeyEvent.KEYCODE_ESCAPE
                      && e.getAction() == KeyEvent.ACTION_DOWN;
                }));
  }

  @Test
  @Ignore("Test failing - b/429212231")
  public void testOnKeyUpDispatchEscapeWhenKeyCodeBack() {
    ImeAdapterImpl mockImeAdapterImpl = createImeAdapterImplForRemapTests();
    CobaltActivity cobaltActivity = createActivityForRemapTests(mockImeAdapterImpl);

    cobaltActivity.onKeyUp(
        KeyEvent.KEYCODE_BACK, new KeyEvent(KeyEvent.KEYCODE_BACK, KeyEvent.ACTION_UP));
    verify(mockImeAdapterImpl, times(1))
        .dispatchKeyEvent(
            argThat(
                e -> {
                  return e.getKeyCode() == KeyEvent.KEYCODE_ESCAPE
                      && e.getAction() == KeyEvent.ACTION_UP;
                }));
  }

  @Test
  @Ignore("Test failing - b/429212231")
  public void testOnKeyDownSuperMethodCalledWhenKeyCodeA() {
    ImeAdapterImpl mockImeAdapterImpl = createImeAdapterImplForRemapTests();
    CobaltActivity cobaltActivity = createActivityForRemapTests(mockImeAdapterImpl);

    try {
      cobaltActivity.onKeyDown(
          KeyEvent.KEYCODE_A, new KeyEvent(KeyEvent.KEYCODE_A, KeyEvent.ACTION_DOWN));
    } catch (NullPointerException e) {
      // Expected when calling super method.
    }
    verify(mockImeAdapterImpl, never()).dispatchKeyEvent(any());
  }

  @Test
  @Ignore("Test failing - b/429212231")
  public void testOnKeyUpSuperMethodCalledWhenKeyCodeA() {
    ImeAdapterImpl mockImeAdapterImpl = createImeAdapterImplForRemapTests();
    CobaltActivity cobaltActivity = createActivityForRemapTests(mockImeAdapterImpl);

    try {
      cobaltActivity.onKeyUp(
          KeyEvent.KEYCODE_A, new KeyEvent(KeyEvent.KEYCODE_A, KeyEvent.ACTION_UP));
    } catch (NullPointerException e) {
      // Expected when calling super method.
    }
    verify(mockImeAdapterImpl, never()).dispatchKeyEvent(any());
  }

  @Before
  public void setUp() {
    ContextUtils.initApplicationContextForTests(RuntimeEnvironment.getApplication());
    ApplicationStatus.initialize(RuntimeEnvironment.getApplication());
    AppEventBridgeJni.setInstanceForTesting(mock(AppEventBridge.Natives.class));
    StartupGuard.getInstance().resetForTesting();
    CobaltActivity.resetStartupGuardOwnerForTesting();
    NetworkChangeNotifier.resetInstanceForTests();
  }

  @After
  public void tearDown() {
    StartupGuard.getInstance().resetForTesting();
    CobaltActivity.resetStartupGuardOwnerForTesting();
    NetworkChangeNotifier.resetInstanceForTests();
    CobaltContentBrowserClientJni.setInstanceForTesting(null);
    DisplayUtilJni.setInstanceForTesting(null);
    AudioOutputManagerJni.setInstanceForTesting(null);
    JavaSwitches.setOverrideForTesting(null);
    // RobolectricTestRunner doesn't run ResettersForTesting, so reset CommandLine explicitly.
    CommandLine.resetForTesting(false);
    ApplicationStatus.destroyForJUnitTests();
  }

  public CobaltActivity createActivityWithSwitches(final Map<String, String> switches) {
    return new CobaltActivity() {
      @Override
      protected Map<String, String> getJavaSwitches() {
        return switches;
      }

      @Override
      protected ImeAdapterImpl getImeAdapterImpl() {
        return null;
      }

      @Override
      protected StarboardBridge createStarboardBridge(String[] args, String startDeepLink) {
        return null;
      }
    };
  }

  @Test
  public void testSetupStartupGuard_Disabled() throws Exception {
    Map<String, String> switches = new HashMap<>();
    switches.put(JavaSwitches.DISABLE_STARTUP_GUARD, "");
    CobaltActivity activity = createActivityWithSwitches(switches);

    activity.setupStartupGuard();

    org.junit.Assert.assertFalse(
        "StartupGuard should not be armed", StartupGuard.getInstance().isArmed());
  }

  @Test
  public void testSetupStartupGuard_DefaultTimeout() throws Exception {
    Map<String, String> switches = new HashMap<>();
    CobaltActivity activity = createActivityWithSwitches(switches);

    activity.setupStartupGuard();

    org.junit.Assert.assertTrue(
        "StartupGuard should be armed", StartupGuard.getInstance().isArmed());

    ShadowLooper shadowLooper = ShadowLooper.shadowMainLooper();
    org.junit.Assert.assertEquals(
        "StartupGuard timer must stay paused until onStart()",
        Duration.ZERO,
        shadowLooper.getNextScheduledTaskTime());
    StartupGuard.getInstance().resume();
    Duration nextTaskDelay =
        shadowLooper
            .getNextScheduledTaskTime()
            .minus(Duration.ofMillis(android.os.SystemClock.uptimeMillis()));
    org.junit.Assert.assertEquals(Duration.ofSeconds(120), nextTaskDelay);
  }

  @Test
  public void testSetupStartupGuard_CustomTimeout() throws Exception {
    Map<String, String> switches = new HashMap<>();
    switches.put(JavaSwitches.STARTUP_GUARD_INTERVAL_IN_SECONDS, "45");
    JavaSwitches.setOverrideForTesting(true);
    CobaltActivity activity = createActivityWithSwitches(switches);

    activity.setupStartupGuard();

    org.junit.Assert.assertTrue(
        "StartupGuard should be armed", StartupGuard.getInstance().isArmed());

    ShadowLooper shadowLooper = ShadowLooper.shadowMainLooper();
    org.junit.Assert.assertEquals(
        "StartupGuard timer must stay paused until onStart()",
        Duration.ZERO,
        shadowLooper.getNextScheduledTaskTime());
    StartupGuard.getInstance().resume();
    Duration nextTaskDelay =
        shadowLooper
            .getNextScheduledTaskTime()
            .minus(Duration.ofMillis(android.os.SystemClock.uptimeMillis()));
    org.junit.Assert.assertEquals(Duration.ofSeconds(45), nextTaskDelay);
  }

  @Test
  public void testSetupStartupGuard_InvalidTimeoutFallback() throws Exception {
    Map<String, String> switches = new HashMap<>();
    switches.put(JavaSwitches.STARTUP_GUARD_INTERVAL_IN_SECONDS, "invalid");
    CobaltActivity activity = createActivityWithSwitches(switches);

    activity.setupStartupGuard();

    org.junit.Assert.assertTrue(
        "StartupGuard should be armed", StartupGuard.getInstance().isArmed());

    ShadowLooper shadowLooper = ShadowLooper.shadowMainLooper();
    org.junit.Assert.assertEquals(
        "StartupGuard timer must stay paused until onStart()",
        Duration.ZERO,
        shadowLooper.getNextScheduledTaskTime());
    StartupGuard.getInstance().resume();
    Duration nextTaskDelay =
        shadowLooper
            .getNextScheduledTaskTime()
            .minus(Duration.ofMillis(android.os.SystemClock.uptimeMillis()));
    org.junit.Assert.assertEquals(Duration.ofSeconds(120), nextTaskDelay);
  }

  @Test
  public void testSetupStartupGuard_SafeMode_IgnoresCustomTimeout() throws Exception {
    // Crash-streak safe mode: experiment configs are not applied, so a (possibly bad) interval
    // from an experiment must not keep killing the app.
    Map<String, String> switches = new HashMap<>();
    switches.put(JavaSwitches.STARTUP_GUARD_INTERVAL_IN_SECONDS, "1");
    JavaSwitches.setOverrideForTesting(false);
    CobaltActivity activity = createActivityWithSwitches(switches);

    activity.setupStartupGuard();

    org.junit.Assert.assertTrue(
        "StartupGuard should be armed", StartupGuard.getInstance().isArmed());

    ShadowLooper shadowLooper = ShadowLooper.shadowMainLooper();
    org.junit.Assert.assertEquals(
        "StartupGuard timer must stay paused until onStart()",
        Duration.ZERO,
        shadowLooper.getNextScheduledTaskTime());
    StartupGuard.getInstance().resume();
    Duration nextTaskDelay =
        shadowLooper
            .getNextScheduledTaskTime()
            .minus(Duration.ofMillis(android.os.SystemClock.uptimeMillis()));
    org.junit.Assert.assertEquals(Duration.ofSeconds(120), nextTaskDelay);
  }

  @Test
  public void testSetupStartupGuard_SafeMode_DisabledStillHonored() throws Exception {
    Map<String, String> switches = new HashMap<>();
    switches.put(JavaSwitches.DISABLE_STARTUP_GUARD, "");
    JavaSwitches.setOverrideForTesting(false);
    CobaltActivity activity = createActivityWithSwitches(switches);

    activity.setupStartupGuard();

    org.junit.Assert.assertFalse(
        "StartupGuard should not be armed", StartupGuard.getInstance().isArmed());
  }

  // --- useStarboardLifeCycle() ---

  private static Map<String, String> createStarboardLifecycleSwitches() {
    Map<String, String> switches = new HashMap<>();
    switches.put(AndroidTvFlags.USE_STARBOARD_LIFECYCLE, "1");
    return switches;
  }

  @Test
  public void testUseStarboardLifeCycle_SwitchOnCommandLine_ReturnsTrue() {
    CommandLine.resetForTesting(true);
    CommandLine.getInstance().appendSwitch(JavaSwitches.USE_STARBOARD_LIFECYCLE_SWITCH);
    CobaltActivity activity = createActivityWithSwitches(createStarboardLifecycleSwitches());

    assertTrue(activity.useStarboardLifeCycle());
  }

  @Test
  public void testUseStarboardLifeCycle_KeyWithoutSwitch_ReturnsFalse() {
    // Crash-streak safe mode: the Java switch key is still set, but no experiment switches are
    // applied, so the command-line switch is absent and native uses the default lifecycle.
    CommandLine.resetForTesting(true);
    CobaltActivity activity = createActivityWithSwitches(createStarboardLifecycleSwitches());

    assertFalse(activity.useStarboardLifeCycle());
  }

  @Test
  public void testUseStarboardLifeCycle_CommandLineNotInitialized_ReturnsFalse() {
    CommandLine.resetForTesting(false);
    CobaltActivity activity = createActivityWithSwitches(createStarboardLifecycleSwitches());

    assertFalse(activity.useStarboardLifeCycle());
  }

  // --- checkAndRetryOnNetworkOnline(), b/572816285 ---

  /**
   * A CobaltActivity whose real checkAndRetryOnNetworkOnline() sees the given platform error, or
   * none if null.
   */
  private static CobaltActivity createActivityForNetworkRecovery(PlatformError platformError) {
    StarboardBridge bridge = mock(StarboardBridge.class);
    when(bridge.getPlatformError()).thenReturn(platformError);
    CobaltActivity activity = mock(CobaltActivity.class);
    when(activity.getStarboardBridge()).thenReturn(bridge);
    // ApplicationStatus only knows activities that went through the lifecycle callbacks; the
    // retry gate reads it, so register the mock as resumed.
    ApplicationStatus.onStateChangeForTesting(activity, ActivityState.CREATED);
    ApplicationStatus.onStateChangeForTesting(activity, ActivityState.RESUMED);
    doCallRealMethod().when(activity).checkAndRetryOnNetworkOnline();
    // The retry throttle compares against elapsedRealtime(), which starts near 0 in Robolectric.
    ShadowSystemClock.advanceBy(Duration.ofSeconds(2));
    return activity;
  }

  /** A raised network error dialog that hasn't been retried yet. */
  private static PlatformError createPendingPlatformError() {
    PlatformError platformError = mock(PlatformError.class);
    when(platformError.isRetryPending()).thenReturn(true);
    return platformError;
  }

  @Test
  public void checkAndRetryOnNetworkOnline_doesNothing_whenLoadDidNotFail() {
    CobaltActivity activity = createActivityForNetworkRecovery(/* platformError= */ null);

    // Online, splash screen not hidden, nothing loading: the old code reloaded here.
    activity.checkAndRetryOnNetworkOnline();

    verify(activity, never()).reloadUrl(any());
  }

  @Test
  public void checkAndRetryOnNetworkOnline_retries_whenLoadFailedAndOnline() {
    PlatformError platformError = createPendingPlatformError();
    CobaltActivity activity = createActivityForNetworkRecovery(platformError);

    activity.checkAndRetryOnNetworkOnline();

    verify(platformError).retry();
    verify(activity, never()).reloadUrl(any());
  }

  @Test
  public void checkAndRetryOnNetworkOnline_doesNotRetry_whenErrorWasAlreadyRetried() {
    PlatformError platformError = mock(PlatformError.class);
    when(platformError.isRetryPending()).thenReturn(false);
    CobaltActivity activity = createActivityForNetworkRecovery(platformError);

    // E.g. a resume after Try again (or a previous auto-retry) already reloaded the page.
    activity.checkAndRetryOnNetworkOnline();

    verify(platformError, never()).retry();
  }

  @Test
  public void checkAndRetryOnNetworkOnline_doesNotRetry_whileOffline() {
    PlatformError platformError = createPendingPlatformError();
    CobaltActivity activity = createActivityForNetworkRecovery(platformError);
    NetworkChangeNotifier.forceConnectivityState(false);

    activity.checkAndRetryOnNetworkOnline();

    verify(platformError, never()).retry();
  }

  @Test
  public void checkAndRetryOnNetworkOnline_throttlesRetries() {
    PlatformError platformError = createPendingPlatformError();
    CobaltActivity activity = createActivityForNetworkRecovery(platformError);

    activity.checkAndRetryOnNetworkOnline();
    activity.checkAndRetryOnNetworkOnline();

    verify(platformError, times(1)).retry();
  }

  private CobaltActivity createActivityForFreezeTests(
      final boolean isShield, final boolean finchFeatureEnabled) {
    return new CobaltActivity() {
      @Override
      protected boolean isNvidiaShield() {
        return isShield;
      }

      @Override
      protected boolean isFreezeOnBackgroundFeatureEnabled() {
        return finchFeatureEnabled;
      }

      @Override
      protected ImeAdapterImpl getImeAdapterImpl() {
        return null;
      }

      @Override
      protected StarboardBridge createStarboardBridge(String[] args, String startDeepLink) {
        return null;
      }
    };
  }

  private static void mockFreezeDelayParam(int delayMs) {
    CobaltContentBrowserClient.Natives natives = mock(CobaltContentBrowserClient.Natives.class);
    when(natives.getFreezeOnBackgroundDelayMs()).thenReturn(delayMs);
    CobaltContentBrowserClientJni.setInstanceForTesting(natives);
  }

  @Test
  public void testFreezeOnBackground_FeatureDisabled_NoFreezeAndParamIgnored() {
    mockFreezeDelayParam(1500);
    CobaltActivity activity =
        createActivityForFreezeTests(/* isShield= */ false, /* finchFeatureEnabled= */ false);
    assertFalse(activity.shouldFreezeOnBackground());
    assertEquals(0L, activity.getFreezeOnBackgroundDelayMs());
  }

  @Test
  public void testFreezeOnBackground_FeatureEnabled_UsesParam() {
    mockFreezeDelayParam(1500);
    CobaltActivity activity =
        createActivityForFreezeTests(/* isShield= */ false, /* finchFeatureEnabled= */ true);
    assertTrue(activity.shouldFreezeOnBackground());
    assertEquals(1500L, activity.getFreezeOnBackgroundDelayMs());
  }

  @Test
  public void testFreezeOnBackground_NegativeParam_ClampedToZero() {
    mockFreezeDelayParam(-5);
    CobaltActivity activity =
        createActivityForFreezeTests(/* isShield= */ false, /* finchFeatureEnabled= */ true);
    assertEquals(0L, activity.getFreezeOnBackgroundDelayMs());
  }

  @Test
  public void testFreezeOnBackground_Shield_FreezesWithFixedDelayWhenFeatureDisabled() {
    mockFreezeDelayParam(0);
    CobaltActivity activity =
        createActivityForFreezeTests(/* isShield= */ true, /* finchFeatureEnabled= */ false);
    assertTrue(activity.shouldFreezeOnBackground());
    assertEquals(1500L, activity.getFreezeOnBackgroundDelayMs());
  }

  @Test
  public void testFreezeOnBackground_Shield_IgnoresFinchParam() {
    mockFreezeDelayParam(0);
    CobaltActivity activity =
        createActivityForFreezeTests(/* isShield= */ true, /* finchFeatureEnabled= */ true);
    assertTrue(activity.shouldFreezeOnBackground());
    assertEquals(1500L, activity.getFreezeOnBackgroundDelayMs());
  }

  // --- onPrimaryMainFrameNavigationStarted() ---

  @Test
  public void onPrimaryMainFrameNavigationStarted_resetsSplashScreenState() {
    CobaltActivity activity = mock(CobaltActivity.class);
    doCallRealMethod().when(activity).hasHiddenSplashScreen();
    doCallRealMethod().when(activity).onSplashScreenHidden();
    doCallRealMethod().when(activity).onPrimaryMainFrameNavigationStarted();
    activity.onSplashScreenHidden();
    assertTrue(activity.hasHiddenSplashScreen());

    // E.g. the web app reloaded itself: the new page has not hidden its splash screen yet.
    activity.onPrimaryMainFrameNavigationStarted();

    assertFalse(activity.hasHiddenSplashScreen());
  }

  @Test
  public void checkAndRetryOnNetworkOnline_retriesAgain_afterNewNavigationStarted() {
    PlatformError platformError = createPendingPlatformError();
    CobaltActivity activity = createActivityForNetworkRecovery(platformError);
    doCallRealMethod().when(activity).onSplashScreenHidden();
    doCallRealMethod().when(activity).onPrimaryMainFrameNavigationStarted();

    // Once the splash screen is hidden, network recovery is the web app's job.
    activity.onSplashScreenHidden();
    activity.checkAndRetryOnNetworkOnline();
    verify(platformError, never()).retry();

    // A new document load is a cold start again.
    activity.onPrimaryMainFrameNavigationStarted();
    activity.checkAndRetryOnNetworkOnline();
    verify(platformError).retry();
  }

  /**
   * Minimal concrete {@link CobaltActivity} that stubs out native content creation so lifecycle
   * callbacks run without JNI or disarming {@link StartupGuard}. Each Robolectric {@link
   * ActivityController} creates and owns one instance on the main test thread.
   */
  public static class TestStartupGuardLifecycleActivity extends CobaltActivity {
    private final StarboardBridge mBridge = mock(StarboardBridge.class);
    boolean mockFinishing;

    @Override
    protected void createContent(Bundle savedInstanceState) {}

    @Override
    protected StarboardBridge getStarboardBridge() {
      return mBridge;
    }

    @Override
    protected StarboardBridge createStarboardBridge(String[] args, String startDeepLink) {
      return mBridge;
    }

    @Override
    protected ImeAdapterImpl getImeAdapterImpl() {
      return null;
    }

    @Override
    protected boolean isDevelopmentBuild() {
      return false;
    }

    @Override
    public boolean isFinishing() {
      return mockFinishing || super.isFinishing();
    }
  }

  private static ActivityController<TestStartupGuardLifecycleActivity>
      buildLifecycleTestActivity() {
    CobaltContentBrowserClientJni.setInstanceForTesting(
        mock(CobaltContentBrowserClient.Natives.class));
    DisplayUtilJni.setInstanceForTesting(mock(DisplayUtil.Natives.class));
    AudioOutputManagerJni.setInstanceForTesting(mock(AudioOutputManager.Natives.class));
    return Robolectric.buildActivity(TestStartupGuardLifecycleActivity.class);
  }

  private static void assertCrashesAfterFullTimeout() {
    ShadowLooper.idleMainLooper(119, TimeUnit.SECONDS);
    RuntimeException crash =
        assertThrows(
            RuntimeException.class, () -> ShadowLooper.idleMainLooper(1, TimeUnit.SECONDS));
    assertTrue(crash.getMessage(), crash.getMessage().contains("StartupGuard"));
  }

  @Test
  public void testStartupTimer_OpenedHidden_DoesNotCrashUntilShown() {
    ActivityController<TestStartupGuardLifecycleActivity> controller =
        buildLifecycleTestActivity().create();
    assertTrue(StartupGuard.getInstance().isArmed());
    ShadowLooper.idleMainLooper(130, TimeUnit.SECONDS);
    assertTrue(StartupGuard.getInstance().isArmed());

    controller.start();
    assertCrashesAfterFullTimeout();
  }

  @Test
  public void testStartupTimer_ForegroundHang_CrashesAfterTimeout() {
    buildLifecycleTestActivity().create().start();
    assertCrashesAfterFullTimeout();
  }

  @Test
  public void testStartupTimer_StoppedDuringStartup_PausesThenResumesFullDelay() {
    ActivityController<TestStartupGuardLifecycleActivity> controller =
        buildLifecycleTestActivity().create().start();
    ShadowLooper.idleMainLooper(60, TimeUnit.SECONDS);

    controller.stop();
    assertTrue(StartupGuard.getInstance().isArmed());
    ShadowLooper.idleMainLooper(130, TimeUnit.SECONDS);
    assertTrue(StartupGuard.getInstance().isArmed());

    controller.restart();
    assertCrashesAfterFullTimeout();
  }

  @Test
  public void testStartupTimer_DisarmedWhileHidden_NeverCrashesOnReturn() {
    ActivityController<TestStartupGuardLifecycleActivity> controller =
        buildLifecycleTestActivity().create().start();
    controller.stop();
    StartupGuard.getInstance().disarm();

    controller.restart();
    ShadowLooper.idleMainLooper(1000, TimeUnit.SECONDS);
    assertFalse(StartupGuard.getInstance().isArmed());
  }

  @Test
  public void testStartupTimer_SecondActivityAfterDisarm_CatchesHang() {
    buildLifecycleTestActivity().create().start().stop();
    StartupGuard.getInstance().disarm();

    buildLifecycleTestActivity().create().start();
    assertCrashesAfterFullTimeout();
  }

  @Test
  public void testStartupTimer_FirstActivityStopsAfterSecondStarts_KeepsTimerRunning() {
    ActivityController<TestStartupGuardLifecycleActivity> first =
        buildLifecycleTestActivity().create().start();
    ShadowLooper.idleMainLooper(60, TimeUnit.SECONDS);

    buildLifecycleTestActivity().create().start();
    first.stop();
    assertCrashesAfterFullTimeout();
  }

  @Test
  public void testStartupTimer_OnDestroy_FinishingActivityDisarmsGuard() {
    ActivityController<TestStartupGuardLifecycleActivity> controller =
        buildLifecycleTestActivity().create().start().stop();
    assertTrue(StartupGuard.getInstance().isArmed());

    controller.get().mockFinishing = true;
    controller.destroy();
    assertFalse(StartupGuard.getInstance().isArmed());
  }

  @Test
  public void testStartupTimer_OnDestroy_NonFinishingActivityKeepsGuardArmedPaused() {
    ActivityController<TestStartupGuardLifecycleActivity> controller =
        buildLifecycleTestActivity().create().start().stop();
    assertTrue(StartupGuard.getInstance().isArmed());

    controller.destroy();
    assertTrue(StartupGuard.getInstance().isArmed());
    ShadowLooper.idleMainLooper(1000, TimeUnit.SECONDS);
  }

  @Test
  public void testStartupTimer_OnDestroy_SupersededActivityDoesNotDisarmNewerGuard() {
    ActivityController<TestStartupGuardLifecycleActivity> first =
        buildLifecycleTestActivity().create();
    assertTrue(StartupGuard.getInstance().isArmed());

    ActivityController<TestStartupGuardLifecycleActivity> second =
        buildLifecycleTestActivity().create().start();
    assertTrue(StartupGuard.getInstance().isArmed());

    first.get().mockFinishing = true;
    first.destroy();
    assertTrue(
        "Superseded finishing activity must not disarm newer activity's StartupGuard",
        StartupGuard.getInstance().isArmed());

    // Confirm the newer activity still owns StartupGuard after the first is destroyed.
    second.get().mockFinishing = true;
    second.destroy();
    assertFalse(StartupGuard.getInstance().isArmed());
  }

  @Test
  public void testStartupTimer_OnDestroy_SupersededActivityKeepsNewerTimerRunning() {
    ActivityController<TestStartupGuardLifecycleActivity> first =
        buildLifecycleTestActivity().create();
    buildLifecycleTestActivity().create().start();

    first.get().mockFinishing = true;
    first.destroy();
    assertCrashesAfterFullTimeout();
  }
}
