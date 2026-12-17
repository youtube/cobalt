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

import static dev.cobalt.util.Log.TAG;

import android.app.Activity;
import android.content.ActivityNotFoundException;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.content.pm.ResolveInfo;
import android.net.Uri;
import android.text.TextUtils;
import androidx.annotation.IntDef;
import androidx.annotation.Nullable;
import androidx.annotation.VisibleForTesting;
import dev.cobalt.util.Log;
import java.lang.annotation.Retention;
import java.lang.annotation.RetentionPolicy;
import java.net.URISyntaxException;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;
import java.util.Set;
import org.chromium.base.ApplicationState;
import org.chromium.base.ApplicationStatus;
import org.chromium.base.ContextUtils;
import org.chromium.base.IntentUtils;
import org.chromium.base.PackageManagerUtils;
import org.chromium.base.metrics.RecordHistogram;
import org.chromium.content_public.browser.WebContents;
import org.chromium.ui.base.WindowAndroid;
import org.jni_zero.CalledByNative;
import org.jni_zero.JNINamespace;

/**
 * Handles outbound ("web-to-app") deep links: Chrome Android Intents
 * (https://developer.chrome.com/docs/android/intents), market:// links and any other non-web scheme
 * (e.g. nflx://, mailto:).
 *
 * <p>The decisions mirror Chrome's //components/external_intents ExternalNavigationHandler for the
 * cases that apply to Cobalt (a single, non-incognito "tab" on TV):
 *
 * <ul>
 *   <li>Only an http(s) {@code S.browser_fallback_url} is honored; other fallbacks are ignored.
 *   <li>If an app may not be launched (no user gesture, package not allowlisted, unsafe intent),
 *       the http(s) fallback, if any, is loaded in Cobalt instead. This is no different from the
 *       page navigating itself.
 *   <li>If the app is missing, an http(s) fallback is loaded, except Play Store web links
 *       (https://play.google.com/store/apps/details?id=...) which open the Play Store app. Without
 *       a fallback, {@code market://details?id=<package>&referrer=...} is opened.
 * </ul>
 *
 * <p>Intents are sanitized before launch like Chrome does: BROWSABLE is forced, explicit components
 * and selectors are removed, page-controlled flags are masked, intents with
 * file:/content:/browser-internal data are rejected, and intents that would launch Cobalt itself
 * are not launched.
 */
@JNINamespace("cobalt")
public final class OutboundDeepLinkHandler {
  private static final String MARKET_SCHEME = "market";
  private static final String EXTRA_BROWSER_FALLBACK_URL = "browser_fallback_url";
  private static final String EXTRA_MARKET_REFERRER = "market_referrer";
  private static final String PLAY_HOSTNAME = "play.google.com";
  private static final String PLAY_APP_PATH = "/store/apps/details";
  private static final String PLAY_PACKAGE_PARAM = "id";
  private static final String PLAY_REFERRER_PARAM = "referrer";
  private static final String PLAY_APP_PACKAGE = "com.android.vending";
  // Same as ExternalNavigationHandler.INSTANT_APP_SUPERVISOR_PKG / INSTANT_APP_START_ACTIONS.
  private static final String INSTANT_APP_SUPERVISOR_PACKAGE =
      "com.google.android.instantapps.supervisor";
  private static final String[] INSTANT_APP_START_ACTIONS = {
    "com.google.android.instantapps.START",
    "com.google.android.instantapps.nmr1.INSTALL",
    "com.google.android.instantapps.nmr1.VIEW"
  };

  // Same as ExternalNavigationHandler.ALLOWED_INTENT_FLAGS.
  private static final int ALLOWED_INTENT_FLAGS =
      Intent.FLAG_EXCLUDE_STOPPED_PACKAGES
          | Intent.FLAG_ACTIVITY_CLEAR_TOP
          | Intent.FLAG_ACTIVITY_SINGLE_TOP
          | Intent.FLAG_ACTIVITY_MATCH_EXTERNAL
          | Intent.FLAG_ACTIVITY_NEW_TASK
          | Intent.FLAG_ACTIVITY_MULTIPLE_TASK
          | Intent.FLAG_ACTIVITY_NEW_DOCUMENT
          | Intent.FLAG_ACTIVITY_RETAIN_IN_RECENTS
          | Intent.FLAG_ACTIVITY_LAUNCH_ADJACENT;

