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

// End-to-end tests for outbound deep links (go/cobalt-outbound-deep-links):
// a page navigates to an intent://, market:// or custom-scheme URL, the
// navigation throttle hands it to Java, and Java launches an app, opens the
// Play Store, or loads the http(s) S.browser_fallback_url in Cobalt.
//
// The same test cases, with the same expectations, run against both the
// from-scratch implementation and the one that reuses Chrome's
// //components/external_intents: they define the expected behavior.
//
// OutboundDeepLinkTestHelper.java records every intent that would reach an
// app (market:// intents are recorded but not started, so the Play Store never
// covers the test). No app in these tests handles the intents themselves.

#include <memory>
#include <string>
#include <vector>

#include "base/android/jni_android.h"
#include "base/android/jni_array.h"
#include "base/android/jni_string.h"
#include "base/functional/bind.h"
#include "base/run_loop.h"
#include "base/strings/escape.h"
#include "base/test/scoped_feature_list.h"
#include "cobalt/browser/android/outbound_deep_links.h"
#include "cobalt/browser/features.h"
#include "cobalt/testing/browser_tests/browser/test_shell.h"
#include "cobalt/testing/browser_tests/content_browser_test.h"
#include "cobalt/testing/browser_tests/content_browser_test_utils.h"
#include "cobalt/testing/browser_tests/content_browsertests_jni_headers/OutboundDeepLinkTestHelper_jni.h"
#include "content/public/browser/web_contents.h"
#include "content/public/test/browser_test.h"
#include "content/public/test/browser_test_utils.h"
#include "content/public/test/test_navigation_observer.h"
#include "content/public/test/test_navigation_throttle_inserter.h"
#include "net/test/embedded_test_server/embedded_test_server.h"
#include "testing/gmock/include/gmock/gmock.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "url/gurl.h"

namespace cobalt {

namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;

// Nothing on a test device handles these packages or schemes.
constexpr char kMissingPackage[] = "org.chromium.cobalt.missingapp";
constexpr char kOtherPackage[] = "org.chromium.cobalt.otherapp";
constexpr char kTestScheme[] = "vnd.cobalt.test";

// Builds intent://host/path#Intent;scheme=...;package=...;<extras>;end.
std::string IntentUrl(const std::string& package,
                      const std::string& extras = std::string()) {
  std::string url =
      std::string("intent://host/path#Intent;scheme=") + kTestScheme + ";";
  if (!package.empty()) {
    url += "package=" + package + ";";
  }
  return url + extras + "end";
}

std::string FallbackExtra(const std::string& fallback_url) {
  return "S.browser_fallback_url=" +
         base::EscapeQueryParamValue(fallback_url, /*use_plus=*/false) + ";";
}

}  // namespace

class OutboundDeepLinkBrowserTestBase : public content::ContentBrowserTest {
 protected:
  void SetUpOnMainThread() override {
    content::ContentBrowserTest::SetUpOnMainThread();
    ASSERT_TRUE(embedded_test_server()->Start());
    JNIEnv* env = base::android::AttachCurrentThread();
    Java_OutboundDeepLinkTestHelper_installLaunchRecorder(env);
    cobalt_package_ = base::android::ConvertJavaStringToUTF8(
        env, Java_OutboundDeepLinkTestHelper_getPackageName(env));
    // cobalt_browsertests uses the shell's ContentBrowserClient, so insert
    // the throttle through the same (feature-checked) entry point that
    // CobaltContentBrowserClient::CreateThrottlesForNavigation() uses.
    throttle_inserter_ =
        std::make_unique<content::TestNavigationThrottleInserter>(
            web_contents(),
            base::BindRepeating(&MaybeAddOutboundDeepLinkThrottle));
    // CobaltActivity does this in production; the test activity does not.
    Java_OutboundDeepLinkTestHelper_attachInterceptNavigationDelegate(
        env, web_contents()->GetJavaWebContents());
    start_url_ = embedded_test_server()->GetURL("/title1.html");
    fallback_url_ = embedded_test_server()->GetURL("/title2.html");
    ASSERT_TRUE(content::NavigateToURL(shell(), start_url_));
  }

