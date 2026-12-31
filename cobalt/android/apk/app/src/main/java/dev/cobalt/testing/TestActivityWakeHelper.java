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
import android.os.Build;
import android.view.Window;
import android.view.WindowManager;
import androidx.annotation.Nullable;

/**
 * Helpers for waking sleeping displays and showing test activities over the lockscreen.
 *
 * <p>Lifetime/Ownership: Stateless utility class with no retained references.
 *
 * <p>Threading: Must be called on the Android UI thread (typically from {@link Activity#onCreate}).
 */
public final class TestActivityWakeHelper {
  private TestActivityWakeHelper() {}

  /**
   * Configures {@code activity} to turn the screen on and display over the lockscreen when
   * launched, falling back to legacy window flags on Android API levels below 27.
   */
  @SuppressWarnings("deprecation")
  public static void enableWakeAndLockscreenDisplay(@Nullable Activity activity) {
    if (activity == null) {
      return;
    }
    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O_MR1) {
      activity.setShowWhenLocked(true);
      activity.setTurnScreenOn(true);
    } else {
      Window window = activity.getWindow();
      if (window != null) {
        window.addFlags(
            WindowManager.LayoutParams.FLAG_SHOW_WHEN_LOCKED
                | WindowManager.LayoutParams.FLAG_TURN_SCREEN_ON);
      }
    }
  }
}