  /** Overrides intent resolution in tests whose APK manifest omits MainActivity's filters. */
  public interface ActivityResolverForTesting {
    List<ResolveInfo> queryIntentActivities(Intent intent, int flags);

    @Nullable
    ResolveInfo resolveActivity(Intent intent, int flags);
  }

  /** Replaces Context.startActivity() in tests, e.g. to record launches. */
  public interface ActivityStarterForTesting {
    void startActivity(Context context, Intent intent);
  }

  /**
   * What happened to an outbound deep link, recorded in Cobalt.OutboundDeepLink.Outcome. These
   * values are persisted to logs. Entries should not be renumbered and numeric values should never
   * be reused. Keep in sync with CobaltOutboundDeepLinkOutcome in
   * tools/metrics/histograms/metadata/cobalt/enums.xml.
   */
  @IntDef({
    Outcome.LAUNCHED_APP,
    Outcome.OPENED_PLAY_STORE,
    Outcome.LOADED_FALLBACK,
    Outcome.BLOCKED_BACKGROUND,
    Outcome.BLOCKED_NO_GESTURE,
    Outcome.BLOCKED_UNSAFE,
    Outcome.BLOCKED_ALLOWLIST,
    Outcome.BLOCKED_SELF,
    Outcome.LAUNCH_FAILED,
    Outcome.NOTHING
  })
  @Retention(RetentionPolicy.SOURCE)
  @VisibleForTesting
  @interface Outcome {
    /** The target app was launched. */
    int LAUNCHED_APP = 0;

    /** The app is missing; its Play Store page was opened. */
    int OPENED_PLAY_STORE = 1;

    /** The app is missing; the http(s) fallback was loaded. */
    int LOADED_FALLBACK = 2;

    /** Cobalt was in the background. */
    int BLOCKED_BACKGROUND = 3;

    /** No user gesture, a back/forward navigation, or a hidden initiator frame. */
    int BLOCKED_NO_GESTURE = 4;

    /** Malformed URL, unsafe scheme or Instant Apps intent. */
    int BLOCKED_UNSAFE = 5;

    /** The target package is not on the allowlist. */
    int BLOCKED_ALLOWLIST = 6;

    /** The intent would open Cobalt itself. */
    int BLOCKED_SELF = 7;

    /** An installed app could not be launched. */
    int LAUNCH_FAILED = 8;

    /** The app is missing, and there was no fallback and no Play Store page to open. */
    int NOTHING = 9;

    int COUNT = 10;
  }

  @VisibleForTesting static final String OUTCOME_HISTOGRAM = "Cobalt.OutboundDeepLink.Outcome";

  private static @Nullable ActivityStarterForTesting sActivityStarterForTesting;
  private static @Nullable ActivityResolverForTesting sActivityResolverForTesting;

  private OutboundDeepLinkHandler() {}

  /**
   * Handles an outbound deep link navigation.
   *
   * @param url the navigation URL, with a non-web scheme (intent:, market:, nflx:, ...).
   * @param hasUserGesture whether an app may be launched: the navigation (chain) has a user
   *     gesture, is not a back/forward navigation and was not started by a hidden frame.
   * @param allowedPackages comma-separated packages that may be targeted; empty allows any.
   * @return an http(s) URL that native should load in the current WebContents, or null if nothing
   *     else needs to happen.
   */
  @CalledByNative
  @Nullable
  static String handleNavigation(
      String url,
      boolean hasUserGesture,
      @Nullable String allowedPackages,
      @Nullable WebContents webContents) {
    try {
      return handleNavigation(
          url, hasUserGesture, allowedPackages, getLaunchContext(webContents), isInForeground());
    } catch (RuntimeException e) {
      // An exception must never unwind into native code.
      Log.e(TAG, "Failed to handle outbound deep link: " + e);
      return null;
    }
  }

