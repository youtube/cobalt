// Copyright 2025 The Cobalt Authors. All Rights Reserved.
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

import org.chromium.content_public.browser.WebContents;
import org.jni_zero.JNINamespace;
import org.jni_zero.NativeMethods;

/** Exposes the native CobaltContentBrowserClient class functionality. */
public class CobaltContentBrowserClient {
  @JNINamespace("cobalt")
  @NativeMethods
  public interface Natives {
    void flushCookiesAndLocalStorage();

    void freezeAndFlushCookiesAndLocalStorage(WebContents webContents);

    void dispatchBlur();

    void dispatchFocus();

    boolean isFreezeOnBackgroundEnabled();

    int getFreezeOnBackgroundDelayMs();

    boolean isFlushStorageOnFreezeEnabled();

    boolean isPlatformServicesOffUiThreadEnabled();

    int getMediaSessionDeactivationDelayMs();

    boolean isDeduplicateMediaSessionUpdatesEnabled();

    int getMediaSessionPositionToleranceMs();
  }

  public static void flushCookiesAndLocalStorage() {
    CobaltContentBrowserClientJni.get().flushCookiesAndLocalStorage();
  }

  public static void freezeAndFlushCookiesAndLocalStorage(WebContents webContents) {
    CobaltContentBrowserClientJni.get().freezeAndFlushCookiesAndLocalStorage(webContents);
  }

  public static void dispatchBlur() {
    CobaltContentBrowserClientJni.get().dispatchBlur();
  }

  public static void dispatchFocus() {
    CobaltContentBrowserClientJni.get().dispatchFocus();
  }

  /**
   * Returns whether the CobaltFreezeOnBackground Finch feature is enabled, i.e. whether the web app
   * should receive a freeze event when the Activity is stopped. Requires native to be initialized.
   */
  public static boolean isFreezeOnBackgroundEnabled() {
    return CobaltContentBrowserClientJni.get().isFreezeOnBackgroundEnabled();
  }

  /**
   * Returns the delay in milliseconds between the hidden event and the freeze event when
   * CobaltFreezeOnBackground is enabled (CobaltFreezeOnBackground_delay_ms Finch param, default 0).
   */
  public static int getFreezeOnBackgroundDelayMs() {
    return CobaltContentBrowserClientJni.get().getFreezeOnBackgroundDelayMs();
  }

  /**
   * Returns whether the CobaltFlushStorageOnFreeze Finch feature is enabled. Requires native to be
   * initialized.
   */
  public static boolean isFlushStorageOnFreezeEnabled() {
    return CobaltContentBrowserClientJni.get().isFlushStorageOnFreezeEnabled();
  }

  /**
   * Returns whether the CobaltPlatformServicesOffUiThread Finch feature is enabled. Requires native
   * to be initialized.
   */
  public static boolean isPlatformServicesOffUiThreadEnabled() {
    return CobaltContentBrowserClientJni.get().isPlatformServicesOffUiThreadEnabled();
  }

  /**
   * Returns how long in milliseconds CobaltMediaSession keeps the Android MediaSession active after
   * the web MediaSession stops being controllable (CobaltDelayMediaSessionDeactivation_delay_ms
   * Finch param), or 0 if the CobaltDelayMediaSessionDeactivation Finch feature is disabled.
   * Requires native to be initialized.
   */
  public static int getMediaSessionDeactivationDelayMs() {
    return CobaltContentBrowserClientJni.get().getMediaSessionDeactivationDelayMs();
  }

  /**
   * Returns whether the CobaltDeduplicateMediaSessionUpdates Finch feature is enabled. Requires
   * native to be initialized.
   */
  public static boolean isDeduplicateMediaSessionUpdatesEnabled() {
    return CobaltContentBrowserClientJni.get().isDeduplicateMediaSessionUpdatesEnabled();
  }

  /**
   * Returns the maximum position drift in milliseconds tolerated before CobaltMediaSession re-sends
   * a PlaybackStateCompat update when CobaltDeduplicateMediaSessionUpdates is enabled
   * (CobaltDeduplicateMediaSessionUpdates_position_tolerance_ms Finch param, default 1000).
   *
   * <p>Only applies while playing. A paused or zero-speed position must match exactly.
   */
  public static int getMediaSessionPositionToleranceMs() {
    return CobaltContentBrowserClientJni.get().getMediaSessionPositionToleranceMs();
  }
}