  void TearDownOnMainThread() override {
    JNIEnv* env = base::android::AttachCurrentThread();
    Java_OutboundDeepLinkTestHelper_detachInterceptNavigationDelegate(env);
    Java_OutboundDeepLinkTestHelper_uninstallLaunchRecorder(env);
    throttle_inserter_.reset();
    content::ContentBrowserTest::TearDownOnMainThread();
  }

  content::WebContents* web_contents() { return shell()->web_contents(); }

  // Intents that reached (or, for market://, would have reached) an app, as
  // "<data>|<package>".
  std::vector<std::string> LaunchedIntents() {
    JNIEnv* env = base::android::AttachCurrentThread();
    std::vector<std::string> intents;
    base::android::AppendJavaStringArrayToStringVector(
        env, Java_OutboundDeepLinkTestHelper_getLaunchedIntents(env), &intents);
    return intents;
  }

  // Play Store intent built by the handler (missing app, Play Store fallback).
  std::string PlayStoreIntent(const std::string& query) {
    return "market://details?" + query + "|com.android.vending";
  }

  // Intent for a market:// URL navigated to by the page.
  std::string MarketUrlIntent(const std::string& query) {
    return "market://details?" + query + "|";
  }

  // Navigates the main frame to |url| from script, with or without a user
  // gesture, and waits for that navigation to finish (it never commits).
  void NavigateFromScript(const std::string& url, bool user_gesture = true) {
    content::TestNavigationObserver observer(
        GURL(url), content::MessageLoopRunner::QuitMode::IMMEDIATE,
        /*ignore_uncommitted_navigations=*/false);
    observer.WatchExistingWebContents();
    ASSERT_TRUE(content::ExecJs(
        web_contents(), content::JsReplace("location.href = $1;", url),
        user_gesture ? content::EXECUTE_SCRIPT_DEFAULT_OPTIONS
                     : content::EXECUTE_SCRIPT_NO_USER_GESTURE));
    observer.WaitForNavigationFinished();
    EXPECT_FALSE(observer.last_navigation_succeeded());
  }

  // Navigates to |url| and expects |fallback_url_| to be loaded next.
  void ExpectFallbackLoaded(const std::string& url, bool user_gesture = true) {
    content::TestNavigationObserver fallback_observer(fallback_url_);
    fallback_observer.WatchExistingWebContents();
    NavigateFromScript(url, user_gesture);
    fallback_observer.Wait();
    EXPECT_TRUE(fallback_observer.last_navigation_succeeded());
    EXPECT_EQ(fallback_url_, web_contents()->GetLastCommittedURL());
  }

  // Navigates to |url| and expects Cobalt to stay on |start_url_|.
  void ExpectStaysOnPage(const std::string& url, bool user_gesture = true) {
    NavigateFromScript(url, user_gesture);
    // A fallback load would be posted right after the throttle runs.
    base::RunLoop().RunUntilIdle();
    EXPECT_FALSE(web_contents()->IsLoading());
    EXPECT_EQ(start_url_, web_contents()->GetLastCommittedURL());
  }

  base::test::ScopedFeatureList feature_list_;
  std::unique_ptr<content::TestNavigationThrottleInserter> throttle_inserter_;
  std::string cobalt_package_;
  GURL start_url_;
  GURL fallback_url_;
};

class OutboundDeepLinkBrowserTest : public OutboundDeepLinkBrowserTestBase {
 public:
  OutboundDeepLinkBrowserTest() {
    feature_list_.InitAndEnableFeature(features::kCobaltOutboundDeepLinks);
  }
};

IN_PROC_BROWSER_TEST_F(OutboundDeepLinkBrowserTest,
                       AppMissingLoadsHttpFallbackUrl) {
  ExpectFallbackLoaded(
      IntentUrl(kMissingPackage, FallbackExtra(fallback_url_.spec())));
  EXPECT_THAT(LaunchedIntents(), IsEmpty());
}

