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

import static org.mockito.ArgumentMatchers.anyInt;
import static org.mockito.Mockito.mock;
import static org.mockito.Mockito.never;
import static org.mockito.Mockito.verify;
import static org.mockito.Mockito.verifyNoMoreInteractions;
import static org.mockito.Mockito.when;

import android.app.Activity;
import android.os.Build;
import android.view.Window;
import android.view.WindowManager;
import org.junit.Test;
import org.junit.runner.RunWith;
import org.robolectric.RobolectricTestRunner;
import org.robolectric.annotation.Config;

/** Unit tests for {@link TestActivityWakeHelper}. */
@RunWith(RobolectricTestRunner.class)
public class TestActivityWakeHelperTest {
  // User journey: on Android 8.1+ (API 27+), launching an instrumentation test activity while the
  // device is asleep configures Activity wake and lockscreen display APIs without adding deprecated
  // window flags.
  @Test
  @Config(manifest = Config.NONE, sdk = Build.VERSION_CODES.O_MR1)
  public void enableWakeAndLockscreenDisplay_api27AndAbove_usesActivityApis() {
    Activity activity = mock(Activity.class);
    Window window = mock(Window.class);
    when(activity.getWindow()).thenReturn(window);

    TestActivityWakeHelper.enableWakeAndLockscreenDisplay(activity);

    verify(activity).setShowWhenLocked(true);
    verify(activity).setTurnScreenOn(true);
    verify(window, never()).addFlags(anyInt());
  }

  // User journey: on Android 7.0-8.0 (API 24-26), launching an instrumentation test activity while
  // the device is asleep applies the legacy wake and lockscreen window flags because
  // setShowWhenLocked/setTurnScreenOn are unavailable.
  @Test
  @Config(manifest = Config.NONE, sdk = Build.VERSION_CODES.O)
  public void enableWakeAndLockscreenDisplay_belowApi27_usesLegacyWindowFlags() {
    Activity activity = mock(Activity.class);
    Window window = mock(Window.class);
    when(activity.getWindow()).thenReturn(window);

    TestActivityWakeHelper.enableWakeAndLockscreenDisplay(activity);

    verify(window)
        .addFlags(
            WindowManager.LayoutParams.FLAG_SHOW_WHEN_LOCKED
                | WindowManager.LayoutParams.FLAG_TURN_SCREEN_ON);
    verify(activity).getWindow();
    verifyNoMoreInteractions(activity);
  }

  // User journey: invoking the wake helper with a null activity or an activity without an attached
  // window on API < 27 degrades gracefully without throwing.
  @Test
  @Config(manifest = Config.NONE, sdk = Build.VERSION_CODES.O)
  public void enableWakeAndLockscreenDisplay_nullActivityOrWindow_isNoOp() {
    TestActivityWakeHelper.enableWakeAndLockscreenDisplay(null);

    Activity activity = mock(Activity.class);
    when(activity.getWindow()).thenReturn(null);
    TestActivityWakeHelper.enableWakeAndLockscreenDisplay(activity);
    verify(activity).getWindow();
  }
}
