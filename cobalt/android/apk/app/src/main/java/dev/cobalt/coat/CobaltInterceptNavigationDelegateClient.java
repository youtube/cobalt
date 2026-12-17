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

import android.app.Activity;
import android.content.Context;
import org.chromium.components.external_intents.ExternalNavigationHandler;
import org.chromium.components.external_intents.InterceptNavigationDelegateClient;
import org.chromium.components.external_intents.RedirectHandler;
import org.chromium.content_public.browser.LoadUrlParams;
import org.chromium.content_public.browser.WebContents;

/**
 * Cobalt's {@link InterceptNavigationDelegateClient}, which lets //components/external_intents (the
 * same code Chrome on Android uses) handle outbound deep links such as Chrome Android Intents
 * (intent://...#Intent;...;end) and market:// URLs. Cobalt has a single "tab", never incognito, and
 * is never a PWA.
 */
public class CobaltInterceptNavigationDelegateClient implements InterceptNavigationDelegateClient {
  private final Activity mActivity;
  private final WebContents mWebContents;
  private final Context mLaunchContext;
  private RedirectHandler mRedirectHandler;

  public CobaltInterceptNavigationDelegateClient(Activity activity, WebContents webContents) {
    this(activity, webContents, activity);
  }

  /**
   * @param launchContext the Context used to launch apps, |activity| in production. Tests pass a
   *     non-Activity Context to observe launches.
   */
  public CobaltInterceptNavigationDelegateClient(
      Activity activity, WebContents webContents, Context launchContext) {
    mActivity = activity;
    mWebContents = webContents;
    mLaunchContext = launchContext;
  }

  @Override
  public WebContents getWebContents() {
    return mWebContents;
  }

  @Override
  public ExternalNavigationHandler createExternalNavigationHandler() {
    return new ExternalNavigationHandler(
        new CobaltExternalNavigationDelegate(mLaunchContext, mWebContents));
  }

  @Override
  public RedirectHandler getOrCreateRedirectHandler() {
    if (mRedirectHandler == null) {
      mRedirectHandler = RedirectHandler.create();
    }
    return mRedirectHandler;
  }

  @Override
  public boolean isIncognito() {
    return false;
  }

  @Override
  public Activity getActivity() {
    return mActivity;
  }

  @Override
  public boolean wasTabLaunchedFromExternalApp() {
    return false;
  }

  @Override
  public boolean wasTabLaunchedFromLongPressInBackground() {
    return false;
  }

  @Override
  public void closeTab() {}

  @Override
  public void loadUrlIfPossible(LoadUrlParams loadUrlParams) {
    if (mWebContents.isDestroyed()) {
      return;
    }
    mWebContents.getNavigationController().loadUrl(loadUrlParams);
  }

  @Override
  public boolean isTabInPWA() {
    return false;
  }

  @Override
  public boolean isTabInBrowser() {
    return false;
  }

  @Override
  public boolean isInDesktopWindowingMode() {
    return false;
  }

  @Override
  public void startReparentingTask() {}
}
