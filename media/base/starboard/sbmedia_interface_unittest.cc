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

#include <stddef.h>

#include "base/rand_util.h"
#include "base/test/metrics/histogram_tester.h"
#include "media/base/starboard/sbmedia_histograms.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace media {
namespace {

constexpr char kValidVideoMime[] = "video/mp4; codecs=\"avc1.4d4015\"";
constexpr char kValidAudioMime[] = "audio/mp4; codecs=\"mp4a.40.2\"";

size_t GetTotalSampleCount(const base::HistogramTester& histogram_tester,
                           const char* histogram_name) {
  size_t total = 0;
  for (const auto& bucket : histogram_tester.GetAllSamples(histogram_name)) {
    total += static_cast<size_t>(bucket.count);
  }
  return total;
}

class SbMediaInterfaceTest : public testing::Test {
 protected:
  void SetUp() override {
    DefaultSbMediaInterface::ResetFirstCanPlayCallForTesting();
  }
};

TEST_F(SbMediaInterfaceTest, RecordsFirstAndSubsequentCanPlayLatency) {
  constexpr size_t kCallCount = 3;

  base::MetricsSubSampler::ScopedAlwaysSampleForTesting always_sample;
  base::HistogramTester histogram_tester;
  DefaultSbMediaInterface media_interface;

  media_interface.CanPlayMimeAndKeySystem(kValidVideoMime, "");
  media_interface.CanPlayMimeAndKeySystem(kValidAudioMime, "");
  media_interface.CanPlayMimeAndKeySystem("video/invalid", "");

  EXPECT_EQ(GetTotalSampleCount(histogram_tester,
                                kSbMediaCanPlayMimeAndKeySystemHistogram),
            1u);
  EXPECT_EQ(
      GetTotalSampleCount(histogram_tester,
                          kSbMediaCanPlayMimeAndKeySystemSubsequentHistogram),
      kCallCount - 1u);
}

TEST_F(SbMediaInterfaceTest, RecordsUnsupportedAndNullCanPlayInputs) {
  base::MetricsSubSampler::ScopedAlwaysSampleForTesting always_sample;
  base::HistogramTester histogram_tester;
  DefaultSbMediaInterface media_interface;

  EXPECT_EQ(media_interface.CanPlayMimeAndKeySystem("", ""),
            kSbMediaSupportTypeNotSupported);
  EXPECT_EQ(media_interface.CanPlayMimeAndKeySystem(nullptr, ""),
            kSbMediaSupportTypeNotSupported);

  EXPECT_EQ(GetTotalSampleCount(histogram_tester,
                                kSbMediaCanPlayMimeAndKeySystemHistogram),
            1u);
  EXPECT_EQ(
      GetTotalSampleCount(histogram_tester,
                          kSbMediaCanPlayMimeAndKeySystemSubsequentHistogram),
      1u);
}

TEST_F(SbMediaInterfaceTest, SubsamplingSuppressesSubsequentCanPlayLatency) {
  base::MetricsSubSampler::ScopedNeverSampleForTesting never_sample;
  DefaultSbMediaInterface media_interface;

  {
    base::HistogramTester histogram_tester;
    for (int i = 0; i < 5; ++i) {
      media_interface.CanPlayMimeAndKeySystem(kValidVideoMime, "");
    }
    // The first call in the process is always recorded regardless of
    // subsampling; subsequent calls are suppressed when subsampling rejects.
    EXPECT_EQ(GetTotalSampleCount(histogram_tester,
                                  kSbMediaCanPlayMimeAndKeySystemHistogram),
              1u);
    EXPECT_EQ(
        GetTotalSampleCount(histogram_tester,
                            kSbMediaCanPlayMimeAndKeySystemSubsequentHistogram),
        0u);
  }

  // Once the first call has already happened, neither histogram records while
  // subsampling is suppressed.
  {
    base::HistogramTester histogram_tester;
    media_interface.CanPlayMimeAndKeySystem(kValidAudioMime, "");
    EXPECT_EQ(GetTotalSampleCount(histogram_tester,
                                  kSbMediaCanPlayMimeAndKeySystemHistogram),
              0u);
    EXPECT_EQ(
        GetTotalSampleCount(histogram_tester,
                            kSbMediaCanPlayMimeAndKeySystemSubsequentHistogram),
        0u);
  }
}

}  // namespace
}  // namespace media
