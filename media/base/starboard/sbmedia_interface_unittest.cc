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

#include "media/base/starboard/sbmedia_interface.h"

#include "base/rand_util.h"
#include "base/test/metrics/histogram_tester.h"
#include "media/base/starboard/sbmedia_histograms.h"
#include "starboard/media.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace media {
namespace {

constexpr char kValidVideoMime[] = "video/mp4; codecs=\"avc1.4d4015\"";
constexpr char kValidAudioMime[] = "audio/mp4; codecs=\"mp4a.40.2\"";

TEST(SbMediaInterfaceTest, RecordsCanPlayLatencyWhenSampled) {
  base::MetricsSubSampler::ScopedAlwaysSampleForTesting always_sample;
  base::HistogramTester histogram_tester;
  DefaultSbMediaInterface media_interface;

  media_interface.CanPlayMimeAndKeySystem(kValidVideoMime, "");
  media_interface.CanPlayMimeAndKeySystem(kValidAudioMime, "");
  media_interface.CanPlayMimeAndKeySystem("video/invalid", "");

  histogram_tester.ExpectTotalCount(kSbMediaCanPlayMimeAndKeySystemHistogram,
                                    /*expected_count=*/3);
}

TEST(SbMediaInterfaceTest, RecordsUnsupportedAndNullCanPlayInputs) {
  base::MetricsSubSampler::ScopedAlwaysSampleForTesting always_sample;
  base::HistogramTester histogram_tester;
  DefaultSbMediaInterface media_interface;

  EXPECT_EQ(media_interface.CanPlayMimeAndKeySystem("", ""),
            kSbMediaSupportTypeNotSupported);
  EXPECT_EQ(media_interface.CanPlayMimeAndKeySystem(nullptr, ""),
            kSbMediaSupportTypeNotSupported);

  histogram_tester.ExpectTotalCount(kSbMediaCanPlayMimeAndKeySystemHistogram,
                                    /*expected_count=*/2);
}

TEST(SbMediaInterfaceTest, SubsamplingSuppressesCanPlayLatency) {
  base::MetricsSubSampler::ScopedNeverSampleForTesting never_sample;
  base::HistogramTester histogram_tester;
  DefaultSbMediaInterface media_interface;

  for (int i = 0; i < 5; ++i) {
    media_interface.CanPlayMimeAndKeySystem(kValidVideoMime, "");
  }
  histogram_tester.ExpectTotalCount(kSbMediaCanPlayMimeAndKeySystemHistogram,
                                    /*expected_count=*/0);
}

}  // namespace
}  // namespace media
