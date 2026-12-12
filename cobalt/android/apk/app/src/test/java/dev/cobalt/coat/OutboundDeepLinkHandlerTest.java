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

import static com.google.common.truth.Truth.assertThat;
import static org.robolectric.Shadows.shadowOf;

import android.app.Application;
import android.content.ComponentName;
import android.content.ContextWrapper;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.pm.ActivityInfo;
import android.content.pm.ResolveInfo;
import dev.cobalt.coat.OutboundDeepLinkHandler.Outcome;
import java.util.Arrays;
import java.util.List;
import org.chromium.base.ContextUtils;
import org.chromium.base.test.util.HistogramWatcher;
import org.junit.After;
import org.junit.Before;
import org.junit.Test;
import org.junit.runner.RunWith;
import org.robolectric.RobolectricTestRunner;
import org.robolectric.RuntimeEnvironment;
import org.robolectric.shadows.ShadowApplication;
import org.robolectric.shadows.ShadowPackageManager;

/** Tests for {@link OutboundDeepLinkHandler}. */
@RunWith(RobolectricTestRunner.class)
public class OutboundDeepLinkHandlerTest {
  private static final String INTENT_URL =
      "intent://host.com/site#Intent;scheme=vnd.youtube;package=com.example.app;"
          + "component=com.example.app/.Evil;launchFlags=0x3;"
          + "S.browser_fallback_url=https%3A%2F%2Fexample.com%2Ffallback;end";

  private Application mApplication;
  private ShadowApplication mShadowApplication;

  @Before
  public void setUp() {
    mApplication = RuntimeEnvironment.getApplication();
    ContextUtils.initApplicationContextForTests(mApplication);
    mShadowApplication = shadowOf(mApplication);
  }

  @After
  public void tearDown() {
    OutboundDeepLinkHandler.setActivityResolverForTesting(null);
  }

  private static HistogramWatcher expectOutcome(@Outcome int outcome) {
    return HistogramWatcher.newSingleRecordWatcher(
        OutboundDeepLinkHandler.OUTCOME_HISTOGRAM, outcome);
  }

  @Test
  public void outcome_launchedApp() {
    try (HistogramWatcher ignored = expectOutcome(Outcome.LAUNCHED_APP)) {
      OutboundDeepLinkHandler.handleNavigation(INTENT_URL, true, "");
    }
  }

  @Test
  public void outcome_blockedNoGesture() {
    try (HistogramWatcher ignored = expectOutcome(Outcome.BLOCKED_NO_GESTURE)) {
      OutboundDeepLinkHandler.handleNavigation(INTENT_URL, false, "");
    }
  }

  @Test
  public void outcome_blockedBackground() {
    try (HistogramWatcher ignored = expectOutcome(Outcome.BLOCKED_BACKGROUND)) {
      OutboundDeepLinkHandler.handleNavigation(
          INTENT_URL, true, "", mApplication, /* inForeground= */ false);
    }
  }

  @Test
  public void outcome_blockedUnsafe() {
    try (HistogramWatcher ignored = expectOutcome(Outcome.BLOCKED_UNSAFE)) {
      OutboundDeepLinkHandler.handleNavigation(
          "intent://com.example.provider/secret#Intent;scheme=content;end", true, "");
    }
    try (HistogramWatcher ignored = expectOutcome(Outcome.BLOCKED_UNSAFE)) {
      OutboundDeepLinkHandler.handleNavigation(
          "intent://x#Intent;scheme=vnd.example;i.count=abc;end", true, "");
    }
  }

  @Test
  public void outcome_blockedAllowlist() {
    try (HistogramWatcher ignored = expectOutcome(Outcome.BLOCKED_ALLOWLIST)) {
      OutboundDeepLinkHandler.handleNavigation(INTENT_URL, true, "com.other.app");
    }
  }

  @Test
  public void outcome_appMissingLoadsFallback() {
    mShadowApplication.checkActivities(true);
    try (HistogramWatcher ignored = expectOutcome(Outcome.LOADED_FALLBACK)) {
      OutboundDeepLinkHandler.handleNavigation(INTENT_URL, true, "");
    }
  }

  @Test
  public void outcome_appMissingWithoutPlayStore_nothing() {
    mShadowApplication.checkActivities(true);
    try (HistogramWatcher ignored = expectOutcome(Outcome.NOTHING)) {
      OutboundDeepLinkHandler.handleNavigation(
          "intent://x#Intent;scheme=vnd.example;package=com.example.app;end", true, "");
    }
  }