  @VisibleForTesting
  @Nullable
  static String handleNavigation(
      String url, boolean hasUserGesture, @Nullable String allowedPackages) {
    return handleNavigation(
        url, hasUserGesture, allowedPackages, ContextUtils.getApplicationContext(), true);
  }

  @VisibleForTesting
  @Nullable
  static String handleNavigation(
      String url,
      boolean hasUserGesture,
      @Nullable String allowedPackages,
      Context context,
      boolean inForeground) {
    Intent intent;
    try {
      intent =
          url.regionMatches(/* ignoreCase= */ true, 0, "intent:", 0, 7)
              ? Intent.parseUri(url, Intent.URI_INTENT_SCHEME)
              : new Intent(Intent.ACTION_VIEW, Uri.parse(url));
    } catch (URISyntaxException | RuntimeException e) {
      Log.w(TAG, "Malformed outbound deep link.");
      return recordOutcome(Outcome.BLOCKED_UNSAFE, null);
    }
    String fallbackUrl = getHttpOrHttpsFallbackUrl(intent);
    IntentUtils.safeRemoveExtra(intent, EXTRA_BROWSER_FALLBACK_URL);

    if (!inForeground) {
      // Like ExternalNavigationHandler.blockExternalNavWhileBackgrounded().
      Log.w(TAG, "Outbound deep link while Cobalt is in the background: not launching.");
      return recordOutcome(Outcome.BLOCKED_BACKGROUND, fallbackUrl);
    }
    if (!hasUserGesture) {
      Log.w(TAG, "Outbound deep link without a user gesture: not launching an app.");
      return recordOutcome(Outcome.BLOCKED_NO_GESTURE, fallbackUrl);
    }
    if (!sanitize(intent)) {
      Log.w(TAG, "Unsafe outbound deep link: not launching.");
      return recordOutcome(Outcome.BLOCKED_UNSAFE, fallbackUrl);
    }
    Set<String> allowed = parseAllowedPackages(allowedPackages);
    if (!isAllowedTarget(intent, allowed)) {
      Log.w(TAG, "Outbound deep link to a package that is not allowlisted: not launching.");
      return recordOutcome(Outcome.BLOCKED_ALLOWLIST, fallbackUrl);
    }
    if (isNavigationToSelf(context, intent)) {
      Log.w(TAG, "Outbound deep link resolves to Cobalt itself: not launching.");
      return recordOutcome(Outcome.BLOCKED_SELF, fallbackUrl);
    }
    @LaunchResult int result = startActivity(context, intent);
    if (result == LaunchResult.LAUNCHED) {
      return recordOutcome(Outcome.LAUNCHED_APP, null);
    }
    if (result == LaunchResult.FAILED) {
      // An installed app failed to launch: like Chrome, don't send the user to the Play Store.
      return recordOutcome(Outcome.LAUNCH_FAILED, fallbackUrl);
    }

    // The target app is not installed (or cannot handle the intent).
    if (fallbackUrl != null) {
      Uri fallback = Uri.parse(fallbackUrl);
      String playPackage = getSinglePlayPackage(fallback);
      if (isPlayStoreAppUrl(fallback)
          && !TextUtils.isEmpty(playPackage)
          && isAllowedPackage(playPackage, allowed)) {
        String referrer = fallback.getQueryParameter(PLAY_REFERRER_PARAM);
        if (TextUtils.isEmpty(referrer)) {
          referrer = getMarketReferrer(context, intent);
        }
        if (launchMarket(context, buildCanonicalMarketUri(playPackage, referrer))) {
          return recordOutcome(Outcome.OPENED_PLAY_STORE, null);
        }
      }
      return recordOutcome(Outcome.LOADED_FALLBACK, fallbackUrl);
    }
    String targetPackage = intent.getPackage();
    Uri data = intent.getData();
    boolean isMarketIntent = data != null && MARKET_SCHEME.equalsIgnoreCase(data.getScheme());
    if (!isMarketIntent
        && !TextUtils.isEmpty(targetPackage)
        && !PLAY_APP_PACKAGE.equals(targetPackage)
        && isAllowedPackage(targetPackage, allowed)
        && launchMarket(
            context, buildCanonicalMarketUri(targetPackage, getMarketReferrer(context, intent)))) {
      return recordOutcome(Outcome.OPENED_PLAY_STORE, null);
    }
    return recordOutcome(Outcome.NOTHING, null);
  }

