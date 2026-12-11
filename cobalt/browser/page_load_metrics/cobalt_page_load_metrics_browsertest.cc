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

#include <cstddef>
#include <memory>
#include <string_view>

#include "base/logging.h"
#include "base/metrics/persistent_histogram_allocator.h"
#include "base/metrics/persistent_memory_allocator.h"
#include "base/metrics/statistics_recorder.h"
#include "base/test/metrics/histogram_tester.h"
#include "base/test/scoped_feature_list.h"
#include "cobalt/browser/page_load_metrics/cobalt_page_load_metrics_initialize.h"
#include "cobalt/common/page_load_metrics/features.h"
#include "cobalt/testing/browser_tests/browser/test_shell.h"
#include "cobalt/testing/browser_tests/content_browser_test.h"
#include "components/page_load_metrics/browser/metrics_web_contents_observer.h"
#include "components/page_load_metrics/browser/observers/core/uma_page_load_metrics_observer.h"
#include "components/page_load_metrics/browser/page_load_metrics_test_waiter.h"
#include "content/public/browser/web_contents.h"
#include "content/public/test/browser_test.h"
#include "content/public/test/browser_test_utils.h"
#include "net/test/embedded_test_server/embedded_test_server.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "third_party/blink/public/common/input/web_mouse_event.h"
#include "url/gurl.h"

namespace cobalt {

namespace {

using page_load_metrics::PageLoadMetricsTestWaiter;
using TimingField = PageLoadMetricsTestWaiter::TimingField;

// Adds a click handler that changes the DOM, so the click is an interaction
// that produces a next paint. window.clickPromise resolves once the handler
// has run, so a test can wait until the renderer has processed the click.
constexpr char kInstallClickHandlerScript[] = R"(
  window.clickPromise = new Promise((resolve) => {
    document.body.addEventListener('click', () => {
      const p = document.createElement('p');
      p.textContent = 'clicked';
      document.body.appendChild(p);
      resolve(true);
    }, {once: true});
  });
  true;
)";

// Bytes of the global (persistent) histogram allocator in use, or 0 if there
// is none. On devices all browser histograms live in this allocator, which
// Cobalt caps at 128 KiB.
size_t GlobalHistogramAllocatorUsedBytes() {
  base::GlobalHistogramAllocator* allocator =
      base::GlobalHistogramAllocator::Get();
  return allocator ? allocator->memory_allocator()->used() : 0;
}

// Number of PageLoad.* histograms that exist in this process.
size_t CountPageLoadHistograms() {
  size_t count = 0;
  for (const base::HistogramBase* histogram :
       base::StatisticsRecorder::GetHistograms()) {
    if (std::string_view(histogram->histogram_name())
            .starts_with("PageLoad.")) {
      ++count;
    }
  }
  return count;
}

// Upper bound for PageLoadHistogramCountIsBounded. One page load created 56
// PageLoad.* histograms (about 16 KB of the 128 KiB allocator) when this was
// written.
constexpr size_t kMaxPageLoadHistograms = 80;

}  // namespace

class CobaltPageLoadMetricsBrowserTest : public content::ContentBrowserTest {
 public:
  CobaltPageLoadMetricsBrowserTest() {
    feature_list_.InitAndEnableFeature(features::kCobaltPageLoadMetrics);
  }
  ~CobaltPageLoadMetricsBrowserTest() override = default;

 protected:
  content::WebContents* web_contents() { return shell()->web_contents(); }

  // Navigates to a page with text content and waits until the browser process
  // has received its FCP and LCP.
  void NavigateAndWaitForPaints() {
    ASSERT_TRUE(embedded_test_server()->Start());
    // The waiter only observes page loads that start after it's created.
    waiter_ = std::make_unique<PageLoadMetricsTestWaiter>(web_contents());
    waiter_->AddPageExpectation(TimingField::kFirstContentfulPaint);
    waiter_->AddPageExpectation(TimingField::kLargestContentfulPaint);
    ASSERT_TRUE(content::NavigateToURL(
        web_contents(), embedded_test_server()->GetURL("/title1.html")));
    waiter_->Wait();
  }

  // Clicks on the page and waits until the browser process has received the
  // interaction. Call after NavigateAndWaitForPaints().
  void ClickAndWaitForInteraction() {
    ASSERT_TRUE(content::ExecJs(web_contents(), kInstallClickHandlerScript));
    ASSERT_TRUE(waiter_);
    waiter_->AddNumInteractionsExpectation(1);
    content::SimulateMouseClick(web_contents(), 0,
                                blink::WebMouseEvent::Button::kLeft);
    waiter_->Wait();
  }

  base::HistogramTester histogram_tester_;
  std::unique_ptr<PageLoadMetricsTestWaiter> waiter_;

 private:
  base::test::ScopedFeatureList feature_list_;
};

IN_PROC_BROWSER_TEST_F(CobaltPageLoadMetricsBrowserTest,
                       AttachesMetricsWebContentsObserver) {
  EXPECT_TRUE(page_load_metrics::MetricsWebContentsObserver::FromWebContents(
      web_contents()));
}

// FCP is recorded as soon as the browser process receives it.
IN_PROC_BROWSER_TEST_F(CobaltPageLoadMetricsBrowserTest,
                       RecordsFirstContentfulPaint) {
  NavigateAndWaitForPaints();

  histogram_tester_.ExpectTotalCount(internal::kHistogramFirstContentfulPaint,
                                     1);
}