  @Test
  public void outcome_marketUrlOpensPlayStore() {
    // market:// links are launched directly, so they count as an app launch.
    try (HistogramWatcher ignored = expectOutcome(Outcome.LAUNCHED_APP)) {
      OutboundDeepLinkHandler.handleNavigation("market://details?id=com.example.app", true, "");
    }
  }

  @Test
  public void withoutUserGesture_onlyReturnsFallback() {
    assertThat(OutboundDeepLinkHandler.handleNavigation(INTENT_URL, false, ""))
        .isEqualTo("https://example.com/fallback");
    assertThat(mShadowApplication.getNextStartedActivity()).isNull();
  }

  @Test
  public void intentUrl_launchesSanitizedIntent() {
    assertThat(OutboundDeepLinkHandler.handleNavigation(INTENT_URL, true, "")).isNull();

    Intent launched = mShadowApplication.getNextStartedActivity();
    assertThat(launched).isNotNull();
    assertThat(launched.getPackage()).isEqualTo("com.example.app");
    assertThat(launched.getDataString()).isEqualTo("vnd.youtube://host.com/site");
    assertThat(launched.getComponent()).isNull();
    assertThat(launched.hasCategory(Intent.CATEGORY_BROWSABLE)).isTrue();
    // launchFlags=0x3 (URI permission grants) are masked off, like Chrome does.
    assertThat(launched.getFlags()).isEqualTo(Intent.FLAG_ACTIVITY_NEW_TASK);
    assertThat(launched.getSelector()).isNull();
  }

  @Test
  public void unresolvableIntentToSelf_isTreatedAsMissingApp() {
    // Nothing in Cobalt handles it, so like Chrome it falls back to the http(s) fallback.
    mShadowApplication.checkActivities(true);
    String url =
        "intent://x#Intent;scheme=vnd.example;package="
            + mApplication.getPackageName()
            + ";S.browser_fallback_url=https%3A%2F%2Fexample.com%2Ff;end";
    assertThat(OutboundDeepLinkHandler.handleNavigation(url, true, ""))
        .isEqualTo("https://example.com/f");
  }

  @Test
  public void marketFallback_isIgnored() {
    String url =
        "intent://x#Intent;scheme=vnd.example;package=com.example.app;"
            + "S.browser_fallback_url=market%3A%2F%2Fdetails%3Fid%3Dcom.other.app;end";
    assertThat(OutboundDeepLinkHandler.handleNavigation(url, true, "")).isNull();
    Intent launched = mShadowApplication.getNextStartedActivity();
    assertThat(
            launched.getExtras() == null
                || !launched.getExtras().containsKey("browser_fallback_url"))
        .isTrue();
  }

  @Test
  public void customScheme_launchesViewIntent() {
    assertThat(OutboundDeepLinkHandler.handleNavigation("nflx://www.netflix.com/title/1", true, ""))
        .isNull();
    Intent launched = mShadowApplication.getNextStartedActivity();
    assertThat(launched.getAction()).isEqualTo(Intent.ACTION_VIEW);
    assertThat(launched.getDataString()).isEqualTo("nflx://www.netflix.com/title/1");
    assertThat(launched.hasCategory(Intent.CATEGORY_BROWSABLE)).isTrue();
  }

  @Test
  public void contentUri_isBlocked() {
    String url = "intent://com.example.provider/secret#Intent;scheme=content;end";
    assertThat(OutboundDeepLinkHandler.handleNavigation(url, true, "")).isNull();
    assertThat(mShadowApplication.getNextStartedActivity()).isNull();
  }

  @Test
  public void appNotInstalled_returnsHttpsFallback() {
    // Make startActivity() throw ActivityNotFoundException for unresolvable intents.
    mShadowApplication.checkActivities(true);
    assertThat(OutboundDeepLinkHandler.handleNavigation(INTENT_URL, true, ""))
        .isEqualTo("https://example.com/fallback");
  }

  @Test
  public void appNotInstalled_withoutFallback_triesPlayStore() {
    mShadowApplication.checkActivities(true);
    String url = "intent://x#Intent;scheme=vnd.example;package=com.example.app;end";
    assertThat(OutboundDeepLinkHandler.handleNavigation(url, true, "")).isNull();
    // Neither the app nor a Play Store are resolvable here, so nothing could be launched.
    assertThat(mShadowApplication.getNextStartedActivity()).isNull();
  }

  @Test
  public void allowlist_allowsListedPackage() {
    assertThat(
            OutboundDeepLinkHandler.handleNavigation(
                INTENT_URL, true, " com.other.app , com.example.app"))
        .isNull();
    Intent launched = mShadowApplication.getNextStartedActivity();
    assertThat(launched).isNotNull();
    assertThat(launched.getPackage()).isEqualTo("com.example.app");
  }

