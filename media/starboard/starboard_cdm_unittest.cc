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

#include "media/starboard/starboard_cdm.h"

#include <optional>
#include <string>

#include "base/functional/callback_helpers.h"
#include "base/memory/scoped_refptr.h"
#include "base/test/metrics/histogram_tester.h"
#include "base/test/task_environment.h"
#include "media/base/cdm_config.h"
#include "media/base/starboard/sbmedia_histograms.h"
#include "media/starboard/fake_starboard_drm_api.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace media {
namespace {

// StarboardCdm creates its DRM system when it is constructed and destroys it
// when its last reference is released. FakeStarboardDrmApi does both
// synchronously and never invokes the DRM callbacks.
class StarboardCdmTest : public ::testing::Test {
 protected:
  void SetUp() override { StarboardCdm::ResetFirstCreateForTesting(); }
  void TearDown() override {
    EXPECT_EQ(fake_api_.live_system_count(), 0);
    StarboardCdm::ResetFirstCreateForTesting();
  }

  scoped_refptr<StarboardCdm> CreateCdm() {
    return base::MakeRefCounted<StarboardCdm>(
        CdmConfig{.key_system = "com.widevine.alpha"}, base::DoNothing(),
        base::DoNothing(), base::DoNothing(), base::DoNothing(), &fake_api_);
  }

  base::test::SingleThreadTaskEnvironment task_environment_;
  FakeStarboardDrmApi fake_api_;
  base::HistogramTester histogram_tester_;
};

TEST_F(StarboardCdmTest, DestroysDrmSystemWhenReleased) {
  auto cdm = CreateCdm();
  ASSERT_TRUE(cdm->HasValidSbDrm());
  EXPECT_EQ(fake_api_.create_count(), 1);
  EXPECT_EQ(fake_api_.live_system_count(), 1);

  cdm.reset();
  EXPECT_EQ(fake_api_.destroy_count(), 1);
  EXPECT_EQ(fake_api_.live_system_count(), 0);
}

TEST_F(StarboardCdmTest, DoesNotDestroyInvalidDrmSystem) {
  fake_api_.set_create_succeeds(false);
  auto cdm = CreateCdm();
  ASSERT_FALSE(cdm->HasValidSbDrm());

  cdm.reset();
  EXPECT_EQ(fake_api_.destroy_count(), 0);
}

TEST_F(StarboardCdmTest, CreateSystemRecordsLatency) {
  auto first_cdm = CreateCdm();
  ASSERT_TRUE(first_cdm->HasValidSbDrm());
  histogram_tester_.ExpectTotalCount(kSbDrmCreateSystemHistogram, 1);
  histogram_tester_.ExpectTotalCount(kSbDrmCreateSystemSubsequentHistogram, 0);

  auto second_cdm = CreateCdm();
  ASSERT_TRUE(second_cdm->HasValidSbDrm());
  histogram_tester_.ExpectTotalCount(kSbDrmCreateSystemHistogram, 1);
  histogram_tester_.ExpectTotalCount(kSbDrmCreateSystemSubsequentHistogram, 1);
}

TEST_F(StarboardCdmTest,
       CreateSystemSkipsLatencyAndKeepsFirstSlotWhenCreateFails) {
  fake_api_.set_create_succeeds(false);
  auto failed_cdm = CreateCdm();
  ASSERT_FALSE(failed_cdm->HasValidSbDrm());

  histogram_tester_.ExpectTotalCount(kSbDrmCreateSystemHistogram, 0);
  histogram_tester_.ExpectTotalCount(kSbDrmCreateSystemSubsequentHistogram, 0);

  // A failed create must not consume the first-create slot.
  fake_api_.set_create_succeeds(true);
  auto succeeded_cdm = CreateCdm();
  ASSERT_TRUE(succeeded_cdm->HasValidSbDrm());

  histogram_tester_.ExpectTotalCount(kSbDrmCreateSystemHistogram, 1);
  histogram_tester_.ExpectTotalCount(kSbDrmCreateSystemSubsequentHistogram, 0);
}

TEST_F(StarboardCdmTest, GetDrmMetricsReturnsPayloadAndRecordsLatency) {
  fake_api_.set_metrics("YWJjMTIz");
  auto cdm = CreateCdm();
  ASSERT_TRUE(cdm->HasValidSbDrm());

  EXPECT_EQ(cdm->GetDrmMetrics(), "YWJjMTIz");
  EXPECT_EQ(cdm->GetDrmMetrics(), "YWJjMTIz");
  EXPECT_EQ(fake_api_.get_metrics_count(), 2);
  histogram_tester_.ExpectTotalCount(kSbDrmGetMetricsHistogram, 2);
}

TEST_F(StarboardCdmTest, GetDrmMetricsRecordsLatencyWhenUnsupported) {
  fake_api_.set_metrics(std::nullopt);
  auto cdm = CreateCdm();
  ASSERT_TRUE(cdm->HasValidSbDrm());

  EXPECT_EQ(cdm->GetDrmMetrics(), std::nullopt);
  EXPECT_EQ(fake_api_.get_metrics_count(), 1);
  histogram_tester_.ExpectTotalCount(kSbDrmGetMetricsHistogram, 1);
}

TEST_F(StarboardCdmTest, GetDrmMetricsRecordsLatencyWhenEmpty) {
  fake_api_.set_metrics("");
  auto cdm = CreateCdm();
  ASSERT_TRUE(cdm->HasValidSbDrm());

  EXPECT_EQ(cdm->GetDrmMetrics(), std::nullopt);
  EXPECT_EQ(fake_api_.get_metrics_count(), 1);
  histogram_tester_.ExpectTotalCount(kSbDrmGetMetricsHistogram, 1);
}

TEST_F(StarboardCdmTest,
       GetDrmMetricsRejectsOversizedPayloadButRecordsLatency) {
  fake_api_.set_metrics("YWJj", /*reported_size_override=*/1024 * 1024);
  auto cdm = CreateCdm();
  ASSERT_TRUE(cdm->HasValidSbDrm());

  EXPECT_EQ(cdm->GetDrmMetrics(), std::nullopt);
  EXPECT_EQ(fake_api_.get_metrics_count(), 1);
  histogram_tester_.ExpectTotalCount(kSbDrmGetMetricsHistogram, 1);
}

TEST_F(StarboardCdmTest, GetDrmMetricsRejectsNegativeSizeButRecordsLatency) {
  fake_api_.set_metrics("YWJj", /*reported_size_override=*/-1);
  auto cdm = CreateCdm();
  ASSERT_TRUE(cdm->HasValidSbDrm());

  EXPECT_EQ(cdm->GetDrmMetrics(), std::nullopt);
  EXPECT_EQ(fake_api_.get_metrics_count(), 1);
  histogram_tester_.ExpectTotalCount(kSbDrmGetMetricsHistogram, 1);
}

TEST_F(StarboardCdmTest, GetDrmMetricsSkipsCallAndUmaWhenDrmSystemInvalid) {
  fake_api_.set_create_succeeds(false);
  auto cdm = CreateCdm();
  ASSERT_FALSE(cdm->HasValidSbDrm());

  EXPECT_EQ(cdm->GetDrmMetrics(), std::nullopt);
  EXPECT_EQ(fake_api_.get_metrics_count(), 0);
  histogram_tester_.ExpectTotalCount(kSbDrmGetMetricsHistogram, 0);
}

}  // namespace
}  // namespace media
