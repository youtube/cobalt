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

#ifndef COBALT_BROWSER_ANDROID_OUTBOUND_DEEP_LINK_NAVIGATION_THROTTLE_H_
#define COBALT_BROWSER_ANDROID_OUTBOUND_DEEP_LINK_NAVIGATION_THROTTLE_H_

#include "content/public/browser/navigation_throttle.h"

class GURL;

namespace content {
class NavigationThrottleRegistry;
}  // namespace content

namespace cobalt {

// Intercepts primary main frame navigations (and redirects) to outbound
// ("web-to-app") deep links, i.e. any URL with a scheme Cobalt doesn't load
// itself: Chrome Android Intents (intent://...), market://, nflx://, mailto:,
// etc. It hands them to the Java OutboundDeepLinkHandler, which mirrors
// Chrome's //components/external_intents decisions: it launches the target app
// or the Play Store, or returns an http(s) S.browser_fallback_url to load
// instead. The original navigation is always cancelled.
class OutboundDeepLinkNavigationThrottle : public content::NavigationThrottle {
 public:
  // Adds the throttle if kCobaltOutboundDeepLinks is enabled.
  static void MaybeCreateAndAdd(content::NavigationThrottleRegistry& registry);

  // Returns true if |url| has a scheme that Cobalt does not load itself.
  static bool IsOutboundDeepLink(const GURL& url);

  explicit OutboundDeepLinkNavigationThrottle(
      content::NavigationThrottleRegistry& registry);
  OutboundDeepLinkNavigationThrottle(
      const OutboundDeepLinkNavigationThrottle&) = delete;
  OutboundDeepLinkNavigationThrottle& operator=(
      const OutboundDeepLinkNavigationThrottle&) = delete;
  ~OutboundDeepLinkNavigationThrottle() override;

  // content::NavigationThrottle:
  ThrottleCheckResult WillStartRequest() override;
  ThrottleCheckResult WillRedirectRequest() override;
  const char* GetNameForLogging() override;

 private:
  ThrottleCheckResult MaybeHandleOutboundDeepLink();

  // Latched in WillStartRequest() for all schemes so server redirects to
  // outbound deep links cannot bypass the hidden cross-frame check.
  bool hidden_cross_frame_ = false;
};

}  // namespace cobalt

#endif  // COBALT_BROWSER_ANDROID_OUTBOUND_DEEP_LINK_NAVIGATION_THROTTLE_H_
