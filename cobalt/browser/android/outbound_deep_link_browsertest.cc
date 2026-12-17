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
// The expectations mirror Chrome's //components/external_intents for Cobalt's
// case. A reference implementation that reuses that component
// (https://github.com/youtube/cobalt/pull/14606) passes the same cases.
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
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_split.h"
#include "base/task/sequenced_task_runner.h"
#include "base/test/scoped_feature_list.h"
#include "base/time/time.h"
#include "cobalt/browser/android/outbound_deep_link_navigation_throttle.h"
#include "cobalt/browser/features.h"
#include "cobalt/testing/browser_tests/browser/test_shell.h"
#include "cobalt/testing/browser_tests/content_browser_test.h"
#include "cobalt/testing/browser_tests/content_browser_test_utils.h"
#include "cobalt/testing/browser_tests/content_browsertests_jni_headers/OutboundDeepLinkTestHelper_jni.h"
#include "content/public/browser/visibility.h"
#include "content/public/browser/web_contents.h"
#include "content/public/test/browser_test.h"
#include "content/public/test/browser_test_utils.h"
#include "content/public/test/test_navigation_observer.h"
#include "content/public/test/test_navigation_throttle_inserter.h"
#include "net/http/http_status_code.h"
#include "net/test/embedded_test_server/embedded_test_server.h"
#include "net/test/embedded_test_server/http_request.h"
#include "net/test/embedded_test_server/http_response.h"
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
    embedded_test_server()->RegisterRequestHandler(
        base::BindRepeating(&OutboundDeepLinkBrowserTestBase::HandleTestRequest,
                            base::Unretained(this)));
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
            base::BindRepeating(
                &OutboundDeepLinkNavigationThrottle::MaybeCreateAndAdd));
    start_url_ = embedded_test_server()->GetURL("/title1.html");
    fallback_url_ = embedded_test_server()->GetURL("/title2.html");
    ASSERT_TRUE(content::NavigateToURL(shell(), start_url_));
  }

  void TearDownOnMainThread() override {
    JNIEnv* env = base::android::AttachCurrentThread();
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
    // Only wait for the fallback: when the app may not be launched, the
    // fallback load can start before the cancelled intent navigation is
    // reported as finished, so waiting for both is racy.
    content::TestNavigationObserver fallback_observer(fallback_url_);
    fallback_observer.WatchExistingWebContents();
    ASSERT_TRUE(content::ExecJs(
        web_contents(), content::JsReplace("location.href = $1;", url),
        user_gesture ? content::EXECUTE_SCRIPT_DEFAULT_OPTIONS
                     : content::EXECUTE_SCRIPT_NO_USER_GESTURE));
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

  std::unique_ptr<net::test_server::HttpResponse> HandleTestRequest(
      const net::test_server::HttpRequest& request) {
    if (request.relative_url == "/sandboxed") {
      auto response = std::make_unique<net::test_server::BasicHttpResponse>();
      response->set_code(net::HTTP_OK);
      response->set_content_type("text/html");
      response->AddCustomHeader("Content-Security-Policy",
                                "sandbox allow-scripts");
      response->set_content("<html><body>sandboxed</body></html>");
      return response;
    }
    if (request.relative_url == "/back-redirect") {
      auto response = std::make_unique<net::test_server::BasicHttpResponse>();
      if (!back_redirect_seen_) {
        back_redirect_seen_ = true;
        response->set_code(net::HTTP_OK);
        response->set_content_type("text/html");
        response->AddCustomHeader("Cache-Control", "no-store");
        response->set_content("<html><body>first load</body></html>");
      } else {
        response->set_code(net::HTTP_FOUND);
        response->AddCustomHeader("Location", back_redirect_target_);
      }
      return response;
    }
    return nullptr;
  }

  base::test::ScopedFeatureList feature_list_;
  std::unique_ptr<content::TestNavigationThrottleInserter> throttle_inserter_;
  std::string cobalt_package_;
  GURL start_url_;
  GURL fallback_url_;
  bool back_redirect_seen_ = false;
  std::string back_redirect_target_;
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

// Without a fallback, an intent resolving to Cobalt itself must not fall
// through to the Play Store either (verifying isNavigationToSelf() == true).
IN_PROC_BROWSER_TEST_F(
    OutboundDeepLinkBrowserTest,
    IntentResolvingToCobaltWithoutFallbackDoesNotOpenPlayStore) {
  ExpectStaysOnPage("intent://www.youtube.com/tv#Intent;scheme=https;package=" +
                    cobalt_package_ + ";end");
  EXPECT_THAT(LaunchedIntents(), IsEmpty());
}

// Back/forward navigations must never launch external apps (crbug.com/164194).
IN_PROC_BROWSER_TEST_F(OutboundDeepLinkBrowserTest,
                       BackForwardNavigationDoesNotLaunchApp) {
  back_redirect_target_ = IntentUrl(kMissingPackage);
  GURL back_url = embedded_test_server()->GetURL("/back-redirect");
  ASSERT_TRUE(content::NavigateToURL(shell(), back_url));
  ASSERT_TRUE(content::NavigateToURL(shell(), fallback_url_));

  content::TestNavigationObserver observer(
      web_contents(), 1, content::MessageLoopRunner::QuitMode::IMMEDIATE,
      /*ignore_uncommitted_navigations=*/false);
  web_contents()->GetController().GoBack();
  observer.Wait();
  base::RunLoop().RunUntilIdle();
  EXPECT_THAT(LaunchedIntents(), IsEmpty());
}

// Sandboxed frames must not be allowed to load an http(s) fallback URL.
IN_PROC_BROWSER_TEST_F(OutboundDeepLinkBrowserTest,
                       SandboxedFrameDoesNotLoadFallbackUrl) {
  GURL sandboxed_url = embedded_test_server()->GetURL("/sandboxed");
  ASSERT_TRUE(content::NavigateToURL(shell(), sandboxed_url));
  NavigateFromScript(
      IntentUrl(kMissingPackage, FallbackExtra(fallback_url_.spec())),
      /*user_gesture=*/false);
  base::RunLoop().RunUntilIdle();
  EXPECT_EQ(sandboxed_url, web_contents()->GetLastCommittedURL());
  EXPECT_THAT(LaunchedIntents(), IsEmpty());
}

// A hidden WebContents must not launch an app via a same-frame navigation
// (crbug.com/464669), directly or via a server redirect.
IN_PROC_BROWSER_TEST_F(OutboundDeepLinkBrowserTest,
                       HiddenWebContentsDoesNotLaunchApp) {
  web_contents()->WasHidden();
  ExpectStaysOnPage(IntentUrl(kMissingPackage));
  EXPECT_THAT(LaunchedIntents(), IsEmpty());

  const GURL redirect_url = embedded_test_server()->GetURL(
      "/server-redirect?" + IntentUrl(kMissingPackage));
  content::TestNavigationObserver nav_observer(
      web_contents(), 1, content::MessageLoopRunner::QuitMode::IMMEDIATE,
      /*ignore_uncommitted_navigations=*/false);
  ASSERT_TRUE(content::ExecJs(
      web_contents(), content::JsReplace("location.href = $1;", redirect_url)));
  nav_observer.Wait();
  base::RunLoop().RunUntilIdle();
  EXPECT_EQ(start_url_, web_contents()->GetLastCommittedURL());
  EXPECT_THAT(LaunchedIntents(), IsEmpty());
}

// A hidden cross-frame initiator must not launch an app directly
// (crbug.com/1066555).
IN_PROC_BROWSER_TEST_F(OutboundDeepLinkBrowserTest,
                       HiddenCrossFrameDirectNavigationDoesNotLaunchApp) {
  content::WebContentsAddedObserver popup_observer;
  ASSERT_TRUE(content::ExecJs(
      web_contents(),
      content::JsReplace("window.popup = window.open($1, 'popup');",
                         start_url_)));
  content::WebContents* popup = popup_observer.GetWebContents();
  ASSERT_TRUE(content::WaitForLoadStop(popup));
  content::TestNavigationThrottleInserter popup_throttle(
      popup, base::BindRepeating(
                 &OutboundDeepLinkNavigationThrottle::MaybeCreateAndAdd));

  web_contents()->WasHidden();
  popup->WasShown();

  content::TestNavigationObserver nav_observer(
      popup, 1, content::MessageLoopRunner::QuitMode::IMMEDIATE,
      /*ignore_uncommitted_navigations=*/false);
  ASSERT_TRUE(content::ExecJs(
      web_contents(), content::JsReplace("window.popup.location.href = $1;",
                                         IntentUrl(kMissingPackage))));
  nav_observer.Wait();
  base::RunLoop().RunUntilIdle();
  EXPECT_THAT(LaunchedIntents(), IsEmpty());
}

// A hidden cross-frame initiator must not bypass the check via a server
// redirect from http(s) to intent://.
IN_PROC_BROWSER_TEST_F(OutboundDeepLinkBrowserTest,
                       HiddenCrossFrameServerRedirectDoesNotLaunchApp) {
  content::WebContentsAddedObserver popup_observer;
  ASSERT_TRUE(content::ExecJs(
      web_contents(),
      content::JsReplace("window.popup = window.open($1, 'popup');",
                         start_url_)));
  content::WebContents* popup = popup_observer.GetWebContents();
  ASSERT_TRUE(content::WaitForLoadStop(popup));
  content::TestNavigationThrottleInserter popup_throttle(
      popup, base::BindRepeating(
                 &OutboundDeepLinkNavigationThrottle::MaybeCreateAndAdd));

  web_contents()->WasHidden();
  popup->WasShown();

  const GURL redirect_url = embedded_test_server()->GetURL(
      "/server-redirect?" + IntentUrl(kMissingPackage));
  content::TestNavigationObserver nav_observer(
      popup, 1, content::MessageLoopRunner::QuitMode::IMMEDIATE,
      /*ignore_uncommitted_navigations=*/false);
  ASSERT_TRUE(content::ExecJs(
      web_contents(),
      content::JsReplace("window.popup.location.href = $1;", redirect_url)));
  nav_observer.Wait();
  base::RunLoop().RunUntilIdle();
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
  // With an allowlist, the market:// intent may also be pinned to the Play
  // Store app.
  EXPECT_THAT(LaunchedIntents(),
              ElementsAre(::testing::AnyOf(
                  MarketUrlIntent(std::string("id=") + kMissingPackage),
                  PlayStoreIntent(std::string("id=") + kMissingPackage))));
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

// End-to-end tests with a real destination app: the test-only placebo app in
// cobalt/android/testing/deep_link_placebo_target, which records the intents it
// gets. The test runner installs it (additional_apks in cobalt_browsertests).
namespace {

constexpr char kPlaceboPackage[] = "dev.cobalt.deeplinkplacebotarget";
constexpr char kPlaceboBrowsableActivity[] = "BrowsableActivity";

// Builds intent://<host_path>#Intent;scheme=<scheme>;package=<placebo>;...;end.
std::string PlaceboIntentUrl(const std::string& scheme,
                             const std::string& extras = std::string(),
                             const std::string& host_path = "host/path") {
  return "intent://" + host_path + "#Intent;scheme=" + scheme +
         ";package=" + kPlaceboPackage + ";" + extras + "end";
}

// One intent received by the placebo app.
struct ReceivedIntent {
  std::string activity;
  std::string action;
  std::string data;
  std::string categories;
  int flags = 0;
  bool has_selector = false;
  std::string extras;
  std::string referrer;
  std::string type;
};

void Wait(base::TimeDelta delay) {
  base::RunLoop run_loop;
  base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE, run_loop.QuitClosure(), delay);
  run_loop.Run();
}

}  // namespace

class OutboundDeepLinkPlaceboBrowserTestBase
    : public OutboundDeepLinkBrowserTestBase {
 protected:
  void SetUpOnMainThread() override {
    OutboundDeepLinkBrowserTestBase::SetUpOnMainThread();
    JNIEnv* env = base::android::AttachCurrentThread();
    ASSERT_FALSE(Java_OutboundDeepLinkTestHelper_getPlaceboReceivedIntents(env)
                     .is_null())
        << "The placebo app is not installed. Run with --additional-apk "
           "apks/CobaltDeepLinkPlaceboTarget.apk if the test runner did not.";
    Java_OutboundDeepLinkTestHelper_clearPlaceboReceivedIntents(env);
  }

  std::vector<ReceivedIntent> PlaceboIntents() {
    JNIEnv* env = base::android::AttachCurrentThread();
    std::vector<std::string> rows;
    base::android::AppendJavaStringArrayToStringVector(
        env, Java_OutboundDeepLinkTestHelper_getPlaceboReceivedIntents(env),
        &rows);
    std::vector<ReceivedIntent> intents;
    for (const std::string& row : rows) {
      std::vector<std::string> columns = base::SplitString(
          row, "|", base::KEEP_WHITESPACE, base::SPLIT_WANT_ALL);
      EXPECT_EQ(9u, columns.size()) << row;
      if (columns.size() != 9u) {
        continue;
      }
      ReceivedIntent intent;
      intent.activity = columns[0];
      intent.action = columns[1];
      intent.data = columns[2];
      intent.categories = columns[3];
      EXPECT_TRUE(base::StringToInt(columns[4], &intent.flags)) << row;
      intent.has_selector = columns[5] == "1";
      intent.extras = columns[6];
      intent.referrer = columns[7];
      intent.type = columns[8];
      intents.push_back(intent);
    }
    return intents;
  }

  // Waits for the placebo app to receive one intent, and for Cobalt to be
  // back in the foreground after the placebo activity finishes.
  ReceivedIntent WaitForPlaceboIntent() {
    std::vector<ReceivedIntent> intents;
    for (int i = 0; i < 100 && intents.empty(); ++i) {
      Wait(base::Milliseconds(100));
      intents = PlaceboIntents();
    }
    EXPECT_EQ(1u, intents.size());
    WaitForCobaltInForeground();
    return intents.empty() ? ReceivedIntent() : intents.front();
  }

  // Gives a launch time to happen, then expects the placebo got nothing.
  void ExpectPlaceboReceivesNothing() {
    Wait(base::Seconds(2));
    EXPECT_TRUE(PlaceboIntents().empty());
    WaitForCobaltInForeground();
  }

  void WaitForCobaltInForeground() {
    JNIEnv* env = base::android::AttachCurrentThread();
    for (int i = 0; i < 100; ++i) {
      if (Java_OutboundDeepLinkTestHelper_isCobaltInForeground(env) &&
          web_contents()->GetVisibility() == content::Visibility::VISIBLE) {
        // The page must still work after coming back.
        EXPECT_EQ(2, content::EvalJs(web_contents(), "1 + 1"));
        return;
      }
      Wait(base::Milliseconds(100));
    }
    ADD_FAILURE() << "Cobalt did not come back to the foreground";
  }

  void ExpectBrowsableActivityGot(const ReceivedIntent& intent,
                                  const std::string& data) {
    EXPECT_EQ(kPlaceboBrowsableActivity, intent.activity);
    EXPECT_EQ("android.intent.action.VIEW", intent.action);
    EXPECT_EQ(data, intent.data);
    EXPECT_THAT(intent.categories,
                ::testing::HasSubstr("android.intent.category.BROWSABLE"));
    EXPECT_FALSE(intent.has_selector);
  }
};

class OutboundDeepLinkPlaceboBrowserTest
    : public OutboundDeepLinkPlaceboBrowserTestBase {
 public:
  OutboundDeepLinkPlaceboBrowserTest() {
    feature_list_.InitAndEnableFeature(features::kCobaltOutboundDeepLinks);
  }
};

IN_PROC_BROWSER_TEST_F(OutboundDeepLinkPlaceboBrowserTest,
                       LaunchesInstalledApp) {
  ExpectStaysOnPage(PlaceboIntentUrl(
      "cobalt-placebo", "S.k=v;" + FallbackExtra(fallback_url_.spec())));
  ReceivedIntent intent = WaitForPlaceboIntent();
  ExpectBrowsableActivityGot(intent, "cobalt-placebo://host/path");
  // Page extras are delivered; the fallback URL is not.
  EXPECT_EQ("k:String=v", intent.extras);
  EXPECT_EQ("android-app://" + cobalt_package_, intent.referrer);
  // The app was launched, so Cobalt did not load the fallback.
  EXPECT_EQ(start_url_, web_contents()->GetLastCommittedURL());
  EXPECT_THAT(LaunchedIntents(),
              ElementsAre(std::string("cobalt-placebo://host/path|") +
                          kPlaceboPackage));
}

IN_PROC_BROWSER_TEST_F(OutboundDeepLinkPlaceboBrowserTest,
                       LaunchedIntentIsSanitized) {
  // The page asks for a non-BROWSABLE component and URI permission grants
  // (launchFlags=0x3); the app gets neither.
  ExpectStaysOnPage(PlaceboIntentUrl(
      "cobalt-placebo", std::string("component=") + kPlaceboPackage +
                            "/.InternalActivity;launchFlags=0x3;"));
  ReceivedIntent intent = WaitForPlaceboIntent();
  ExpectBrowsableActivityGot(intent, "cobalt-placebo://host/path");
  EXPECT_EQ(0, intent.flags & 0x3);
  constexpr int kFlagActivityNewTask = 0x10000000;
  EXPECT_NE(0, intent.flags & kFlagActivityNewTask);
}

IN_PROC_BROWSER_TEST_F(OutboundDeepLinkPlaceboBrowserTest,
                       CustomSchemeOpensApp) {
  ExpectStaysOnPage("cobalt-placebo://custom/link");
  ExpectBrowsableActivityGot(WaitForPlaceboIntent(),
                             "cobalt-placebo://custom/link");
}

IN_PROC_BROWSER_TEST_F(OutboundDeepLinkPlaceboBrowserTest,
                       HttpsIntentOpensApp) {
  ExpectStaysOnPage(PlaceboIntentUrl("https", "", "placebo.cobalt.test/watch"));
  ExpectBrowsableActivityGot(WaitForPlaceboIntent(),
                             "https://placebo.cobalt.test/watch");
}

IN_PROC_BROWSER_TEST_F(OutboundDeepLinkPlaceboBrowserTest,
                       CustomActionAndCategoryReachApp) {
  ExpectStaysOnPage(PlaceboIntentUrl(
      "cobalt-placebo",
      "action=dev.cobalt.deeplinkplacebotarget.action.CUSTOM;"
      "category=dev.cobalt.deeplinkplacebotarget.category.CUSTOM;"));
  ReceivedIntent intent = WaitForPlaceboIntent();
  EXPECT_EQ(kPlaceboBrowsableActivity, intent.activity);
  EXPECT_EQ("dev.cobalt.deeplinkplacebotarget.action.CUSTOM", intent.action);
  EXPECT_EQ("cobalt-placebo://host/path", intent.data);
  // BROWSABLE is always added; the page's category is kept.
  EXPECT_EQ(
      "android.intent.category.BROWSABLE,"
      "dev.cobalt.deeplinkplacebotarget.category.CUSTOM",
      intent.categories);
}

IN_PROC_BROWSER_TEST_F(OutboundDeepLinkPlaceboBrowserTest,
                       TypedExtrasAndMimeTypeReachApp) {
  ExpectStaysOnPage(
      PlaceboIntentUrl("cobalt-placebo-typed",
                       "type=text/plain;S.s=v;i.i=7;l.l=9;B.b=true;f.f=1.5;"));
  ReceivedIntent intent = WaitForPlaceboIntent();
  ExpectBrowsableActivityGot(intent, "cobalt-placebo-typed://host/path");
  EXPECT_EQ("text/plain", intent.type);
  EXPECT_EQ("b:Boolean=true,f:Float=1.5,i:Integer=7,l:Long=9,s:String=v",
            intent.extras);
}

IN_PROC_BROWSER_TEST_F(OutboundDeepLinkPlaceboBrowserTest,
                       SelectorCannotReachNonBrowsableActivity) {
  // A selector is resolved instead of the intent itself, so this one, whose
  // categories lack BROWSABLE, would deliver the intent to InternalActivity.
  // Selectors are stripped, so nothing handles the intent (no package, so no
  // Play Store page either). Android ignores SEL when the intent itself has a
  // package, so the package is only in the selector.
  ExpectStaysOnPage(std::string("intent://host/path#Intent;"
                                "scheme=cobalt-placebo-internal;SEL;"
                                "action=android.intent.action.VIEW;"
                                "scheme=cobalt-placebo-internal;package=") +
                    kPlaceboPackage + ";end");
  ExpectPlaceboReceivesNothing();
  EXPECT_THAT(LaunchedIntents(), IsEmpty());
}

IN_PROC_BROWSER_TEST_F(OutboundDeepLinkPlaceboBrowserTest,
                       NonBrowsableActivityIsNotReached) {
  // Only InternalActivity (not BROWSABLE) handles this scheme, so the app is
  // treated as missing and its Play Store page is opened instead.
  ExpectStaysOnPage(PlaceboIntentUrl("cobalt-placebo-internal"));
  ExpectPlaceboReceivesNothing();
  EXPECT_THAT(LaunchedIntents(),
              ElementsAre(PlayStoreIntent(std::string("id=") + kPlaceboPackage +
                                          "&referrer=" + cobalt_package_)));
}

IN_PROC_BROWSER_TEST_F(OutboundDeepLinkPlaceboBrowserTest,
                       FailedLaunchOnlyLoadsFallbackUrl) {
  // ProtectedActivity is installed but cannot be started (SecurityException):
  // the fallback is loaded and, unlike a missing app, no Play Store page.
  ExpectFallbackLoaded(PlaceboIntentUrl("cobalt-placebo-protected",
                                        FallbackExtra(fallback_url_.spec())));
  ExpectPlaceboReceivesNothing();
  EXPECT_THAT(LaunchedIntents(), IsEmpty());
}

IN_PROC_BROWSER_TEST_F(OutboundDeepLinkPlaceboBrowserTest,
                       FailedLaunchDoesNotOpenPlayStore) {
  // Without a fallback, a failed launch does nothing; a missing app would open
  // its Play Store page instead (see NonBrowsableActivityIsNotReached).
  ExpectStaysOnPage(PlaceboIntentUrl("cobalt-placebo-protected"));
  ExpectPlaceboReceivesNothing();
  EXPECT_THAT(LaunchedIntents(), IsEmpty());
}

class OutboundDeepLinkPlaceboDisabledBrowserTest
    : public OutboundDeepLinkPlaceboBrowserTestBase {
 public:
  OutboundDeepLinkPlaceboDisabledBrowserTest() {
    feature_list_.InitAndDisableFeature(features::kCobaltOutboundDeepLinks);
  }
};

IN_PROC_BROWSER_TEST_F(OutboundDeepLinkPlaceboDisabledBrowserTest,
                       DoesNotLaunchApp) {
  NavigateFromScript(PlaceboIntentUrl("cobalt-placebo"));
  ExpectPlaceboReceivesNothing();
}

class OutboundDeepLinkPlaceboAllowlistedBrowserTest
    : public OutboundDeepLinkPlaceboBrowserTestBase {
 public:
  OutboundDeepLinkPlaceboAllowlistedBrowserTest() {
    feature_list_.InitAndEnableFeatureWithParameters(
        features::kCobaltOutboundDeepLinks,
        {{features::kCobaltOutboundDeepLinksAllowedPackages.name,
          std::string(kOtherPackage) + "," + kPlaceboPackage}});
  }
};

IN_PROC_BROWSER_TEST_F(OutboundDeepLinkPlaceboAllowlistedBrowserTest,
                       LaunchesListedApp) {
  ExpectStaysOnPage(PlaceboIntentUrl("cobalt-placebo"));
  ExpectBrowsableActivityGot(WaitForPlaceboIntent(),
                             "cobalt-placebo://host/path");
}

class OutboundDeepLinkPlaceboNotAllowlistedBrowserTest
    : public OutboundDeepLinkPlaceboBrowserTestBase {
 public:
  OutboundDeepLinkPlaceboNotAllowlistedBrowserTest() {
    feature_list_.InitAndEnableFeatureWithParameters(
        features::kCobaltOutboundDeepLinks,
        {{features::kCobaltOutboundDeepLinksAllowedPackages.name,
          kOtherPackage}});
  }
};

IN_PROC_BROWSER_TEST_F(OutboundDeepLinkPlaceboNotAllowlistedBrowserTest,
                       DoesNotLaunchUnlistedApp) {
  ExpectFallbackLoaded(
      PlaceboIntentUrl("cobalt-placebo", FallbackExtra(fallback_url_.spec())));
  ExpectPlaceboReceivesNothing();
}

class OutboundDeepLinkPlaceboEmptyAllowlistBrowserTest
    : public OutboundDeepLinkPlaceboBrowserTestBase {
 public:
  OutboundDeepLinkPlaceboEmptyAllowlistBrowserTest() {
    feature_list_.InitAndEnableFeatureWithParameters(
        features::kCobaltOutboundDeepLinks,
        {{features::kCobaltOutboundDeepLinksAllowedPackages.name, ""}});
  }
};

IN_PROC_BROWSER_TEST_F(OutboundDeepLinkPlaceboEmptyAllowlistBrowserTest,
                       LaunchesAnyApp) {
  ExpectStaysOnPage(PlaceboIntentUrl("cobalt-placebo"));
  ExpectBrowsableActivityGot(WaitForPlaceboIntent(),
                             "cobalt-placebo://host/path");
}

}  // namespace cobalt
