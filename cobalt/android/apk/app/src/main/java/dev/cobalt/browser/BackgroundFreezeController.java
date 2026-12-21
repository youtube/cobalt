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

package dev.cobalt.browser;

import android.os.Handler;
import androidx.annotation.Nullable;
import java.util.function.BooleanSupplier;
import java.util.function.Supplier;
import org.chromium.base.FeatureList;
import org.chromium.content_public.browser.WebContents;

/**
 * Schedules, cancels, and dispatches delayed background document freezes (and optional storage
 * flushes behind {@code CobaltFlushStorageOnFreeze}).
 */
public class BackgroundFreezeController {
  private final Handler mHandler;
  private final Supplier<WebContents> mWebContentsSupplier;
  private final BooleanSupplier mFlushStorageOnFreezeEnabledSupplier;
  @Nullable private Runnable mFreezeRunnable;

  public BackgroundFreezeController(Handler handler, Supplier<WebContents> webContentsSupplier) {
    this(
        handler,
        webContentsSupplier,
        BackgroundFreezeController::isFlushStorageOnFreezeFeatureEnabled);
  }

  public BackgroundFreezeController(
      Handler handler,
      Supplier<WebContents> webContentsSupplier,
      BooleanSupplier flushStorageOnFreezeEnabledSupplier) {
    mHandler = handler;
    mWebContentsSupplier = webContentsSupplier;
    mFlushStorageOnFreezeEnabledSupplier = flushStorageOnFreezeEnabledSupplier;
  }

  /**
   * Returns whether the CobaltFlushStorageOnFreeze Finch feature is enabled. Finch state lives in
   * native, so this is false until the native library and base::FeatureList are initialized.
   */
  public static boolean isFlushStorageOnFreezeFeatureEnabled() {
    return FeatureList.isNativeInitialized()
        && CobaltContentBrowserClient.isFlushStorageOnFreezeEnabled();
  }

  /** Queues the document freeze to run after {@code delayMs}, replacing any pending freeze. */
  public void scheduleFreeze(long delayMs) {
    cancelPendingFreeze();
    mFreezeRunnable =
        () -> {
          mFreezeRunnable = null;
          freezeActiveWebContents();
        };
    mHandler.postDelayed(mFreezeRunnable, delayMs);
  }

  /** Cancels a freeze queued by {@link #scheduleFreeze} that has not fired yet, if any. */
  public void cancelPendingFreeze() {
    if (mFreezeRunnable != null) {
      mHandler.removeCallbacks(mFreezeRunnable);
      mFreezeRunnable = null;
    }
  }

  /** Returns whether a delayed freeze runnable is currently queued. */
  public boolean hasPendingFreeze() {
    return mFreezeRunnable != null;
  }

  /** Dispatches the document freeze event to the active WebContents, if there still is one. */
  public void freezeActiveWebContents() {
    WebContents webContents = mWebContentsSupplier.get();
    if (mFlushStorageOnFreezeEnabledSupplier.getAsBoolean()) {
      CobaltContentBrowserClient.freezeAndFlushCookiesAndLocalStorage(webContents);
      return;
    }
    if (webContents != null && !webContents.isDestroyed()) {
      webContents.onFreeze();
    }
  }
}
