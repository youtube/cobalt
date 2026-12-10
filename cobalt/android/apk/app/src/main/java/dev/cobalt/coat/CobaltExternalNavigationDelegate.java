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

import android.content.Context;
import android.content.Intent;
import android.content.pm.ResolveInfo;
import android.net.Uri;
import androidx.annotation.Nullable;
import dev.cobalt.features.CobaltFeatureMap;
import java.net.URISyntaxException;
import java.util.HashSet;
import java.util.List;
import java.util.Set;
import org.chromium.base.ApplicationState;
import org.chromium.base.ApplicationStatus;
import org.chromium.base.Callback;
import org.chromium.base.IntentUtils;
import org.chromium.base.supplier.Supplier;
import org.chromium.components.external_intents.ExternalNavigationDelegate;
import org.chromium.content_public.browser.WebContents;
import org.chromium.ui.base.WindowAndroid;
import org.chromium.url.GURL;

/**
 * Cobalt's {@link ExternalNavigationDelegate}. Only non-web URLs (intent:, market:, custom app
 * schemes) may leave Cobalt; http(s) navigations always stay in Cobalt so that Kabuki is never
 * "link captured" by an installed app.
 */
public class CobaltExternalNavigationDelegate implements ExternalNavigationDelegate {
  // Must match kCobaltOutboundDeepLinks{,AllowedPackages} in cobalt/browser/features.cc.
  private static final String FEATURE = "CobaltOutboundDeepLinks";
  private static final String ALLOWED_PACKAGES_PARAM = "CobaltOutboundDeepLinks_allowed_packages";
  private static final String MARKET_SCHEME = "market";

  private final Context mContext;
  private final WebContents mWebContents;
  private final Set<String> mAllowedPackages;

  /**
   * @param context used to launch apps; the Activity in production. If it is not an Activity,
   *     ExternalNavigationHandler launches with the application context instead.
   */
  public CobaltExternalNavigationDelegate(Context context, WebContents webContents) {
    this(
        context,
        webContents,
        CobaltFeatureMap.getInstance()
            .getFieldTrialParamByFeature(FEATURE, ALLOWED_PACKAGES_PARAM));
  }

  CobaltExternalNavigationDelegate(
      Context context, WebContents webContents, @Nullable String allowedPackages) {
    mContext = context;
    mWebContents = webContents;
    mAllowedPackages = parseAllowedPackages(allowedPackages);
  }

  @Override
  public Context getContext() {
    return mContext;
  }

  @Override
  public boolean willAppHandleIntent(Intent intent) {
    return IntentUtils.intentTargetsSelf(intent);
  }

  @Override
  public boolean shouldDisableExternalIntentRequestsForUrl(GURL url) {
    if (url.getScheme().equals("http") || url.getScheme().equals("https")) {
      return true;
    }
    return !isAllowedUrl(url.getSpec(), mAllowedPackages);
  }

  /** Returns whether the package targeted by |url| (intent:, market: or other) is allowed. */
  static boolean isAllowedUrl(String url, Set<String> allowedPackages) {
    if (allowedPackages.isEmpty()) {
      return true;
    }
    Intent intent;
    try {
      intent =
          url.regionMatches(true, 0, "intent:", 0, 7)
              ? Intent.parseUri(url, Intent.URI_INTENT_SCHEME)
              : new Intent(Intent.ACTION_VIEW, Uri.parse(url));
    } catch (URISyntaxException e) {
      return false;
    }
    return isAllowedTarget(intent, allowedPackages);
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
   */
  static boolean isAllowedTarget(Intent intent, Set<String> allowedPackages) {
    if (allowedPackages.isEmpty()) {
      return true;
    }
    Uri data = intent.getData();
    String targetPackage =
        data != null && MARKET_SCHEME.equalsIgnoreCase(data.getScheme())
            ? data.getQueryParameter("id")
            : intent.getPackage();
    return targetPackage != null && allowedPackages.contains(targetPackage);
  }

  @Override
  public void maybeSetWindowId(Intent intent) {}

  @Override
  public void maybeSetPendingReferrer(Intent intent, GURL referrerUrl) {}

  @Override
  public void maybeSetRequestMetadata(
      Intent intent, boolean hasUserGesture, boolean isRendererInitiated) {}

  @Override
  public void maybeSetPendingIncognitoUrl(Intent intent) {}

  @Override
  public boolean isApplicationInForeground() {
    return ApplicationStatus.getStateForApplication() == ApplicationState.HAS_RUNNING_ACTIVITIES;
  }

  @Override
  public WindowAndroid getWindowAndroid() {
    return mWebContents.getTopLevelNativeWindow();
  }

  @Override
  public WebContents getWebContents() {
    return mWebContents;
  }

  @Override
  public boolean hasValidTab() {
    return !mWebContents.isDestroyed();
  }

  @Override
  public boolean canCloseTabOnIncognitoIntentLaunch() {
    return false;
  }

  @Override
  public boolean canLoadUrlInCurrentTab() {
    return hasValidTab();
  }

  @Override
  public void closeTab() {}

  @Override
  public boolean isIncognito() {
    return false;
  }

  @Override
  public boolean hasCustomLeavingIncognitoDialog() {
    return false;
  }

  @Override
  public void presentLeavingIncognitoModalDialog(Callback<Boolean> onUserDecision) {
    assert false : "Cobalt is never incognito.";
  }

  @Override
  public boolean isForTrustedCallingApp(Supplier<List<ResolveInfo>> resolveInfoSupplier) {
    return false;
  }

  @Override
  public boolean shouldLaunchWebApksOnInitialIntent() {
    return false;
  }

  @Override
  public void setPackageForTrustedCallingApp(Intent intent) {
    assert false;
  }

  @Override
  public boolean shouldAvoidDisambiguationDialog(GURL intentDataUrl) {
    return false;
  }

  @Override
  public boolean shouldEmbedderInitiatedNavigationsStayInBrowser() {
    return true;
  }

  @Override
  public String getSelfScheme() {
    return null;
  }

  @Override
  public boolean shouldDisableAllExternalIntents() {
    return false;
  }

  @Override
  public boolean shouldReturnAsActivityResult(GURL url) {
    return false;
  }

  @Override
  public void returnAsActivityResult(GURL url) {
    throw new UnsupportedOperationException();
  }

  @Override
  public void maybeRecordExternalNavigationSchemeHistogram(GURL url) {}

  @Override
  public void notifyCctPasswordSavingRecorderOfExternalNavigation() {}

  @Override
  public void reportIntentToSafeBrowsing(Intent intent) {}
}