  /** Records |outcome| and returns |fallbackUrl|, for use in return statements. */
  @Nullable
  private static String recordOutcome(@Outcome int outcome, @Nullable String fallbackUrl) {
    RecordHistogram.recordEnumeratedHistogram(OUTCOME_HISTOGRAM, outcome, Outcome.COUNT);
    return fallbackUrl;
  }

  @Nullable
  private static String getHttpOrHttpsFallbackUrl(Intent intent) {
    String fallbackUrl = IntentUtils.safeGetStringExtra(intent, EXTRA_BROWSER_FALLBACK_URL);
    if (TextUtils.isEmpty(fallbackUrl)) {
      return null;
    }
    String scheme = Uri.parse(fallbackUrl).getScheme();
    return "https".equalsIgnoreCase(scheme) || "http".equalsIgnoreCase(scheme) ? fallbackUrl : null;
  }

  /**
   * The single id= package of a hierarchical market:// or Play Store URL, or null. Rejects
   * duplicate id= query keys (matched case-insensitively and after percent-decoding) to prevent
   * query-key smuggling.
   */
  @Nullable
  private static String getSinglePlayPackage(Uri uri) {
    if (!uri.isHierarchical()) {
      return null;
    }
    String encodedQuery = uri.getEncodedQuery();
    if (TextUtils.isEmpty(encodedQuery)) {
      return null;
    }
    String foundId = null;
    for (String pair : encodedQuery.split("&", -1)) {
      int eq = pair.indexOf('=');
      String rawKey = eq >= 0 ? pair.substring(0, eq) : pair;
      if (PLAY_PACKAGE_PARAM.equalsIgnoreCase(Uri.decode(rawKey))) {
        if (foundId != null || eq < 0) {
          return null;
        }
        String value = Uri.decode(pair.substring(eq + 1));
        if (TextUtils.isEmpty(value)) {
          return null;
        }
        foundId = value;
      }
    }
    return foundId;
  }

  private static Uri buildCanonicalMarketUri(String packageId, @Nullable String referrer) {
    Uri.Builder market =
        new Uri.Builder()
            .scheme(MARKET_SCHEME)
            .authority("details")
            .appendQueryParameter(PLAY_PACKAGE_PARAM, packageId);
    if (!TextUtils.isEmpty(referrer)) {
      market.appendQueryParameter(PLAY_REFERRER_PARAM, referrer);
    }
    return market.build();
  }

  private static boolean isPlayStoreAppUrl(Uri url) {
    String path = url.getPath();
    return url.isHierarchical()
        && PLAY_HOSTNAME.equalsIgnoreCase(url.getHost())
        && (PLAY_APP_PATH.equals(path) || (PLAY_APP_PATH + "/").equals(path))
        && getSinglePlayPackage(url) != null;
  }

  private static String getMarketReferrer(Context context, Intent intent) {
    String referrer = IntentUtils.safeGetStringExtra(intent, EXTRA_MARKET_REFERRER);
    return TextUtils.isEmpty(referrer) ? context.getPackageName() : referrer;
  }

  /** Opens |marketUri| in the Play Store app, like ExternalNavigationHandler.sendIntentToMarket. */
  private static boolean launchMarket(Context context, Uri marketUri) {
    Intent intent = new Intent(Intent.ACTION_VIEW, marketUri);
    intent.setPackage(PLAY_APP_PACKAGE);
    return sanitize(intent) && startActivity(context, intent) == LaunchResult.LAUNCHED;
  }