  @Test
  public void allowlist_blocksUnlistedPackage_onlyReturnsFallback() {
    assertThat(OutboundDeepLinkHandler.handleNavigation(INTENT_URL, true, "com.other.app"))
        .isEqualTo("https://example.com/fallback");
    assertThat(mShadowApplication.getNextStartedActivity()).isNull();
  }

  @Test
  public void allowlist_blocksIntentWithoutPackage() {
    String url = "intent://host/path#Intent;scheme=vnd.example;end";
    assertThat(OutboundDeepLinkHandler.handleNavigation(url, true, "com.example.app")).isNull();
    assertThat(mShadowApplication.getNextStartedActivity()).isNull();
  }

  @Test
  public void allowlist_checksMarketId() {
    assertThat(
            OutboundDeepLinkHandler.handleNavigation(
                "market://details?id=com.other.app", true, "com.example.app"))
        .isNull();
    assertThat(mShadowApplication.getNextStartedActivity()).isNull();

    assertThat(
            OutboundDeepLinkHandler.handleNavigation(
                "market://details?id=com.example.app", true, "com.example.app"))
        .isNull();
    Intent launched = mShadowApplication.getNextStartedActivity();
    assertThat(launched).isNotNull();
    assertThat(launched.getDataString()).isEqualTo("market://details?id=com.example.app");
  }

  @Test
  public void emptyAllowlist_allowsAnyPackage() {
    for (String allowlist : new String[] {"", " ", ",", null}) {
      assertThat(OutboundDeepLinkHandler.handleNavigation(INTENT_URL, true, allowlist)).isNull();
      Intent launched = mShadowApplication.getNextStartedActivity();
      assertThat(launched).isNotNull();
      assertThat(launched.getPackage()).isEqualTo("com.example.app");
    }
  }

  @Test
  public void allowlist_marketIntentCannotTargetAnotherPackage() {
    // id= is allowlisted, but package= would send the market:// URI to another app.
    String url =
        "intent://details?id=com.example.app#Intent;scheme=market;package=com.evil.app;end";
    assertThat(OutboundDeepLinkHandler.handleNavigation(url, true, "com.example.app")).isNull();
    assertThat(mShadowApplication.getNextStartedActivity()).isNull();
  }

  @Test
  public void allowlist_checksPlayStoreFallbackId() {
    mShadowApplication.checkActivities(true);
    String url =
        "intent://x#Intent;scheme=vnd.example;package=com.example.app;"
            + "S.browser_fallback_url=https%3A%2F%2Fplay.google.com%2Fstore%2Fapps%2Fdetails"
            + "%3Fid%3Dcom.other.app;end";
    // The Play Store app is not opened for an unlisted id; the web link is loaded instead.
    assertThat(OutboundDeepLinkHandler.handleNavigation(url, true, "com.example.app"))
        .isEqualTo("https://play.google.com/store/apps/details?id=com.other.app");
  }

  @Test
  public void inBackground_onlyReturnsFallback() {
    assertThat(
            OutboundDeepLinkHandler.handleNavigation(
                INTENT_URL, true, "", mApplication, /* inForeground= */ false))
        .isEqualTo("https://example.com/fallback");
    assertThat(mShadowApplication.getNextStartedActivity()).isNull();
  }

  @Test
  public void malformedTypedExtra_isIgnored() {
    String url = "intent://x#Intent;scheme=vnd.example;package=com.example.app;i.count=abc;end";
    assertThat(OutboundDeepLinkHandler.handleNavigation(url, true, "")).isNull();
    assertThat(mShadowApplication.getNextStartedActivity()).isNull();
  }

  @Test
  public void allowlist_opaqueMarketUri_isBlockedWithoutCrashing() {
    for (String url :
        new String[] {
          "market:details?id=com.example.app",
          "intent:details?id=com.example.app#Intent;scheme=market;end"
        }) {
      assertThat(OutboundDeepLinkHandler.handleNavigation(url, true, "com.example.app")).isNull();
    }
    assertThat(mShadowApplication.getNextStartedActivity()).isNull();
  }

  @Test
  public void allowlist_rejectsSmuggledOrNonDetailsMarketUris() {
    for (String url :
        new String[] {
          "market://details?id=com.example.app&id=com.evil.app",
          "market://search?q=com.evil.app&id=com.example.app"
        }) {
      assertThat(OutboundDeepLinkHandler.handleNavigation(url, true, "com.example.app")).isNull();
    }
    assertThat(mShadowApplication.getNextStartedActivity()).isNull();
  }

