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

import android.content.Context;
import android.content.ContextWrapper;
import android.content.Intent;
import android.os.Bundle;
import dev.cobalt.coat.CobaltInterceptNavigationDelegateClient;
import java.util.ArrayList;
import java.util.List;
import org.chromium.base.ApplicationStatus;
import org.chromium.base.ContextUtils;
import org.chromium.components.external_intents.InterceptNavigationDelegateImpl;
import org.chromium.content_public.browser.WebContents;
import org.jni_zero.CalledByNative;

/** Test support for outbound_deep_link_browsertest.cc. */
public final class OutboundDeepLinkTestHelper {
  private static final List<String> sLaunchedIntents = new ArrayList<>();
  private static Context sOriginalContext;
  // Strongly held: native only keeps a weak reference to it.
  private static InterceptNavigationDelegateImpl sDelegate;

  private OutboundDeepLinkTestHelper() {}

  /**
   * Application context that records every intent that reaches an app. market:// intents are
   * recorded without being started, so the Play Store never covers the test. Other intents are
   * started for real; nothing on test devices handles them, so they fail as for a missing app.
   */
  private static final class LaunchRecordingContext extends ContextWrapper {
    LaunchRecordingContext(Context base) {
      super(base);
    }

    @Override
    public Context getApplicationContext() {
      return this;
    }

    @Override
    public void startActivity(Intent intent) {
      startActivity(intent, null);
    }

    @Override
    public void startActivity(Intent intent, Bundle options) {
      if (intent.getData() == null || !"market".equals(intent.getData().getScheme())) {
        super.startActivity(intent, options);
      }
      String pkg = intent.getPackage();
      sLaunchedIntents.add(intent.getDataString() + "|" + (pkg == null ? "" : pkg));
    }
  }

  @CalledByNative
  static void installLaunchRecorder() {
    sLaunchedIntents.clear();
    sOriginalContext = ContextUtils.getApplicationContext();
    ContextUtils.initApplicationContextForTests(new LaunchRecordingContext(sOriginalContext));
  }

  @CalledByNative
  static void uninstallLaunchRecorder() {
    if (sOriginalContext != null) {
      ContextUtils.initApplicationContextForTests(sOriginalContext);
      sOriginalContext = null;
    }
  }

  @CalledByNative
  static String[] getLaunchedIntents() {
    return sLaunchedIntents.toArray(new String[0]);
  }

  @CalledByNative
  static String getPackageName() {
    return ContextUtils.getApplicationContext().getPackageName();
  }

  /**
   * Wires //components/external_intents to |webContents| like CobaltActivity does in production,
   * but launching apps through the recording application context.
   */
  @CalledByNative
  static void attachInterceptNavigationDelegate(WebContents webContents) {
    sDelegate =
        new InterceptNavigationDelegateImpl(
            new CobaltInterceptNavigationDelegateClient(
                ApplicationStatus.getLastTrackedFocusedActivity(),
                webContents,
                ContextUtils.getApplicationContext()));
  }

  @CalledByNative
  static void detachInterceptNavigationDelegate() {
    if (sDelegate != null) {
      sDelegate.associateWithWebContents(null);
      sDelegate = null;
    }
  }
}
