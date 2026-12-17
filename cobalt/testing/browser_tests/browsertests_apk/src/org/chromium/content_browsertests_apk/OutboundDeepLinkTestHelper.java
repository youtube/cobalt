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

import android.content.Intent;
import android.content.pm.ActivityInfo;
import android.content.pm.ResolveInfo;
import android.database.Cursor;
import android.net.Uri;
import dev.cobalt.coat.OutboundDeepLinkHandler;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import org.chromium.base.ApplicationState;
import org.chromium.base.ApplicationStatus;
import org.chromium.base.ContextUtils;
import org.chromium.base.PackageManagerUtils;
import org.jni_zero.CalledByNative;

/** Test support for outbound_deep_link_browsertest.cc. */
public final class OutboundDeepLinkTestHelper {
  private static final List<String> sLaunchedIntents = new ArrayList<>();

  private OutboundDeepLinkTestHelper() {}

  @CalledByNative
  static void installLaunchRecorder() {
    sLaunchedIntents.clear();
    // Records every intent that reaches an app. market:// intents are recorded without being
    // started, so the Play Store never covers the test. Other intents are started for real through
    // the production launch context (the Activity), reaching the placebo app if it handles them;
    // they are only recorded if startActivity() does not throw.
    OutboundDeepLinkHandler.setActivityStarterForTesting(
        (context, intent) -> {
          if (intent.getData() == null || !"market".equals(intent.getData().getScheme())) {
            context.startActivity(intent);
          }
          String pkg = intent.getPackage();
          sLaunchedIntents.add(intent.getDataString() + "|" + (pkg == null ? "" : pkg));
        });
    // cobalt_browsertests' manifest omits MainActivity's https://www.youtube.com intent filter, so
    // simulate it here to exercise OutboundDeepLinkHandler.isNavigationToSelf() end-to-end.
    String selfPackage = ContextUtils.getApplicationContext().getPackageName();
    OutboundDeepLinkHandler.setActivityResolverForTesting(
        new OutboundDeepLinkHandler.ActivityResolverForTesting() {
          private boolean matchesSelfFilter(Intent intent) {
            Uri data = intent.getData();
            return Intent.ACTION_VIEW.equals(intent.getAction())
                && data != null
                && "https".equalsIgnoreCase(data.getScheme())
                && "www.youtube.com".equalsIgnoreCase(data.getHost())
                && (intent.getPackage() == null || selfPackage.equals(intent.getPackage()));
          }

          private ResolveInfo selfResolveInfo() {
            ResolveInfo info = new ResolveInfo();
            info.activityInfo = new ActivityInfo();
            info.activityInfo.packageName = selfPackage;
            info.activityInfo.name = "dev.cobalt.app.MainActivity";
            return info;
          }

          @Override
          public List<ResolveInfo> queryIntentActivities(Intent intent, int flags) {
            if (matchesSelfFilter(intent)) {
              return Collections.singletonList(selfResolveInfo());
            }
            return PackageManagerUtils.queryIntentActivities(intent, flags);
          }

          @Override
          public ResolveInfo resolveActivity(Intent intent, int flags) {
            if (matchesSelfFilter(intent)) {
              return selfResolveInfo();
            }
            return PackageManagerUtils.resolveActivity(intent, flags);
          }
        });
  }

  @CalledByNative
  static void uninstallLaunchRecorder() {
    OutboundDeepLinkHandler.setActivityResolverForTesting(null);
    OutboundDeepLinkHandler.setActivityStarterForTesting(null);
  }

  @CalledByNative
  static String[] getLaunchedIntents() {
    return sLaunchedIntents.toArray(new String[0]);
  }

  @CalledByNative
  static String getPackageName() {
    return ContextUtils.getApplicationContext().getPackageName();
  }

  // The placebo destination app, cobalt/android/testing/deep_link_placebo_target.
  private static final Uri PLACEBO_RECEIVED_INTENTS =
      Uri.parse("content://dev.cobalt.deeplinkplacebotarget.received");

  /**
   * Intents received by the placebo app, one "activity|action|data|categories|flags|has_selector|
   * extras|referrer|type" row each; null if the placebo app is not installed.
   */
  @CalledByNative
  static String[] getPlaceboReceivedIntents() {
    try (Cursor cursor =
        ContextUtils.getApplicationContext()
            .getContentResolver()
            .query(PLACEBO_RECEIVED_INTENTS, null, null, null, null)) {
      if (cursor == null) {
        return null;
      }
      List<String> rows = new ArrayList<>();
      while (cursor.moveToNext()) {
        List<String> columns = new ArrayList<>();
        for (int i = 0; i < cursor.getColumnCount(); i++) {
          columns.add(String.valueOf(cursor.getString(i)));
        }
        rows.add(String.join("|", columns));
      }
      return rows.toArray(new String[0]);
    }
  }

  @CalledByNative
  static void clearPlaceboReceivedIntents() {
    ContextUtils.getApplicationContext()
        .getContentResolver()
        .delete(PLACEBO_RECEIVED_INTENTS, null, null);
  }

  @CalledByNative
  static boolean isCobaltInForeground() {
    return ApplicationStatus.getStateForApplication() == ApplicationState.HAS_RUNNING_ACTIVITIES;
  }
}