  @Test
  public void allowlist_pinsMarketUriToPlayStore() {
    assertThat(
            OutboundDeepLinkHandler.handleNavigation(
                "market://details?id=com.example.app", true, "com.example.app"))
        .isNull();
    assertThat(mShadowApplication.getNextStartedActivity().getPackage())
        .isEqualTo("com.android.vending");
  }

  @Test
  public void instantApps_areBlocked() {
    for (String url :
        new String[] {
          "intent://x#Intent;scheme=https;package=com.google.android.instantapps.supervisor;end",
          "intent://x#Intent;scheme=https;action=com.google.android.instantapps.START;end"
        }) {
      assertThat(OutboundDeepLinkHandler.handleNavigation(url, true, "")).isNull();
    }
    assertThat(mShadowApplication.getNextStartedActivity()).isNull();
  }

  @Test
  public void scriptSchemesInsideIntent_areBlocked() {
    for (String scheme : new String[] {"javascript", "data", "blob", "filesystem", "inline"}) {
      String url = "intent://x#Intent;scheme=" + scheme + ";package=com.example.app;end";
      assertThat(OutboundDeepLinkHandler.handleNavigation(url, true, "")).isNull();
    }
    assertThat(mShadowApplication.getNextStartedActivity()).isNull();
  }

  @Test
  public void allowlist_marketIntentWithSelector_stripsSelectorAndPinsToPlayStore() {
    String url =
        "intent://details?id=com.example.app#Intent;scheme=market;SEL;"
            + "action=android.intent.action.VIEW;"
            + "S.browser_fallback_url=https%3A%2F%2Fexample.com;end";
    assertThat(OutboundDeepLinkHandler.handleNavigation(url, true, "com.example.app")).isNull();
    Intent launched = mShadowApplication.getNextStartedActivity();
    assertThat(launched).isNotNull();
    assertThat(launched.getSelector()).isNull();
    assertThat(launched.getPackage()).isEqualTo("com.android.vending");
    assertThat(launched.getDataString()).isEqualTo("market://details?id=com.example.app");
  }

  @Test
  public void allowlist_rejectsQueryKeySmugglingAndExtraPathSegments() {
    for (String url :
        new String[] {
          "market://details?id=com.example.app&%69d=com.evil.app",
          "market://details?id=com.example.app&ID=com.evil.app",
          "market://details/search?q=evil&id=com.example.app"
        }) {
      assertThat(OutboundDeepLinkHandler.handleNavigation(url, true, "com.example.app")).isNull();
    }
    assertThat(mShadowApplication.getNextStartedActivity()).isNull();

    // Play Store web fallbacks with smuggled keys or extra path segments must not open Play Store.
    mShadowApplication.checkActivities(true);
    String[] badFallbacks = {
      "https://play.google.com/store/apps/details?id=com.example.app&%69d=com.evil.app",
      "https://play.google.com/store/apps/details?id=com.example.app&ID=com.evil.app",
      "https://play.google.com/store/apps/details/extra?id=com.example.app",
    };
    for (String badFallback : badFallbacks) {
      String encoded = android.net.Uri.encode(badFallback);
      String intentUrl =
          "intent://x#Intent;scheme=vnd.example;package=com.example.app;"
              + "S.browser_fallback_url="
              + encoded
              + ";end";
      assertThat(OutboundDeepLinkHandler.handleNavigation(intentUrl, true, "com.example.app"))
          .isEqualTo(badFallback);
      assertThat(mShadowApplication.getNextStartedActivity()).isNull();
    }
  }

  @Test
  public void allowlist_unresolvableMarketIntent_doesNotOpenPlayStoreForVending() {
    mShadowApplication.checkActivities(true);
    // Register Play Store for normal market://details intents, but not the bogus category.
    ShadowPackageManager shadowPm = shadowOf(mApplication.getPackageManager());
    ComponentName vending = new ComponentName("com.android.vending", "com.android.vending.Asset");
    shadowPm.addActivityIfNotPresent(vending);
    IntentFilter filter = new IntentFilter(Intent.ACTION_VIEW);
    filter.addCategory(Intent.CATEGORY_DEFAULT);
    filter.addCategory(Intent.CATEGORY_BROWSABLE);
    filter.addDataScheme("market");
    shadowPm.addIntentFilterForActivity(vending, filter);

    String url =
        "intent://details?id=com.example.app#Intent;scheme=market;"
            + "category=nonexistent.category;end";
    assertThat(OutboundDeepLinkHandler.handleNavigation(url, true, "com.example.app")).isNull();
    assertThat(mShadowApplication.getNextStartedActivity()).isNull();
  }

