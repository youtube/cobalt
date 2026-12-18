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

package org.chromium.content_browsertests_apk;

import android.os.Handler;
import android.os.Looper;
import dev.cobalt.browser.BackgroundFreezeController;
import java.util.concurrent.atomic.AtomicReference;
import org.chromium.content_public.browser.WebContents;
import org.jni_zero.CalledByNative;

/**
 * Test-only JNI bridge driving {@link BackgroundFreezeController} on the real Android main Looper
 * {@link Handler} from {@code cobalt_browsertests}.
 */
public final class FreezeStorageFlushTestHelper {
  private static final Handler sHandler = new Handler(Looper.getMainLooper());
  private static final AtomicReference<WebContents> sActiveWebContents = new AtomicReference<>();
  private static final BackgroundFreezeController sController =
      new BackgroundFreezeController(sHandler, sActiveWebContents::get);

  private FreezeStorageFlushTestHelper() {}

  @CalledByNative
  static void reset() {
    sController.cancelPendingFreeze();
    sActiveWebContents.set(null);
  }

  @CalledByNative
  static void setActiveWebContents(WebContents webContents) {
    sActiveWebContents.set(webContents);
  }

  @CalledByNative
  static boolean isFlushStorageOnFreezeEnabled() {
    return BackgroundFreezeController.isFlushStorageOnFreezeFeatureEnabled();
  }

  @CalledByNative
  static void scheduleFreeze(long delayMs) {
    sController.scheduleFreeze(delayMs);
  }

  @CalledByNative
  static void cancelPendingFreeze() {
    sController.cancelPendingFreeze();
  }

  @CalledByNative
  static boolean hasPendingFreeze() {
    return sController.hasPendingFreeze();
  }

  @CalledByNative
  static void freezeActiveWebContents() {
    sController.freezeActiveWebContents();
  }

  @CalledByNative
  static String freezeActiveWebContentsCatchingRuntimeException() {
    try {
      sController.freezeActiveWebContents();
      return "";
    } catch (RuntimeException e) {
      return e.getClass().getName() + ": " + e.getMessage();
    }
  }
}