IN_PROC_BROWSER_TEST_F(OutboundDeepLinkBrowserTest,
                       AppMissingWithoutFallbackOpensPlayStore) {
  ExpectStaysOnPage(IntentUrl(kMissingPackage));
  EXPECT_THAT(LaunchedIntents(),
              ElementsAre(PlayStoreIntent(std::string("id=") + kMissingPackage +
                                          "&referrer=" + cobalt_package_)));
}

IN_PROC_BROWSER_TEST_F(OutboundDeepLinkBrowserTest,
                       AppMissingUsesMarketReferrerExtra) {
  ExpectStaysOnPage(IntentUrl(kMissingPackage, "S.market_referrer=campaign;"));
  EXPECT_THAT(LaunchedIntents(),
              ElementsAre(PlayStoreIntent(std::string("id=") + kMissingPackage +
                                          "&referrer=campaign")));
}

IN_PROC_BROWSER_TEST_F(OutboundDeepLinkBrowserTest,
                       AppMissingPlayStoreFallbackOpensPlayStoreApp) {
  ExpectStaysOnPage(
      IntentUrl(kMissingPackage,
                FallbackExtra(std::string("https://play.google.com/store/apps/"
                                          "details?id=") +
                              kOtherPackage)));
  EXPECT_THAT(LaunchedIntents(),
              ElementsAre(PlayStoreIntent(std::string("id=") + kOtherPackage +
                                          "&referrer=" + cobalt_package_)));
}

// Only http(s) fallbacks are honored: a market:// fallback is ignored and the
// Play Store listing of |package| is opened instead.
IN_PROC_BROWSER_TEST_F(OutboundDeepLinkBrowserTest, IgnoresMarketFallbackUrl) {
  ExpectStaysOnPage(IntentUrl(
      kMissingPackage,
      FallbackExtra(std::string("market://details?id=") + kOtherPackage)));
  EXPECT_THAT(LaunchedIntents(),
              ElementsAre(PlayStoreIntent(std::string("id=") + kMissingPackage +
                                          "&referrer=" + cobalt_package_)));
}

IN_PROC_BROWSER_TEST_F(OutboundDeepLinkBrowserTest, MarketUrlOpensPlayStore) {
  ExpectStaysOnPage(std::string("market://details?id=") + kOtherPackage);
  EXPECT_THAT(LaunchedIntents(),
              ElementsAre(MarketUrlIntent(std::string("id=") + kOtherPackage)));
}

IN_PROC_BROWSER_TEST_F(OutboundDeepLinkBrowserTest,
                       CustomSchemeWithoutAppDoesNothing) {
  ExpectStaysOnPage(std::string(kTestScheme) + "://host/path");
  EXPECT_THAT(LaunchedIntents(), IsEmpty());
}

// Without a user gesture no app (or Play Store) is launched, but an http(s)
// fallback is still loaded: that is no different from the page navigating
// itself.
IN_PROC_BROWSER_TEST_F(OutboundDeepLinkBrowserTest,
                       NoUserGestureOnlyLoadsFallbackUrl) {
  ExpectFallbackLoaded(
      IntentUrl(kMissingPackage, FallbackExtra(fallback_url_.spec())),
      /*user_gesture=*/false);
  EXPECT_THAT(LaunchedIntents(), IsEmpty());
}

IN_PROC_BROWSER_TEST_F(OutboundDeepLinkBrowserTest,
                       NoUserGestureWithoutFallbackDoesNothing) {
  ExpectStaysOnPage(IntentUrl(kMissingPackage), /*user_gesture=*/false);
  EXPECT_THAT(LaunchedIntents(), IsEmpty());
}

