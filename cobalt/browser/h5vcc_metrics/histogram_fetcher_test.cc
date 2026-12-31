// Copyright 2025 The Cobalt Authors. All Rights Reserved.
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

#include "cobalt/browser/h5vcc_metrics/histogram_fetcher.h"

#include "base/base64url.h"
#include "base/metrics/bucket_ranges.h"
#include "base/metrics/histogram.h"
#include "base/metrics/histogram_functions.h"
#include "base/metrics/histogram_macros.h"
#include "base/metrics/histogram_samples.h"
#include "base/metrics/metrics_hashes.h"
#include "base/metrics/sample_vector.h"
#include "base/metrics/statistics_recorder.h"
#include "base/test/task_environment.h"
#include "cobalt/browser/metrics/cobalt_enabled_state_provider.h"
#include "components/metrics/metrics_pref_names.h"
#include "components/metrics/metrics_service.h"
#include "components/metrics/metrics_state_manager.h"
#include "components/metrics/test/test_metrics_service_client.h"
#include "components/prefs/testing_pref_service.h"
#include "testing/gmock/include/gmock/gmock.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "third_party/metrics_proto/cobalt_uma_event.pb.h"

namespace h5vcc_metrics {

namespace {
const char kTestHistogram[] = "Test.Histogram";
}  // namespace

class HistogramFetcherTest : public ::testing::Test {
 protected:
  void SetUp() override {
    // Register all metric-related prefs.
    metrics::MetricsService::RegisterPrefs(prefs_.registry());
    prefs_.registry()->RegisterBooleanPref(
        metrics::prefs::kMetricsReportingEnabled, false);

    // Set the state to enabled for the test.
    prefs_.SetBoolean(metrics::prefs::kMetricsReportingEnabled, true);
    // Set a valid client ID to satisfy the DCHECK.
    prefs_.SetString(metrics::prefs::kMetricsClientID,
                     service_client_.get_client_id());

    // Create a MetricsStateManager.
    enabled_state_provider_ =
        std::make_unique<cobalt::CobaltEnabledStateProvider>(&prefs_);
    state_manager_ = metrics::MetricsStateManager::Create(
        &prefs_, enabled_state_provider_.get(), std::wstring(),
        base::FilePath());
  }

