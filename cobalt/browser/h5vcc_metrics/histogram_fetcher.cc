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

#include "cobalt/browser/h5vcc_metrics/histogram_fetcher.h"

#include "base/base64url.h"
#include "base/logging.h"
#include "base/metrics/histogram.h"
#include "base/metrics/sample_vector.h"
#include "base/metrics/statistics_recorder.h"
#include "components/metrics/metrics_log.h"
#include "components/metrics/metrics_service_client.h"
#include "components/metrics/metrics_state_manager.h"
#include "components/metrics_services_manager/metrics_services_manager.h"
#include "third_party/metrics_proto/chrome_user_metrics_extension.pb.h"
#include "third_party/metrics_proto/cobalt_uma_event.pb.h"

namespace h5vcc_metrics {

namespace {

bool HasNegativeBucketCount(const base::HistogramSamples& samples) {
  base::HistogramBase::Sample32 min;
  int64_t max;
  base::HistogramBase::Count32 count;
  for (std::unique_ptr<base::SampleCountIterator> it = samples.Iterator();
       !it->Done(); it->Next()) {
    it->Get(&min, &max, &count);
    if (count < 0) {
      return true;
    }
  }
  return false;
}

}  // namespace

HistogramFetcher::HistogramFetcher() = default;
HistogramFetcher::~HistogramFetcher() = default;

std::string HistogramFetcher::FetchHistograms(
    metrics::MetricsStateManager* state_manager,
    metrics::MetricsServiceClient* service_client) {
  CHECK_CALLED_ON_VALID_THREAD(thread_checker_);
  CHECK(state_manager);
  CHECK(service_client);

  // Synchronously fetch subprocess histograms that live in shared memory.
  base::StatisticsRecorder::ImportProvidedHistogramsSync();

  if (state_manager->client_id().empty()) {
    return std::string();
  }

  ::metrics::ChromeUserMetricsExtension uma_proto;
  metrics::MetricsLog log(state_manager->client_id(), /*session_id=*/1,
                          metrics::MetricsLog::LogType::ONGOING_LOG,
                          service_client);

  for (base::HistogramBase* const histogram :
       base::StatisticsRecorder::GetHistograms()) {
    // Take a single snapshot per histogram to avoid the race window between
    // back-to-back SnapshotSamples() calls.
    auto samples = histogram->SnapshotSamples();

    if (samples->TotalCount() <= 0) {
      continue;
    }

    const uint32_t corruption = histogram->FindCorruption(*samples);
    if (corruption != base::HistogramBase::NO_INCONSISTENCIES) {
      DLOG(ERROR) << "Histogram: \"" << histogram->histogram_name()
                  << "\" has data corruption: " << corruption;
      continue;
    }

    const uint64_t histogram_hash = histogram->name_hash();
    auto it = last_histogram_samples_.find(histogram_hash);

    if (it == last_histogram_samples_.end()) {
      if (HasNegativeBucketCount(*samples)) {
        continue;
      }
      log.RecordHistogramDelta(histogram->histogram_name(), *samples);
      last_histogram_samples_[histogram_hash] = std::move(samples);
      continue;
    }

    // `samples` now contains the delta since the previous snapshot.
    if (!samples->Subtract(*it->second)) {
      continue;
    }

    if (samples->TotalCount() <= 0 || HasNegativeBucketCount(*samples)) {
      continue;
    }

    // Update the baseline from the single snapshot (`old + (new - old)`).
    if (!it->second->Add(*samples)) {
      continue;
    }
    log.RecordHistogramDelta(histogram->histogram_name(), *samples);
  }
  std::string encoded_log;
  log.FinalizeLog(false, service_client->GetVersionString(),
                  log.GetCurrentClockTime(false), &encoded_log);
  uma_proto.CopyFrom(*log.uma_proto());

  cobalt::browser::metrics::CobaltUMAEvent cobalt_proto;
  cobalt_proto.mutable_histogram_event()->CopyFrom(uma_proto.histogram_event());

  std::string serialized_proto;
  cobalt_proto.SerializeToString(&serialized_proto);

  std::string base64_encoded_proto;
  base::Base64UrlEncode(serialized_proto,
                        base::Base64UrlEncodePolicy::INCLUDE_PADDING,
                        &base64_encoded_proto);
  return base64_encoded_proto;
}

}  // namespace h5vcc_metrics