IN_PROC_BROWSER_TEST_F(OutboundDeepLinkBrowserTest,
                       ServerRedirectToIntentOpensPlayStore) {
  // The redirect chain starts with the user gesture.
  const std::string intent_url = IntentUrl(kMissingPackage);
  const GURL redirect_url =
      embedded_test_server()->GetURL("/server-redirect?" + intent_url);
  content::TestNavigationObserver observer(
      web_contents(), 1, content::MessageLoopRunner::QuitMode::IMMEDIATE,
      /*ignore_uncommitted_navigations=*/false);
  ASSERT_TRUE(content::ExecJs(
      web_contents(), content::JsReplace("location.href = $1;", redirect_url)));
  observer.Wait();
  base::RunLoop().RunUntilIdle();
  EXPECT_EQ(start_url_, web_contents()->GetLastCommittedURL());
  EXPECT_THAT(LaunchedIntents(),
              ElementsAre(PlayStoreIntent(std::string("id=") + kMissingPackage +
                                          "&referrer=" + cobalt_package_)));
}

IN_PROC_BROWSER_TEST_F(OutboundDeepLinkBrowserTest, SubframeCannotLaunch) {
  const std::string intent_url = IntentUrl(kMissingPackage);
  ASSERT_TRUE(content::ExecJs(
      web_contents(),
      content::JsReplace("const f = document.createElement('iframe');"
                         "f.src = $1; document.body.appendChild(f);",
                         intent_url)));
  base::RunLoop().RunUntilIdle();
  // Give the subframe navigation a chance to reach the browser.
  ASSERT_TRUE(content::ExecJs(web_contents(), "true;"));
  base::RunLoop().RunUntilIdle();
  EXPECT_EQ(start_url_, web_contents()->GetLastCommittedURL());
  EXPECT_THAT(LaunchedIntents(), IsEmpty());
}

// Web content can never launch Cobalt itself (Chrome's isNavigationToSelf()).
// Nothing in Cobalt handles this intent, so it is treated like a missing app.
IN_PROC_BROWSER_TEST_F(OutboundDeepLinkBrowserTest,
                       UnresolvableIntentToCobaltOpensPlayStore) {
  ExpectStaysOnPage(IntentUrl(cobalt_package_));
  EXPECT_THAT(LaunchedIntents(),
              ElementsAre(PlayStoreIntent("id=" + cobalt_package_ +
                                          "&referrer=" + cobalt_package_)));
}

// An intent that Cobalt itself would handle is never launched; the http(s)
// fallback is loaded instead.
IN_PROC_BROWSER_TEST_F(OutboundDeepLinkBrowserTest,
                       IntentResolvingToCobaltOnlyLoadsFallbackUrl) {
  ExpectFallbackLoaded(
      "intent://www.youtube.com/tv#Intent;scheme=https;"
      "package=" +
      cobalt_package_ + ";" + FallbackExtra(fallback_url_.spec()) + "end");
  EXPECT_THAT(LaunchedIntents(), IsEmpty());
}

class OutboundDeepLinkDisabledBrowserTest
    : public OutboundDeepLinkBrowserTestBase {
 public:
  OutboundDeepLinkDisabledBrowserTest() {
    feature_list_.InitAndDisableFeature(features::kCobaltOutboundDeepLinks);
  }
};

IN_PROC_BROWSER_TEST_F(OutboundDeepLinkDisabledBrowserTest, DoesNothing) {
  NavigateFromScript(
      IntentUrl(kMissingPackage, FallbackExtra(fallback_url_.spec())));
  base::RunLoop().RunUntilIdle();
  EXPECT_NE(fallback_url_, web_contents()->GetLastCommittedURL());
  EXPECT_THAT(LaunchedIntents(), IsEmpty());
}

class OutboundDeepLinkAllowlistBrowserTest
    : public OutboundDeepLinkBrowserTestBase {
 public:
  OutboundDeepLinkAllowlistBrowserTest() {
    feature_list_.InitAndEnableFeatureWithParameters(
        features::kCobaltOutboundDeepLinks,
        {{features::kCobaltOutboundDeepLinksAllowedPackages.name,
          std::string(" com.example.other , ") + kMissingPackage}});
  }
};

