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

#include "base/containers/to_vector.h"
#include "base/functional/callback_helpers.h"
#include "base/memory/scoped_refptr.h"
#include "base/test/bind.h"
#include "base/test/metrics/histogram_tester.h"
#include "base/test/task_environment.h"
#include "base/time/time.h"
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

  // Creates a session on |cdm|, with the fake answering its request, and
  // returns the ID that the session promise resolved with.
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

  base::test::SingleThreadTaskEnvironment task_environment_{
      base::test::TaskEnvironment::TimeSource::MOCK_TIME};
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

TEST_F(StarboardCdmTest, GenerateSessionUpdateRequestRecordsLatency) {
  constexpr base::TimeDelta kCallTime = base::Milliseconds(30);
  fake_api_.set_on_generate_session_update_request(base::BindLambdaForTesting(
      [&]() { task_environment_.AdvanceClock(kCallTime); }));
  auto cdm = CreateCdm();
  ASSERT_TRUE(cdm->HasValidSbDrm());

  histogram_tester_.ExpectTotalCount(
      kSbDrmGenerateSessionUpdateRequestHistogram, 0);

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
  EXPECT_EQ(histogram_tester_.GetTotalSum(
                kSbDrmGenerateSessionUpdateRequestHistogram),
            kCallTime.InMicroseconds());
}

TEST_F(StarboardCdmTest, UpdateSessionRecordsLatency) {
  constexpr base::TimeDelta kCallTime = base::Milliseconds(20);
  fake_api_.set_on_update_session(base::BindLambdaForTesting(
      [&]() { task_environment_.AdvanceClock(kCallTime); }));
  auto cdm = CreateCdm();
  ASSERT_TRUE(cdm->HasValidSbDrm());
  ASSERT_EQ(CreateSession(*cdm), kSessionId);
  histogram_tester_.ExpectTotalCount(kSbDrmUpdateSessionHistogram, 0);

  // The fake never reports the update, so the promise is rejected when the CDM
  // is destroyed.
  cdm->UpdateSession(
      kSessionId, base::ToVector(kResponse),
      std::make_unique<MockCdmPromise>(/*expect_success=*/false));
  EXPECT_EQ(fake_api_.update_session_count(), 1);
  histogram_tester_.ExpectTotalCount(kSbDrmUpdateSessionHistogram, 1);
  EXPECT_EQ(histogram_tester_.GetTotalSum(kSbDrmUpdateSessionHistogram),
            kCallTime.InMicroseconds());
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
  constexpr base::TimeDelta kCallTime = base::Milliseconds(20);
  fake_api_.set_on_close_session(base::BindLambdaForTesting(
      [&]() { task_environment_.AdvanceClock(kCallTime); }));
  auto cdm = CreateCdm();
  ASSERT_TRUE(cdm->HasValidSbDrm());
  ASSERT_EQ(CreateSession(*cdm), kSessionId);
  histogram_tester_.ExpectTotalCount(kSbDrmCloseSessionHistogram, 0);

  cdm->CloseSession(kSessionId,
                    std::make_unique<MockCdmPromise>(/*expect_success=*/true));
  EXPECT_EQ(fake_api_.close_session_count(), 1);
  histogram_tester_.ExpectTotalCount(kSbDrmCloseSessionHistogram, 1);
  EXPECT_EQ(histogram_tester_.GetTotalSum(kSbDrmCloseSessionHistogram),
            kCallTime.InMicroseconds());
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
