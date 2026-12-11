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

#ifndef COBALT_BROWSER_PAGE_LOAD_METRICS_COBALT_PAGE_LOAD_METRICS_INITIALIZE_H_
#define COBALT_BROWSER_PAGE_LOAD_METRICS_COBALT_PAGE_LOAD_METRICS_INITIALIZE_H_

namespace blink {
class AssociatedInterfaceRegistry;
}  // namespace blink

namespace content {
class NavigationThrottleRegistry;
class RenderFrameHost;
class WebContents;
}  // namespace content

namespace cobalt {

// Browser-side wiring of //components/page_load_metrics, so that Blink's web
// vitals (FCP, LCP, INP, CLS) are recorded as PageLoad.* UMA histograms. All
// of these are no-ops unless features::kCobaltPageLoadMetrics is enabled.
// They're shared by CobaltContentBrowserClient and the browser test client.

// Adds a page_load_metrics::MetricsNavigationThrottle for main frame
// navigations. Call before adding any throttle that can defer or cancel a
// navigation.
void MaybeAddPageLoadMetricsNavigationThrottle(
    content::NavigationThrottleRegistry& registry);

// Binds the renderer's page_load_metrics.mojom.PageLoadMetrics interface.
void MaybeRegisterPageLoadMetricsBinder(
    content::RenderFrameHost& render_frame_host,
    blink::AssociatedInterfaceRegistry& associated_registry);

// Attaches a page_load_metrics::MetricsWebContentsObserver to |web_contents|.
void MaybeInitializePageLoadMetricsForWebContents(
    content::WebContents* web_contents);

// Records the LCP/INP/CLS values gathered so far. Call before the app may be
// killed without further notice (i.e. on conceal). Observers stop observing
// after this, so there is at most one sample per page load.
void FlushPageLoadMetrics(content::WebContents* web_contents);

}  // namespace cobalt

#endif  // COBALT_BROWSER_PAGE_LOAD_METRICS_COBALT_PAGE_LOAD_METRICS_INITIALIZE_H_
