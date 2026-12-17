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

#include "cobalt/browser/android/outbound_deep_link_navigation_throttle.h"

#include <string>

#include "base/android/jni_android.h"
#include "base/android/jni_string.h"
#include "base/feature_list.h"
#include "base/functional/bind.h"
#include "base/logging.h"
#include "base/strings/escape.h"
#include "base/task/sequenced_task_runner.h"
#include "cobalt/browser/features.h"
#include "cobalt/shell/common/url_constants.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/navigation_throttle_registry.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/visibility.h"
#include "content/public/browser/web_contents.h"
#include "services/network/public/mojom/web_sandbox_flags.mojom-shared.h"
#include "third_party/blink/public/mojom/page/page_visibility_state.mojom-shared.h"
#include "ui/base/page_transition_types.h"
#include "url/gurl.h"
#include "url/origin.h"
#include "url/url_constants.h"

// Must come after all headers that specialize FromJniType() / ToJniType().
#include "cobalt/android/jni_headers/OutboundDeepLinkHandler_jni.h"

namespace cobalt {

namespace {

// Schemes that Cobalt loads itself. Chrome's equivalent is
// UrlUtilities.isAcceptedScheme() plus its browser-internal schemes; anything
// else is offered to other apps.
constexpr const char* kInternalSchemes[] = {
    url::kHttpScheme,  url::kHttpsScheme,
    url::kAboutScheme, url::kDataScheme,
    url::kFileScheme,  url::kJavaScriptScheme,
    url::kBlobScheme,  url::kFileSystemScheme,
    url::kWsScheme,    url::kWssScheme,
    "inline",          "chrome",
    "chrome-native",   "chrome-untrusted",
    "devtools",        content::kH5vccEmbeddedScheme,
};

void LoadFallbackUrl(base::WeakPtr<content::WebContents> web_contents,
                     const GURL& url,
                     bool is_renderer_initiated) {
  if (!web_contents) {
    return;
  }
  content::NavigationController::LoadURLParams params(url);
  params.transition_type = ui::PAGE_TRANSITION_LINK;
  // Keep the original navigation's provenance: a page-initiated deep link
  // must not turn into a browser-initiated (more privileged) fallback load.
  // The page's origin is not kept, like Chrome's clobberMainFrame().
  params.is_renderer_initiated = is_renderer_initiated;
  if (is_renderer_initiated) {
    params.initiator_origin = url::Origin();
  }
  web_contents->GetController().LoadURLWithParams(params);
}

}  // namespace

// static
void OutboundDeepLinkNavigationThrottle::MaybeCreateAndAdd(
    content::NavigationThrottleRegistry& registry) {
  if (!base::FeatureList::IsEnabled(features::kCobaltOutboundDeepLinks)) {
    return;
  }
  // Like Chrome, only the primary main frame may launch apps; subframes (e.g.
  // ads) and prerenders must not.
  if (!registry.GetNavigationHandle().IsInPrimaryMainFrame()) {
    return;
  }
  registry.AddThrottle(
      std::make_unique<OutboundDeepLinkNavigationThrottle>(registry));
}

// static
bool OutboundDeepLinkNavigationThrottle::IsOutboundDeepLink(const GURL& url) {
  if (!url.is_valid()) {
    return false;
  }
  for (const char* scheme : kInternalSchemes) {
    if (url.SchemeIs(scheme)) {
      return false;
    }
  }
  return true;
}

OutboundDeepLinkNavigationThrottle::OutboundDeepLinkNavigationThrottle(
    content::NavigationThrottleRegistry& registry)
    : content::NavigationThrottle(registry) {}

OutboundDeepLinkNavigationThrottle::~OutboundDeepLinkNavigationThrottle() =
    default;

content::NavigationThrottle::ThrottleCheckResult
OutboundDeepLinkNavigationThrottle::WillStartRequest() {
  // Evaluate hidden/detached cross-frame state on the initial request for all
  // schemes (including http/https) so a server redirect to an outbound deep
  // link cannot bypass crbug.com/1066555.
  content::NavigationHandle* handle = navigation_handle();
  content::WebContents* web_contents = handle->GetWebContents();
  if (handle->GetInitiatorFrameToken() &&
      handle->GetInitiatorFrameToken() !=
          web_contents->GetPrimaryMainFrame()->GetFrameToken()) {
    content::RenderFrameHost* initiator =
        content::RenderFrameHost::FromFrameToken(
            content::GlobalRenderFrameHostToken(
                handle->GetInitiatorProcessId(),
                handle->GetInitiatorFrameToken().value()));
    hidden_cross_frame_ =
        !initiator || initiator->GetVisibilityState() !=
                          blink::mojom::PageVisibilityState::kVisible;
  }
  return MaybeHandleOutboundDeepLink();
}

content::NavigationThrottle::ThrottleCheckResult
OutboundDeepLinkNavigationThrottle::WillRedirectRequest() {
  // Server redirects to intent:// are used by link shorteners and attribution
  // services, so handle them as well.
  return MaybeHandleOutboundDeepLink();
}

const char* OutboundDeepLinkNavigationThrottle::GetNameForLogging() {
  return "OutboundDeepLinkNavigationThrottle";
}

content::NavigationThrottle::ThrottleCheckResult
OutboundDeepLinkNavigationThrottle::MaybeHandleOutboundDeepLink() {
  const GURL& url = navigation_handle()->GetURL();
  if (!IsOutboundDeepLink(url)) {
    return PROCEED;
  }

  // Mirror Chrome's InterceptNavigationDelegate: escape external handler values
  // and re-validate before passing non-special scheme URLs to Android.
  GURL escaped_url(base::EscapeExternalHandlerValue(url.spec()));
  if (!escaped_url.is_valid()) {
    return CANCEL_AND_IGNORE;
  }

  content::NavigationHandle* handle = navigation_handle();
  content::WebContents* web_contents = handle->GetWebContents();

  // Like Chrome's InterceptNavigationDelegate / ExternalNavigationHandler, an
  // app may only be launched from a user gesture, never from a back/forward
  // navigation (crbug.com/164194), never from a hidden WebContents
  // (crbug.com/464669), and never when a hidden or detached frame navigates the
  // main frame (crbug.com/1066555). In those cases only the http(s) fallback,
  // if any, is loaded.
  const bool may_launch_app =
      handle->HasUserGesture() &&
      !(handle->GetPageTransition() & ui::PAGE_TRANSITION_FORWARD_BACK) &&
      web_contents->GetVisibility() == content::Visibility::VISIBLE &&
      !hidden_cross_frame_;

  // The fallback load cannot carry sandbox flags, so sandboxed pages don't get
  // one, like Chrome's InterceptNavigationDelegateImpl.clobberMainFrame().
  const bool is_sandboxed =
      handle->SandboxFlagsInherited() !=
          network::mojom::WebSandboxFlags::kNone ||
      handle->SandboxFlagsInitiator() != network::mojom::WebSandboxFlags::kNone;

  JNIEnv* env = base::android::AttachCurrentThread();
  base::android::ScopedJavaLocalRef<jstring> j_fallback_url =
      Java_OutboundDeepLinkHandler_handleNavigation(
          env, base::android::ConvertUTF8ToJavaString(env, escaped_url.spec()),
          may_launch_app,
          base::android::ConvertUTF8ToJavaString(
              env, features::kCobaltOutboundDeepLinksAllowedPackages.Get()),
          web_contents->GetJavaWebContents());

  if (j_fallback_url && !is_sandboxed) {
    GURL fallback_url(
        base::android::ConvertJavaStringToUTF8(env, j_fallback_url));
    if (fallback_url.is_valid() && fallback_url.SchemeIsHTTPOrHTTPS()) {
      // The fallback is equivalent to the page navigating itself, so it is
      // subject to the usual throttles (e.g. CobaltSecureNavigationThrottle).
      // It cannot be started while this navigation is being cancelled.
      base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
          FROM_HERE,
          base::BindOnce(&LoadFallbackUrl, web_contents->GetWeakPtr(),
                         fallback_url, handle->IsRendererInitiated()));
    }
  }
  return CANCEL_AND_IGNORE;
}

}  // namespace cobalt