  /**
   * Like ExternalNavigationHandler.isNavigationToSelf(): web content must never launch Cobalt
   * itself, directly or through a chooser that offers it. Cobalt's own package is always visible,
   * so this works without QUERY_ALL_PACKAGES. An intent that names Cobalt's package but that no
   * Cobalt activity handles is not a navigation to self; it is treated like a missing app.
   */
  private static boolean isNavigationToSelf(Context context, Intent intent) {
    String self = context.getPackageName();
    List<ResolveInfo> candidates =
        sActivityResolverForTesting != null
            ? sActivityResolverForTesting.queryIntentActivities(
                intent, PackageManager.MATCH_DEFAULT_ONLY)
            : PackageManagerUtils.queryIntentActivities(intent, PackageManager.MATCH_DEFAULT_ONLY);
    boolean containsSelf = false;
    for (ResolveInfo info : candidates) {
      if (info.activityInfo != null && self.equals(info.activityInfo.packageName)) {
        containsSelf = true;
        break;
      }
    }
    if (!containsSelf) {
      return false;
    }
    ResolveInfo resolved =
        sActivityResolverForTesting != null
            ? sActivityResolverForTesting.resolveActivity(intent, PackageManager.MATCH_DEFAULT_ONLY)
            : PackageManagerUtils.resolveActivity(intent, PackageManager.MATCH_DEFAULT_ONLY);
    if (resolved == null || resolved.activityInfo == null) {
      return false;
    }
    if (self.equals(resolved.activityInfo.packageName)) {
      return true;
    }
    // A resolved activity that is not one of the candidates is the system chooser, which would
    // offer Cobalt.
    for (ResolveInfo info : candidates) {
      if (info.activityInfo != null
          && info.activityInfo.packageName.equals(resolved.activityInfo.packageName)
          && info.activityInfo.name.equals(resolved.activityInfo.name)) {
        return false;
      }
    }
    return true;
  }

  /**
   * Makes |intent| safe to launch on behalf of web content. Returns false if it must be blocked.
   */
  private static boolean sanitize(Intent intent) {
    // Like ExternalNavigationHandler.preventDirectInstantAppsIntent().
    if (INSTANT_APP_SUPERVISOR_PACKAGE.equals(intent.getPackage())) {
      return false;
    }
    for (String action : INSTANT_APP_START_ACTIONS) {
      if (action.equals(intent.getAction())) {
        return false;
      }
    }
    Uri data = intent.getData();
    if (data != null && data.getScheme() != null) {
      String scheme = data.getScheme().toLowerCase(Locale.US);
      switch (scheme) {
        case "file":
        case "content":
        case "about":
        case "chrome":
        case "chrome-native":
        case "devtools":
        case "chrome-untrusted":
        case "fido":
        case "h5vcc-embedded":
          // Schemes Cobalt never hands to apps directly, also when wrapped in intent:.
        case "javascript":
        case "data":
        case "blob":
        case "filesystem":
        case "inline":
          return false;
        default:
          break;
      }
    }
    intent.setFlags((intent.getFlags() & ALLOWED_INTENT_FLAGS) | Intent.FLAG_ACTIVITY_NEW_TASK);
    intent.addCategory(Intent.CATEGORY_BROWSABLE);
    intent.setComponent(null);
    // Intent selectors let intents bypass intent filters, https://crbug.com/1254422.
    intent.setSelector(null);
    return true;
  }

  @IntDef({LaunchResult.LAUNCHED, LaunchResult.NOT_FOUND, LaunchResult.FAILED})
  @Retention(RetentionPolicy.SOURCE)
  private @interface LaunchResult {
    int LAUNCHED = 0;

    /** No app handles the intent: the app is missing. */
    int NOT_FOUND = 1;

    /** An app handles the intent but could not be launched. */
    int FAILED = 2;
  }

