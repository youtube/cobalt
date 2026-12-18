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

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "base/containers/to_vector.h"
#include "base/functional/callback_helpers.h"
#include "base/memory/scoped_refptr.h"
#include "base/test/metrics/histogram_tester.h"
#include "base/test/task_environment.h"
#include "media/base/cdm_config.h"
#include "media/base/mock_filters.h"
#include "media/base/starboard/sbmedia_histograms.h"
#include "media/starboard/fake_starboard_drm_api.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace media {
namespace {

constexpr char kSessionId[] = "session-1";
constexpr uint8_t kInitData[] = {0x01, 0x02, 0x03};
constexpr uint8_t kResponse[] = {0x04, 0x05, 0x06};

// StarboardCdm creates its DRM system when it is constructed and destroys it
// when its last reference is released. FakeStarboardDrmApi does both
// synchronously and only invokes a DRM callback when a test asks it to.
class StarboardCdmTest : public ::testing::Test {
 protected:
  void TearDown() override { EXPECT_EQ(fake_api_.live_system_count(), 0); }

  scoped_refptr<StarboardCdm> CreateCdm() {
    return base::MakeRefCounted<StarboardCdm>(
        CdmConfig{.key_system = "com.widevine.alpha"}, base::DoNothing(),
        base::DoNothing(), base::DoNothing(), base::DoNothing(), &fake_api_);
  }

  // Creates a session on |cdm| the way a page would, with the fake answering
  // the session request, and returns the session ID.
  std::string CreateSession(StarboardCdm& cdm) {
    std::string session_id;
    cdm.CreateSessionAndGenerateRequest(
        CdmSessionType::kTemporary, EmeInitDataType::CENC,
        base::ToVector(kInitData),
        std::make_unique<MockCdmSessionPromise>(/*expect_success=*/true,
                                                &session_id));
    fake_api_.RunSessionUpdateRequestCallback(kSessionId);
    task_environment_.RunUntilIdle();
    return session_id;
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

// The first successful create in the process is recorded to the base
// histogram, so whether it lands there depends on tests that ran earlier. At
// most one create can be the first, so all the others are subsequent.
TEST_F(StarboardCdmTest, CreateSystemRecordsLatency) {
  constexpr int kCreateCount = 2;
  auto first_cdm = CreateCdm();
  auto second_cdm = CreateCdm();
  ASSERT_TRUE(first_cdm->HasValidSbDrm());
  ASSERT_TRUE(second_cdm->HasValidSbDrm());

  base::HistogramTester::CountsMap counts =
      histogram_tester_.GetTotalCountsForPrefix(kSbDrmCreateSystemHistogram);
  EXPECT_LE(counts[kSbDrmCreateSystemHistogram], 1);
  EXPECT_EQ(counts[kSbDrmCreateSystemSubsequentHistogram],
            kCreateCount - counts[kSbDrmCreateSystemHistogram]);
}

TEST_F(StarboardCdmTest, CreateSystemSkipsLatencyWhenCreateFails) {
  fake_api_.set_create_succeeds(false);
  auto cdm = CreateCdm();
  ASSERT_FALSE(cdm->HasValidSbDrm());

  histogram_tester_.ExpectTotalCount(kSbDrmCreateSystemHistogram, 0);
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

TEST_F(StarboardCdmTest, GenerateSessionUpdateRequestRecordsLatency) {
  auto cdm = CreateCdm();
  ASSERT_TRUE(cdm->HasValidSbDrm());

  // The fake never answers the request, so the promise is rejected when the
  // CDM is destroyed.
  cdm->CreateSessionAndGenerateRequest(
      CdmSessionType::kTemporary, EmeInitDataType::CENC,
      base::ToVector(kInitData),
      std::make_unique<MockCdmSessionPromise>(/*expect_success=*/false,
                                              /*new_session_id=*/nullptr));
  EXPECT_EQ(fake_api_.generate_session_update_request_count(), 1);
  histogram_tester_.ExpectTotalCount(
      kSbDrmGenerateSessionUpdateRequestHistogram, 1);
}

TEST_F(StarboardCdmTest, UpdateSessionRecordsLatency) {
  auto cdm = CreateCdm();
  ASSERT_TRUE(cdm->HasValidSbDrm());
  const std::string session_id = CreateSession(*cdm);
  ASSERT_EQ(session_id, kSessionId);

  // The fake never reports the update, so the promise is rejected when the CDM
  // is destroyed.
  cdm->UpdateSession(
      session_id, base::ToVector(kResponse),
      std::make_unique<MockCdmPromise>(/*expect_success=*/false));
  EXPECT_EQ(fake_api_.update_session_count(), 1);
  histogram_tester_.ExpectTotalCount(kSbDrmUpdateSessionHistogram, 1);
}

TEST_F(StarboardCdmTest, UpdateSessionSkipsCallAndUmaForUnknownSession) {
  auto cdm = CreateCdm();
  ASSERT_TRUE(cdm->HasValidSbDrm());

  cdm->UpdateSession(
      kSessionId, base::ToVector(kResponse),
      std::make_unique<MockCdmPromise>(/*expect_success=*/false));
  EXPECT_EQ(fake_api_.update_session_count(), 0);
  histogram_tester_.ExpectTotalCount(kSbDrmUpdateSessionHistogram, 0);
}

TEST_F(StarboardCdmTest, CloseSessionRecordsLatency) {
  auto cdm = CreateCdm();
  ASSERT_TRUE(cdm->HasValidSbDrm());
  const std::string session_id = CreateSession(*cdm);
  ASSERT_EQ(session_id, kSessionId);

  cdm->CloseSession(session_id,
                    std::make_unique<MockCdmPromise>(/*expect_success=*/true));
  EXPECT_EQ(fake_api_.close_session_count(), 1);
  histogram_tester_.ExpectTotalCount(kSbDrmCloseSessionHistogram, 1);
}

TEST_F(StarboardCdmTest, CloseSessionSkipsCallAndUmaForUnknownSession) {
  auto cdm = CreateCdm();
  ASSERT_TRUE(cdm->HasValidSbDrm());

  // Closing an unknown session resolves the promise without calling Starboard.
  cdm->CloseSession(kSessionId,
                    std::make_unique<MockCdmPromise>(/*expect_success=*/true));
  EXPECT_EQ(fake_api_.close_session_count(), 0);
  histogram_tester_.ExpectTotalCount(kSbDrmCloseSessionHistogram, 0);
}

}  // namespace
}  // namespace media
