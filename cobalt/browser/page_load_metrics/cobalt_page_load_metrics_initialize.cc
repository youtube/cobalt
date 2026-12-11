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

#include "cobalt/browser/page_load_metrics/cobalt_page_load_metrics_initialize.h"

#include <memory>
#include <string_view>
#include <utility>

#include "base/feature_list.h"
#include "base/functional/bind.h"
#include "base/timer/timer.h"
#include "cobalt/common/page_load_metrics/features.h"
#include "components/page_load_metrics/browser/metrics_navigation_throttle.h"
#include "components/page_load_metrics/browser/metrics_web_contents_observer.h"
#include "components/page_load_metrics/browser/observers/core/uma_page_load_metrics_observer.h"
#include "components/page_load_metrics/browser/page_load_metrics_embedder_interface.h"
#include "components/page_load_metrics/browser/page_load_tracker.h"
#include "components/page_load_metrics/common/page_load_metrics.mojom.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/navigation_throttle_registry.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/web_contents.h"
#include "mojo/public/cpp/bindings/pending_associated_receiver.h"
#include "third_party/blink/public/common/associated_interfaces/associated_interface_registry.h"
#include "url/gurl.h"

namespace cobalt {

namespace {

bool IsEnabled() {
  return base::FeatureList::IsEnabled(features::kCobaltPageLoadMetrics);
}

// Implements the interface directly rather than subclassing
// PageLoadMetricsEmbedderBase, whose RegisterCommonObservers() would link in
// every common observer even though Cobalt only uses one.
class CobaltPageLoadMetricsEmbedder
    : public page_load_metrics::PageLoadMetricsEmbedderInterface {
 public:
  CobaltPageLoadMetricsEmbedder() = default;

  CobaltPageLoadMetricsEmbedder(const CobaltPageLoadMetricsEmbedder&) = delete;
  CobaltPageLoadMetricsEmbedder& operator=(
      const CobaltPageLoadMetricsEmbedder&) = delete;

  ~CobaltPageLoadMetricsEmbedder() override = default;

  // page_load_metrics::PageLoadMetricsEmbedderInterface:
  // Cobalt has no NTP, NoStatePrefetch, extensions or non-tab WebUI.
  bool IsNewTabPageUrl(const GURL& url) override { return false; }
  bool IsNoStatePrefetch(content::WebContents* web_contents) override {
    return false;
  }
  bool IsExtensionUrl(const GURL& url) override { return false; }
  bool IsNonTabWebUI(const GURL& url) override { return false; }
  // Cobalt has no incognito mode.
  bool IsIncognito(content::WebContents* web_contents) override {
    return false;
  }
  // No V8 per-frame memory tracking.
  page_load_metrics::PageLoadMetricsMemoryTracker*
  GetMemoryTrackerForBrowserContext(
      content::BrowserContext* browser_context) override {
    return nullptr;
  }
  std::unique_ptr<base::OneShotTimer> CreateTimer() override {
    return std::make_unique<base::OneShotTimer>();
  }
  // Only the default http(s) schemes.
  bool ShouldObserveScheme(std::string_view scheme) override { return false; }
  void RegisterObservers(
      page_load_metrics::PageLoadTracker* tracker,
      content::NavigationHandle* navigation_handle) override {
    // Deliberately not RegisterCommonObservers(): keep the CPU, memory and UMA
    // log size cost small on TV devices. Only the core web vitals observer;
    // note it records FCP, LCP and INP but not CLS.
    tracker->AddObserver(
        std::make_unique<UmaPageLoadMetricsObserver>(/*is_incognito=*/false));
  }
};

}  // namespace

void MaybeAddPageLoadMetricsNavigationThrottle(
    content::NavigationThrottleRegistry& registry) {
  if (!IsEnabled() || !registry.GetNavigationHandle().IsInMainFrame()) {
    return;
  }
  page_load_metrics::MetricsNavigationThrottle::CreateAndAdd(registry);
}

void MaybeRegisterPageLoadMetricsBinder(
    content::RenderFrameHost& render_frame_host,
    blink::AssociatedInterfaceRegistry& associated_registry) {
  if (!IsEnabled()) {
    return;
  }
  associated_registry.AddInterface<page_load_metrics::mojom::PageLoadMetrics>(
      base::BindRepeating(
          [](content::RenderFrameHost* render_frame_host,
             mojo::PendingAssociatedReceiver<
                 page_load_metrics::mojom::PageLoadMetrics> receiver) {
            page_load_metrics::MetricsWebContentsObserver::BindPageLoadMetrics(
                std::move(receiver), render_frame_host);
          },
          &render_frame_host));
}

void MaybeInitializePageLoadMetricsForWebContents(
    content::WebContents* web_contents) {
  if (!IsEnabled()) {
    return;
  }
  page_load_metrics::MetricsWebContentsObserver::CreateForWebContents(
      web_contents, std::make_unique<CobaltPageLoadMetricsEmbedder>());
}

void FlushPageLoadMetrics(content::WebContents* web_contents) {
  if (!web_contents) {
    return;
  }
  auto* observer =
      page_load_metrics::MetricsWebContentsObserver::FromWebContents(
          web_contents);
  if (observer) {
    observer->FlushMetricsOnAppEnterBackground();
  }
}

}  // namespace cobalt