  @Test
  public void navigationToSelf_directMatch_blocksLaunchAndDoesNotOpenPlayStore() {
    mShadowApplication.checkActivities(true);
    ShadowPackageManager shadowPm = shadowOf(mApplication.getPackageManager());
    ComponentName selfActivity =
        new ComponentName(mApplication.getPackageName(), "dev.cobalt.app.MainActivity");
    shadowPm.addActivityIfNotPresent(selfActivity);
    IntentFilter filter = new IntentFilter(Intent.ACTION_VIEW);
    filter.addCategory(Intent.CATEGORY_DEFAULT);
    filter.addCategory(Intent.CATEGORY_BROWSABLE);
    filter.addDataScheme("https");
    filter.addDataAuthority("www.youtube.com", null);
    shadowPm.addIntentFilterForActivity(selfActivity, filter);

    // With fallback: loads fallback, does not launch self.
    String withFallback =
        "intent://www.youtube.com/tv#Intent;scheme=https;package="
            + mApplication.getPackageName()
            + ";S.browser_fallback_url=https%3A%2F%2Fexample.com%2Ff;end";
    assertThat(OutboundDeepLinkHandler.handleNavigation(withFallback, true, ""))
        .isEqualTo("https://example.com/f");
    assertThat(mShadowApplication.getNextStartedActivity()).isNull();

    // Without fallback: does not launch self and does not open Play Store.
    String withoutFallback =
        "intent://www.youtube.com/tv#Intent;scheme=https;package="
            + mApplication.getPackageName()
            + ";end";
    assertThat(OutboundDeepLinkHandler.handleNavigation(withoutFallback, true, "")).isNull();
    assertThat(mShadowApplication.getNextStartedActivity()).isNull();
  }

  @Test
  public void navigationToSelf_chooserContainingSelf_blocksLaunchAndDoesNotOpenPlayStore() {
    ResolveInfo selfInfo = new ResolveInfo();
    selfInfo.activityInfo = new ActivityInfo();
    selfInfo.activityInfo.packageName = mApplication.getPackageName();
    selfInfo.activityInfo.name = "dev.cobalt.app.MainActivity";

    ResolveInfo otherInfo = new ResolveInfo();
    otherInfo.activityInfo = new ActivityInfo();
    otherInfo.activityInfo.packageName = "com.other.app";
    otherInfo.activityInfo.name = "com.other.app.OtherActivity";

    ResolveInfo chooserInfo = new ResolveInfo();
    chooserInfo.activityInfo = new ActivityInfo();
    chooserInfo.activityInfo.packageName = "android";
    chooserInfo.activityInfo.name = "com.android.internal.app.ResolverActivity";

    OutboundDeepLinkHandler.setActivityResolverForTesting(
        new OutboundDeepLinkHandler.ActivityResolverForTesting() {
          @Override
          public List<ResolveInfo> queryIntentActivities(Intent intent, int flags) {
            return Arrays.asList(selfInfo, otherInfo);
          }

          @Override
          public ResolveInfo resolveActivity(Intent intent, int flags) {
            return chooserInfo;
          }
        });

    String url = "intent://www.youtube.com/tv#Intent;scheme=https;end";
    assertThat(OutboundDeepLinkHandler.handleNavigation(url, true, "")).isNull();
    assertThat(mShadowApplication.getNextStartedActivity()).isNull();
  }

  @Test
  public void launchFailed_securityException_doesNotOpenPlayStore() {
    final int[] startCount = {0};
    ContextWrapper failingContext =
        new ContextWrapper(mApplication) {
          @Override
          public void startActivity(Intent intent) {
            startCount[0]++;
            throw new SecurityException("permission denied");
          }
        };

    // Without fallback: SecurityException (LaunchResult.FAILED) must not fall through to Play
    // Store.
    String withoutFallback = "intent://x#Intent;scheme=vnd.example;package=com.example.app;end";
    assertThat(
            OutboundDeepLinkHandler.handleNavigation(
                withoutFallback, true, "", failingContext, /* inForeground= */ true))
        .isNull();
    assertThat(startCount[0]).isEqualTo(1);

    // With fallback: returns fallback without opening Play Store.
    assertThat(
            OutboundDeepLinkHandler.handleNavigation(
                INTENT_URL, true, "", failingContext, /* inForeground= */ true))
        .isEqualTo("https://example.com/fallback");
    assertThat(startCount[0]).isEqualTo(2);
  }
}