  base::test::TaskEnvironment task_environment_;
  TestingPrefServiceSimple prefs_;
  metrics::TestMetricsServiceClient service_client_;
  std::unique_ptr<cobalt::CobaltEnabledStateProvider> enabled_state_provider_;
  std::unique_ptr<metrics::MetricsStateManager> state_manager_;
};

TEST_F(HistogramFetcherTest, FetchHistograms_CalculatesDeltaCorrectly) {
  HistogramFetcher fetcher;

  // Establish baseline and check for the histogram snapshot.
  fetcher.FetchHistograms(state_manager_.get(), &service_client_);
  UMA_HISTOGRAM_BOOLEAN(kTestHistogram, true);
  std::string returned_base64 =
      fetcher.FetchHistograms(state_manager_.get(), &service_client_);

  std::string decoded_proto;
  ASSERT_TRUE(base::Base64UrlDecode(
      returned_base64, base::Base64UrlDecodePolicy::REQUIRE_PADDING,
      &decoded_proto));

  cobalt::browser::metrics::CobaltUMAEvent uma_event;
  ASSERT_TRUE(uma_event.ParseFromString(decoded_proto));
  ASSERT_THAT(uma_event.histogram_event(), testing::SizeIs(1));
  EXPECT_EQ(uma_event.histogram_event(0).name_hash(),
            base::HashMetricName(kTestHistogram));

  // Add another sample and check for a second time.
  UMA_HISTOGRAM_BOOLEAN(kTestHistogram, false);
  returned_base64 =
      fetcher.FetchHistograms(state_manager_.get(), &service_client_);

  ASSERT_TRUE(base::Base64UrlDecode(
      returned_base64, base::Base64UrlDecodePolicy::REQUIRE_PADDING,
      &decoded_proto));
  ASSERT_TRUE(uma_event.ParseFromString(decoded_proto));
  ASSERT_THAT(uma_event.histogram_event(), testing::SizeIs(1));
  EXPECT_EQ(uma_event.histogram_event(0).name_hash(),
            base::HashMetricName(kTestHistogram));
}

TEST_F(HistogramFetcherTest, FetchHistograms_SkipsCorruptHistogram) {
  auto statistics_recorder =
      base::StatisticsRecorder::CreateTemporaryForTesting();
  constexpr char kCorruptHistogram[] = "Test.CorruptHistogram";
  auto* histogram = static_cast<base::Histogram*>(base::Histogram::FactoryGet(
      kCorruptHistogram, 1, 64, 8, base::HistogramBase::kNoFlags));
  histogram->Add(10);

  auto* bucket_ranges =
      const_cast<base::BucketRanges*>(histogram->bucket_ranges());
  const base::HistogramBase::Sample32 orig_range_1 = bucket_ranges->range(1);
  bucket_ranges->set_range(1, bucket_ranges->range(2));
  bucket_ranges->set_range(2, orig_range_1);

  HistogramFetcher fetcher;
  std::string returned_base64 =
      fetcher.FetchHistograms(state_manager_.get(), &service_client_);

  // Restore bucket ranges before assertions so the histogram destructor does
  // not DCHECK on exit.
  bucket_ranges->set_range(2, bucket_ranges->range(1));
  bucket_ranges->set_range(1, orig_range_1);

  std::string decoded_proto;
  ASSERT_TRUE(base::Base64UrlDecode(
      returned_base64, base::Base64UrlDecodePolicy::REQUIRE_PADDING,
      &decoded_proto));
  cobalt::browser::metrics::CobaltUMAEvent uma_event;
  ASSERT_TRUE(uma_event.ParseFromString(decoded_proto));
  EXPECT_TRUE(uma_event.histogram_event().empty());

  // Once valid again, the histogram should be emitted because the corrupt
  // snapshot was not saved as a baseline.
  returned_base64 =
      fetcher.FetchHistograms(state_manager_.get(), &service_client_);
  ASSERT_TRUE(base::Base64UrlDecode(
      returned_base64, base::Base64UrlDecodePolicy::REQUIRE_PADDING,
      &decoded_proto));
  ASSERT_TRUE(uma_event.ParseFromString(decoded_proto));
  ASSERT_THAT(uma_event.histogram_event(), testing::SizeIs(1));
  EXPECT_EQ(uma_event.histogram_event(0).name_hash(),
            base::HashMetricName(kCorruptHistogram));
}

TEST_F(HistogramFetcherTest, FetchHistograms_SkipsNegativeBucketDelta) {
  auto statistics_recorder =
      base::StatisticsRecorder::CreateTemporaryForTesting();
  constexpr char kNegativeDeltaHistogram[] = "Test.NegativeDeltaHistogram";
  auto* histogram =
      static_cast<base::Histogram*>(base::BooleanHistogram::FactoryGet(
          kNegativeDeltaHistogram, base::HistogramBase::kNoFlags));
  histogram->AddCount(1, 3);

  HistogramFetcher fetcher;
  std::string returned_base64 =
      fetcher.FetchHistograms(state_manager_.get(), &service_client_);
  std::string decoded_proto;
  ASSERT_TRUE(base::Base64UrlDecode(
      returned_base64, base::Base64UrlDecodePolicy::REQUIRE_PADDING,
      &decoded_proto));
  cobalt::browser::metrics::CobaltUMAEvent uma_event;
  ASSERT_TRUE(uma_event.ParseFromString(decoded_proto));
  ASSERT_THAT(uma_event.histogram_event(), testing::SizeIs(1));

  // Decrement bucket 1 while increasing bucket 0 so TotalCount() stays positive
  // and FindCorruption() passes, but the delta contains a negative bucket.
  base::SampleVector decrement(histogram->bucket_ranges());
  decrement.Accumulate(1, -1);
  decrement.Accumulate(0, 4);
  histogram->AddSamples(decrement);

  returned_base64 =
      fetcher.FetchHistograms(state_manager_.get(), &service_client_);
  ASSERT_TRUE(base::Base64UrlDecode(
      returned_base64, base::Base64UrlDecodePolicy::REQUIRE_PADDING,
      &decoded_proto));
  ASSERT_TRUE(uma_event.ParseFromString(decoded_proto));
  EXPECT_TRUE(uma_event.histogram_event().empty());

  // Restore bucket 1 so the delta relative to the untouched baseline is purely
  // non-negative (+4 in bucket 0).
  histogram->AddCount(1, 1);
  returned_base64 =
      fetcher.FetchHistograms(state_manager_.get(), &service_client_);
  ASSERT_TRUE(base::Base64UrlDecode(
      returned_base64, base::Base64UrlDecodePolicy::REQUIRE_PADDING,
      &decoded_proto));
  ASSERT_TRUE(uma_event.ParseFromString(decoded_proto));
  ASSERT_THAT(uma_event.histogram_event(), testing::SizeIs(1));
  EXPECT_EQ(uma_event.histogram_event(0).name_hash(),
            base::HashMetricName(kNegativeDeltaHistogram));
  ASSERT_EQ(uma_event.histogram_event(0).bucket_size(), 1);
  EXPECT_EQ(uma_event.histogram_event(0).bucket(0).count(), 4);
}

}  // namespace h5vcc_metrics