IN_PROC_BROWSER_TEST_F(OutboundDeepLinkAllowlistBrowserTest,
                       AllowsListedPackage) {
  ExpectStaysOnPage(IntentUrl(kMissingPackage));
  EXPECT_THAT(LaunchedIntents(),
              ElementsAre(PlayStoreIntent(std::string("id=") + kMissingPackage +
                                          "&referrer=" + cobalt_package_)));
}

IN_PROC_BROWSER_TEST_F(OutboundDeepLinkAllowlistBrowserTest,
                       UnlistedPackageOnlyLoadsFallbackUrl) {
  ExpectFallbackLoaded(
      IntentUrl(kOtherPackage, FallbackExtra(fallback_url_.spec())));
  EXPECT_THAT(LaunchedIntents(), IsEmpty());
}

IN_PROC_BROWSER_TEST_F(OutboundDeepLinkAllowlistBrowserTest,
                       UnlistedPackageWithoutFallbackDoesNothing) {
  ExpectStaysOnPage(IntentUrl(kOtherPackage));
  EXPECT_THAT(LaunchedIntents(), IsEmpty());
}

IN_PROC_BROWSER_TEST_F(OutboundDeepLinkAllowlistBrowserTest,
                       ChecksMarketUrlId) {
  ExpectStaysOnPage(std::string("market://details?id=") + kOtherPackage);
  EXPECT_THAT(LaunchedIntents(), IsEmpty());
  ExpectStaysOnPage(std::string("market://details?id=") + kMissingPackage);
  EXPECT_THAT(
      LaunchedIntents(),
      ElementsAre(MarketUrlIntent(std::string("id=") + kMissingPackage)));
}

IN_PROC_BROWSER_TEST_F(OutboundDeepLinkAllowlistBrowserTest,
                       BlocksIntentWithoutPackage) {
  ExpectStaysOnPage(IntentUrl(std::string()));
  ExpectStaysOnPage(std::string(kTestScheme) + "://host/path");
  EXPECT_THAT(LaunchedIntents(), IsEmpty());
}

// An explicitly empty allowlist allows every package, like no allowlist.
class OutboundDeepLinkEmptyAllowlistBrowserTest
    : public OutboundDeepLinkBrowserTestBase {
 public:
  OutboundDeepLinkEmptyAllowlistBrowserTest() {
    feature_list_.InitAndEnableFeatureWithParameters(
        features::kCobaltOutboundDeepLinks,
        {{features::kCobaltOutboundDeepLinksAllowedPackages.name, ""}});
  }
};

IN_PROC_BROWSER_TEST_F(OutboundDeepLinkEmptyAllowlistBrowserTest,
                       AllowsAnyPackage) {
  ExpectStaysOnPage(IntentUrl(kMissingPackage));
  ExpectStaysOnPage(IntentUrl(kOtherPackage));
  ExpectStaysOnPage(std::string("market://details?id=") + kOtherPackage);
  EXPECT_THAT(LaunchedIntents(),
              ElementsAre(PlayStoreIntent(std::string("id=") + kMissingPackage +
                                          "&referrer=" + cobalt_package_),
                          PlayStoreIntent(std::string("id=") + kOtherPackage +
                                          "&referrer=" + cobalt_package_),
                          MarketUrlIntent(std::string("id=") + kOtherPackage)));
}

IN_PROC_BROWSER_TEST_F(OutboundDeepLinkEmptyAllowlistBrowserTest,
                       AllowsIntentWithoutPackage) {
  // Nothing handles these, but they are not blocked by the allowlist: with a
  // fallback, the fallback is loaded after the launch attempt fails.
  ExpectFallbackLoaded(
      IntentUrl(std::string(), FallbackExtra(fallback_url_.spec())));
  EXPECT_THAT(LaunchedIntents(), IsEmpty());
}

}  // namespace cobalt