// LCP and INP are only recorded when the page ends or on flush, which is what
// Cobalt does on conceal.
IN_PROC_BROWSER_TEST_F(CobaltPageLoadMetricsBrowserTest,
                       FlushRecordsLargestContentfulPaintAndInteractions) {
  NavigateAndWaitForPaints();
  ClickAndWaitForInteraction();

  histogram_tester_.ExpectTotalCount(internal::kHistogramLargestContentfulPaint,
                                     0);
  histogram_tester_.ExpectTotalCount(
      internal::kHistogramUserInteractionLatencyHighPercentile2MaxEventDuration,
      0);

  FlushPageLoadMetrics(web_contents());

  histogram_tester_.ExpectTotalCount(internal::kHistogramLargestContentfulPaint,
                                     1);
  histogram_tester_.ExpectTotalCount(
      internal::kHistogramUserInteractionLatencyHighPercentile2MaxEventDuration,
      1);
  histogram_tester_.ExpectUniqueSample(internal::kHistogramNumInteractions, 1,
                                       1);
}

// Observers stop after a flush, so a second flush (e.g. a second conceal of
// the same page) doesn't record the page again.
IN_PROC_BROWSER_TEST_F(CobaltPageLoadMetricsBrowserTest,
                       SecondFlushDoesNotRecordAgain) {
  NavigateAndWaitForPaints();

  FlushPageLoadMetrics(web_contents());
  FlushPageLoadMetrics(web_contents());

  histogram_tester_.ExpectTotalCount(internal::kHistogramLargestContentfulPaint,
                                     1);
}

// Navigating away completes the page, which also records LCP.
IN_PROC_BROWSER_TEST_F(CobaltPageLoadMetricsBrowserTest,
                       NavigatingAwayRecordsLargestContentfulPaint) {
  NavigateAndWaitForPaints();

  ASSERT_TRUE(content::NavigateToURL(
      web_contents(), embedded_test_server()->GetURL("/title2.html")));

  histogram_tester_.ExpectTotalCount(internal::kHistogramLargestContentfulPaint,
                                     1);
}

// The renderer buffers timing updates and sends the latest ones when the page
// is hidden. Cobalt flushes after the conceal ack, so an interaction that's
// still buffered when the app is concealed must still be recorded.
IN_PROC_BROWSER_TEST_F(CobaltPageLoadMetricsBrowserTest,
                       HidingDeliversBufferedInteractionBeforeFlush) {
  NavigateAndWaitForPaints();
  ASSERT_TRUE(content::ExecJs(web_contents(), kInstallClickHandlerScript));
  waiter_->AddNumInteractionsExpectation(1);
  content::SimulateMouseClick(web_contents(), 0,
                              blink::WebMouseEvent::Button::kLeft);
  // Make sure the renderer has handled the click before hiding the page, so
  // the interaction is still buffered there rather than not yet dispatched.
  ASSERT_EQ(true, content::EvalJs(web_contents(), "window.clickPromise"));

  // Same order as AppEventRunner::DoConceal(): hide, then flush. Waiting for
  // the interaction here stands in for DoConceal()'s wait for the conceal ack,
  // by which time the renderer has sent its buffered updates.
  web_contents()->WasHidden();
  waiter_->Wait();
  FlushPageLoadMetrics(web_contents());

  histogram_tester_.ExpectTotalCount(
      internal::kHistogramUserInteractionLatencyHighPercentile2MaxEventDuration,
      1);
  histogram_tester_.ExpectUniqueSample(internal::kHistogramNumInteractions, 1,
                                       1);
}

// One page load with this feature creates a few dozen PageLoad.* histograms,
// all of which take space in Cobalt's 128 KiB persistent histogram allocator.
// Keep the count bounded so adding observers (or upstream adding histograms)
// gets noticed. With the feature off there are none (see RecordsNothing).
IN_PROC_BROWSER_TEST_F(CobaltPageLoadMetricsBrowserTest,
                       PageLoadHistogramCountIsBounded) {
  const size_t used_before = GlobalHistogramAllocatorUsedBytes();
  NavigateAndWaitForPaints();
  ClickAndWaitForInteraction();
  FlushPageLoadMetrics(web_contents());
  const size_t used_after = GlobalHistogramAllocatorUsedBytes();

  const size_t count = CountPageLoadHistograms();
  LOG(INFO) << "PageLoad.* histograms: " << count
            << "; histogram allocator growth: " << (used_after - used_before)
            << " bytes";
  EXPECT_GT(count, 0u);
  EXPECT_LE(count, kMaxPageLoadHistograms);
}

class CobaltPageLoadMetricsDisabledBrowserTest
    : public content::ContentBrowserTest {
 public:
  CobaltPageLoadMetricsDisabledBrowserTest() {
    feature_list_.InitAndDisableFeature(features::kCobaltPageLoadMetrics);
  }
  ~CobaltPageLoadMetricsDisabledBrowserTest() override = default;

 private:
  base::test::ScopedFeatureList feature_list_;
};

IN_PROC_BROWSER_TEST_F(CobaltPageLoadMetricsDisabledBrowserTest,
                       RecordsNothing) {
  base::HistogramTester histogram_tester;
  content::WebContents* web_contents = shell()->web_contents();
  EXPECT_FALSE(page_load_metrics::MetricsWebContentsObserver::FromWebContents(
      web_contents));

  ASSERT_TRUE(embedded_test_server()->Start());
  ASSERT_TRUE(content::NavigateToURL(
      web_contents, embedded_test_server()->GetURL("/title1.html")));
  // Flushing without an observer is a no-op.
  FlushPageLoadMetrics(web_contents);

  histogram_tester.ExpectTotalCount(internal::kHistogramFirstContentfulPaint,
                                    0);
  histogram_tester.ExpectTotalCount(internal::kHistogramLargestContentfulPaint,
                                    0);
  EXPECT_EQ(CountPageLoadHistograms(), 0u);
}

}  // namespace cobalt
