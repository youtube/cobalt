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

import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertTrue;
import static org.mockito.Mockito.mock;
import static org.mockito.Mockito.never;
import static org.mockito.Mockito.times;
import static org.mockito.Mockito.verify;
import static org.mockito.Mockito.when;

import android.os.Handler;
import android.os.Looper;
import java.time.Duration;
import java.util.concurrent.atomic.AtomicReference;
import org.chromium.content_public.browser.WebContents;
import org.junit.After;
import org.junit.Before;
import org.junit.Test;
import org.junit.runner.RunWith;
import org.robolectric.RobolectricTestRunner;
import org.robolectric.shadows.ShadowLooper;

/** Robolectric unit tests for {@link BackgroundFreezeController}. */
@RunWith(RobolectricTestRunner.class)
public class BackgroundFreezeControllerTest {
  private Handler mHandler;
  private CobaltContentBrowserClient.Natives mNatives;
  private WebContents mWebContents;
  private AtomicReference<WebContents> mWebContentsRef;

  @Before
  public void setUp() {
    mHandler = new Handler(Looper.getMainLooper());
    mNatives = mock(CobaltContentBrowserClient.Natives.class);
    CobaltContentBrowserClientJni.setInstanceForTesting(mNatives);
    mWebContents = mock(WebContents.class);
    mWebContentsRef = new AtomicReference<>(mWebContents);
  }

  @After
  public void tearDown() {
    CobaltContentBrowserClientJni.setInstanceForTesting(null);
  }

  @Test
  public void scheduleFreeze_flagOn_dispatchesFreezeAndFlushAfterDelay() {
    BackgroundFreezeController controller =
        new BackgroundFreezeController(mHandler, mWebContentsRef::get, () -> true);

    controller.scheduleFreeze(1500);
    assertTrue(controller.hasPendingFreeze());
    verify(mNatives, never()).freezeAndFlushCookiesAndLocalStorage(mWebContents);
    verify(mWebContents, never()).onFreeze();

    ShadowLooper.shadowMainLooper().idleFor(Duration.ofMillis(1500));

    assertFalse(controller.hasPendingFreeze());
    verify(mNatives, times(1)).freezeAndFlushCookiesAndLocalStorage(mWebContents);
    verify(mWebContents, never()).onFreeze();
  }

  @Test
  public void scheduleFreeze_flagOff_dispatchesWebContentsOnFreezeAfterDelay() {
    BackgroundFreezeController controller =
        new BackgroundFreezeController(mHandler, mWebContentsRef::get, () -> false);

    controller.scheduleFreeze(1500);
    assertTrue(controller.hasPendingFreeze());

    ShadowLooper.shadowMainLooper().idleFor(Duration.ofMillis(1500));

    assertFalse(controller.hasPendingFreeze());
    verify(mWebContents, times(1)).onFreeze();
    verify(mNatives, never()).freezeAndFlushCookiesAndLocalStorage(mWebContents);
  }

  @Test
  public void cancelPendingFreeze_preventsScheduledDispatch() {
    BackgroundFreezeController controller =
        new BackgroundFreezeController(mHandler, mWebContentsRef::get, () -> true);

    controller.scheduleFreeze(1500);
    assertTrue(controller.hasPendingFreeze());
    controller.cancelPendingFreeze();
    assertFalse(controller.hasPendingFreeze());

    ShadowLooper.shadowMainLooper().idleFor(Duration.ofMillis(1500));

    verify(mNatives, never()).freezeAndFlushCookiesAndLocalStorage(mWebContents);
    verify(mWebContents, never()).onFreeze();
  }

  @Test
  public void scheduleFreeze_overlappingCalls_replacesPreviousRunnable() {
    BackgroundFreezeController controller =
        new BackgroundFreezeController(mHandler, mWebContentsRef::get, () -> true);

    controller.scheduleFreeze(1500);
    controller.scheduleFreeze(500);

    ShadowLooper.shadowMainLooper().idleFor(Duration.ofMillis(500));
    verify(mNatives, times(1)).freezeAndFlushCookiesAndLocalStorage(mWebContents);

    ShadowLooper.shadowMainLooper().idleFor(Duration.ofMillis(1500));
    verify(mNatives, times(1)).freezeAndFlushCookiesAndLocalStorage(mWebContents);
  }

  @Test
  public void scheduleFreeze_nullWebContentsAtFireTime_flagOnStillCallsNativeFallback() {
    BackgroundFreezeController controller =
        new BackgroundFreezeController(mHandler, mWebContentsRef::get, () -> true);

    controller.scheduleFreeze(1500);
    mWebContentsRef.set(null);

    ShadowLooper.shadowMainLooper().idleFor(Duration.ofMillis(1500));

    verify(mNatives, times(1)).freezeAndFlushCookiesAndLocalStorage(null);
    verify(mWebContents, never()).onFreeze();
  }

  @Test
  public void scheduleFreeze_nullWebContentsAtFireTime_flagOffIsNoOp() {
    BackgroundFreezeController controller =
        new BackgroundFreezeController(mHandler, mWebContentsRef::get, () -> false);

    controller.scheduleFreeze(1500);
    mWebContentsRef.set(null);

    ShadowLooper.shadowMainLooper().idleFor(Duration.ofMillis(1500));

    verify(mWebContents, never()).onFreeze();
    verify(mNatives, never()).freezeAndFlushCookiesAndLocalStorage(null);
  }

  @Test
  public void scheduleFreeze_destroyedWebContentsAtFireTime_flagOffSkipsOnFreeze() {
    BackgroundFreezeController controller =
        new BackgroundFreezeController(mHandler, mWebContentsRef::get, () -> false);
    when(mWebContents.isDestroyed()).thenReturn(true);

    controller.scheduleFreeze(1500);
    ShadowLooper.shadowMainLooper().idleFor(Duration.ofMillis(1500));

    verify(mWebContents, never()).onFreeze();
    verify(mNatives, never()).freezeAndFlushCookiesAndLocalStorage(mWebContents);
  }
}