  private static @LaunchResult int startActivity(Context context, Intent intent) {
    // startActivity() is not subject to Android 11+ package visibility filtering, so no <queries>
    // or QUERY_ALL_PACKAGES are needed: resolution failure surfaces as ActivityNotFoundException.
    try {
      if (sActivityStarterForTesting != null) {
        sActivityStarterForTesting.startActivity(context, intent);
      } else {
        context.startActivity(intent);
      }
      return LaunchResult.LAUNCHED;
    } catch (ActivityNotFoundException e) {
      Log.i(TAG, "No activity for outbound deep link: " + e);
      return LaunchResult.NOT_FOUND;
    } catch (RuntimeException e) {
      // SecurityException, AndroidRuntimeException, TransactionTooLargeException wrappers...
      Log.w(TAG, "Could not launch outbound deep link: " + e);
      return LaunchResult.FAILED;
    }
  }

  /** Parses a comma-separated package allowlist; an empty set allows any package. */
  static Set<String> parseAllowedPackages(@Nullable String allowedPackages) {
    Set<String> packages = new HashSet<>();
    if (allowedPackages == null) {
      return packages;
    }
    for (String pkg : allowedPackages.split(",")) {
      pkg = pkg.trim();
      if (!pkg.isEmpty()) {
        packages.add(pkg);
      }
    }
    return packages;
  }

  /**
   * Returns whether |intent| targets a package in |allowedPackages|. For market:// URIs the app
   * being shown (the "id" query parameter) is checked, not the Play Store itself. Intents without a
   * target package are only allowed when the allowlist is empty.
   *
   * <p>Note: When |allowedPackages| is non-empty, allowed {@code market://details} intents are
   * mutated in place to pin their package to {@code com.android.vending} and canonicalize their
   * data URI to {@code market://details?id=<allowedPkg>[&referrer=...]}.
   */
  static boolean isAllowedTarget(Intent intent, Set<String> allowedPackages) {
    if (allowedPackages.isEmpty()) {
      return true;
    }
    Uri data = intent.getData();
    if (data != null && MARKET_SCHEME.equalsIgnoreCase(data.getScheme())) {
      // Only a single-app Play Store page may be opened: market://details?id=<listed package>,
      // viewed in the Play Store app itself.
      String pkg = intent.getPackage();
      String path = data.getPath();
      String playPackage = getSinglePlayPackage(data);
      if ((pkg != null && !PLAY_APP_PACKAGE.equals(pkg))
          || !Intent.ACTION_VIEW.equals(intent.getAction())
          || !data.isHierarchical()
          || !"details".equalsIgnoreCase(data.getAuthority())
          || (!TextUtils.isEmpty(path) && !"/".equals(path))
          || !isAllowedPackage(playPackage, allowedPackages)) {
        return false;
      }
      intent.setPackage(PLAY_APP_PACKAGE);
      intent.setDataAndType(
          buildCanonicalMarketUri(playPackage, data.getQueryParameter(PLAY_REFERRER_PARAM)),
          intent.getType());
      return true;
    }
    return isAllowedPackage(intent.getPackage(), allowedPackages);
  }

  private static boolean isAllowedPackage(@Nullable String pkg, Set<String> allowedPackages) {
    return allowedPackages.isEmpty() || (pkg != null && allowedPackages.contains(pkg));
  }

  /** The Activity of |webContents| if attached (like Chrome), else the application context. */
  private static Context getLaunchContext(@Nullable WebContents webContents) {
    WindowAndroid window = webContents != null ? webContents.getTopLevelNativeWindow() : null;
    Activity activity = window != null ? window.getActivity().get() : null;
    return activity != null ? activity : ContextUtils.getApplicationContext();
  }

  private static boolean isInForeground() {
    return ApplicationStatus.getStateForApplication() == ApplicationState.HAS_RUNNING_ACTIVITIES;
  }

  /** Makes apps launch through |starter| instead; tests use it to record launches. */
  public static void setActivityStarterForTesting(@Nullable ActivityStarterForTesting starter) {
    sActivityStarterForTesting = starter;
  }

  /** Overrides PackageManager intent resolution in tests. */
  public static void setActivityResolverForTesting(@Nullable ActivityResolverForTesting resolver) {
    sActivityResolverForTesting = resolver;
  }
}
