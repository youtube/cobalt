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
#include "base/test/bind.h"
#include "base/test/metrics/histogram_tester.h"
#include "base/test/task_environment.h"
#include "base/time/time.h"
#include "media/base/cdm_callback_promise.h"
#include "media/base/cdm_config.h"
#include "media/base/mock_filters.h"
#include "media/base/starboard/sbmedia_histograms.h"
#include "media/starboard/fake_starboard_drm_api.h"
#include "testing/gmock/include/gmock/gmock.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace media {
namespace {

using ::testing::ElementsAre;

constexpr char kSessionId[] = "session-1";
constexpr uint8_t kInitData[] = {0x01, 0x02, 0x03};
constexpr uint8_t kResponse[] = {0x04, 0x05, 0x06};
constexpr uint8_t kCertificate[] = {0x01, 0x02, 0x03};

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

  // Calls SetServerCertificate() with a promise that appends its result to
  // |promise_results_|.
  void SetServerCertificate(StarboardCdm& cdm) {
    cdm.SetServerCertificate(
        base::ToVector(kCertificate),
        std::make_unique<CdmCallbackPromise<>>(
            base::BindLambdaForTesting(
                [this]() { promise_results_.push_back(std::nullopt); }),
            base::BindLambdaForTesting(
                [this](CdmPromise::Exception exception, uint32_t system_code,
                       const std::string& error_message) {
                  promise_results_.push_back(exception);
                })));
  }

  base::test::SingleThreadTaskEnvironment task_environment_{
      base::test::TaskEnvironment::TimeSource::MOCK_TIME};
  FakeStarboardDrmApi fake_api_;
  base::HistogramTester histogram_tester_;
  // The results of the promises passed to SetServerCertificate(), in the order
  // they were settled: the exception, or std::nullopt if resolved.
  std::vector<std::optional<CdmPromise::Exception>> promise_results_;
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

TEST_F(StarboardCdmTest, SetServerCertificateRejectsWhenNotUpdatable) {
  fake_api_.set_server_certificate_updatable(false);
  auto cdm = CreateCdm();
  ASSERT_TRUE(cdm->HasValidSbDrm());

  SetServerCertificate(*cdm);

  EXPECT_THAT(promise_results_,
              ElementsAre(CdmPromise::Exception::NOT_SUPPORTED_ERROR));
  EXPECT_TRUE(fake_api_.server_certificate_tickets().empty());
  histogram_tester_.ExpectUniqueSample(
      kIsDrmServerCertificateUpdatableHistogram, false, 1);
  histogram_tester_.ExpectTotalCount(kSbDrmUpdateServerCertificateHistogram, 0);
  histogram_tester_.ExpectTotalCount(
      kSbDrmUpdateServerCertificateToCallbackHistogram, 0);
}

// Widevine runs the callback inside the call.
TEST_F(StarboardCdmTest, SetServerCertificateRecordsLatencyOfSyncCallback) {
  constexpr base::TimeDelta kTimeToCallback = base::Milliseconds(20);
  constexpr base::TimeDelta kTimeAfterCallback = base::Milliseconds(5);
  fake_api_.set_server_certificate_updatable(true);
  fake_api_.set_on_update_server_certificate(base::BindLambdaForTesting([&]() {
    task_environment_.AdvanceClock(kTimeToCallback);
    fake_api_.RunServerCertificateUpdatedCallback(
        fake_api_.server_certificate_tickets().back(), kSbDrmStatusSuccess);
    task_environment_.AdvanceClock(kTimeAfterCallback);
  }));
  auto cdm = CreateCdm();
  ASSERT_TRUE(cdm->HasValidSbDrm());

  SetServerCertificate(*cdm);
  task_environment_.RunUntilIdle();

  EXPECT_THAT(promise_results_, ElementsAre(std::nullopt));
  histogram_tester_.ExpectUniqueSample(
      kIsDrmServerCertificateUpdatableHistogram, true, 1);
  histogram_tester_.ExpectTotalCount(kSbDrmUpdateServerCertificateHistogram, 1);
  EXPECT_EQ(
      histogram_tester_.GetTotalSum(kSbDrmUpdateServerCertificateHistogram),
      (kTimeToCallback + kTimeAfterCallback).InMicroseconds());
  histogram_tester_.ExpectTotalCount(
      kSbDrmUpdateServerCertificateToCallbackHistogram, 1);
  EXPECT_EQ(histogram_tester_.GetTotalSum(
                kSbDrmUpdateServerCertificateToCallbackHistogram),
            kTimeToCallback.InMicroseconds());
}

TEST_F(StarboardCdmTest, SetServerCertificateLatencyExcludesTaskQueueing) {
  constexpr base::TimeDelta kTimeToCallback = base::Milliseconds(50);
  constexpr base::TimeDelta kTimeQueued = base::Milliseconds(30);
  fake_api_.set_server_certificate_updatable(true);
  auto cdm = CreateCdm();
  ASSERT_TRUE(cdm->HasValidSbDrm());

  SetServerCertificate(*cdm);
  ASSERT_EQ(fake_api_.server_certificate_tickets().size(), 1u);
  histogram_tester_.ExpectTotalCount(kSbDrmUpdateServerCertificateHistogram, 1);
  histogram_tester_.ExpectTotalCount(
      kSbDrmUpdateServerCertificateToCallbackHistogram, 0);

  task_environment_.AdvanceClock(kTimeToCallback);
  fake_api_.RunServerCertificateUpdatedCallback(
      fake_api_.server_certificate_tickets()[0], kSbDrmStatusSuccess);
  task_environment_.AdvanceClock(kTimeQueued);
  task_environment_.RunUntilIdle();

  EXPECT_THAT(promise_results_, ElementsAre(std::nullopt));
  histogram_tester_.ExpectUniqueSample(
      kIsDrmServerCertificateUpdatableHistogram, true, 1);
  histogram_tester_.ExpectTotalCount(kSbDrmUpdateServerCertificateHistogram, 1);
  histogram_tester_.ExpectTotalCount(
      kSbDrmUpdateServerCertificateToCallbackHistogram, 1);
  EXPECT_EQ(histogram_tester_.GetTotalSum(
                kSbDrmUpdateServerCertificateToCallbackHistogram),
            kTimeToCallback.InMicroseconds());
}

TEST_F(StarboardCdmTest, SetServerCertificateRecordsLatencyWhenUpdateFails) {
  constexpr base::TimeDelta kTimeToCallback = base::Milliseconds(50);
  fake_api_.set_server_certificate_updatable(true);
  auto cdm = CreateCdm();
  ASSERT_TRUE(cdm->HasValidSbDrm());

  SetServerCertificate(*cdm);
  ASSERT_EQ(fake_api_.server_certificate_tickets().size(), 1u);
  task_environment_.AdvanceClock(kTimeToCallback);
  fake_api_.RunServerCertificateUpdatedCallback(
      fake_api_.server_certificate_tickets()[0], kSbDrmStatusUnknownError);
  task_environment_.RunUntilIdle();

  EXPECT_THAT(promise_results_,
              ElementsAre(CdmPromise::Exception::INVALID_STATE_ERROR));
  histogram_tester_.ExpectUniqueSample(
      kIsDrmServerCertificateUpdatableHistogram, true, 1);
  histogram_tester_.ExpectTotalCount(kSbDrmUpdateServerCertificateHistogram, 1);
  histogram_tester_.ExpectTotalCount(
      kSbDrmUpdateServerCertificateToCallbackHistogram, 1);
  EXPECT_EQ(histogram_tester_.GetTotalSum(
                kSbDrmUpdateServerCertificateToCallbackHistogram),
            kTimeToCallback.InMicroseconds());
}

TEST_F(StarboardCdmTest, SetServerCertificateDropsCallbackAfterDestruction) {
  fake_api_.set_server_certificate_updatable(true);
  auto cdm = CreateCdm();
  ASSERT_TRUE(cdm->HasValidSbDrm());

  SetServerCertificate(*cdm);
  ASSERT_EQ(fake_api_.server_certificate_tickets().size(), 1u);
  // Posts a task that is still queued when the CDM is destroyed.
  fake_api_.RunServerCertificateUpdatedCallback(
      fake_api_.server_certificate_tickets()[0], kSbDrmStatusSuccess);
  cdm.reset();
  task_environment_.RunUntilIdle();

  EXPECT_THAT(promise_results_,
              ElementsAre(CdmPromise::Exception::INVALID_STATE_ERROR));
  histogram_tester_.ExpectTotalCount(
      kSbDrmUpdateServerCertificateToCallbackHistogram, 0);
}

TEST_F(StarboardCdmTest, SetServerCertificateIgnoresUnexpectedCallbacks) {
  fake_api_.set_server_certificate_updatable(true);
  auto cdm = CreateCdm();
  ASSERT_TRUE(cdm->HasValidSbDrm());

  SetServerCertificate(*cdm);
  ASSERT_EQ(fake_api_.server_certificate_tickets().size(), 1u);
  const int ticket = fake_api_.server_certificate_tickets()[0];
  const int unknown_ticket = ticket + 1;
  fake_api_.RunServerCertificateUpdatedCallback(unknown_ticket,
                                                kSbDrmStatusSuccess);
  task_environment_.RunUntilIdle();
  histogram_tester_.ExpectTotalCount(
      kSbDrmUpdateServerCertificateToCallbackHistogram, 0);

  // Only the first callback for a ticket counts.
  fake_api_.RunServerCertificateUpdatedCallback(ticket, kSbDrmStatusSuccess);
  fake_api_.RunServerCertificateUpdatedCallback(ticket, kSbDrmStatusSuccess);
  task_environment_.RunUntilIdle();
  EXPECT_THAT(promise_results_, ElementsAre(std::nullopt));
  histogram_tester_.ExpectTotalCount(
      kSbDrmUpdateServerCertificateToCallbackHistogram, 1);
}

TEST_F(StarboardCdmTest, SetServerCertificateTimesOverlappingUpdatesByTicket) {
  constexpr base::TimeDelta kStep = base::Milliseconds(10);
  fake_api_.set_server_certificate_updatable(true);
  auto cdm = CreateCdm();
  ASSERT_TRUE(cdm->HasValidSbDrm());

  // The first update starts at 0 and the second at |kStep|.
  SetServerCertificate(*cdm);
  task_environment_.AdvanceClock(kStep);
  SetServerCertificate(*cdm);
  ASSERT_EQ(fake_api_.server_certificate_tickets().size(), 2u);

  // The second finishes first, after |kStep|.
  task_environment_.AdvanceClock(kStep);
  fake_api_.RunServerCertificateUpdatedCallback(
      fake_api_.server_certificate_tickets()[1], kSbDrmStatusSuccess);
  task_environment_.RunUntilIdle();
  EXPECT_EQ(histogram_tester_.GetTotalSum(
                kSbDrmUpdateServerCertificateToCallbackHistogram),
            kStep.InMicroseconds());

  // The first finishes after 3 * |kStep|.
  task_environment_.AdvanceClock(kStep);
  fake_api_.RunServerCertificateUpdatedCallback(
      fake_api_.server_certificate_tickets()[0], kSbDrmStatusSuccess);
  task_environment_.RunUntilIdle();

  EXPECT_THAT(promise_results_, ElementsAre(std::nullopt, std::nullopt));
  histogram_tester_.ExpectUniqueSample(
      kIsDrmServerCertificateUpdatableHistogram, true, 2);
  histogram_tester_.ExpectTotalCount(kSbDrmUpdateServerCertificateHistogram, 2);
  histogram_tester_.ExpectTotalCount(
      kSbDrmUpdateServerCertificateToCallbackHistogram, 2);
  EXPECT_EQ(histogram_tester_.GetTotalSum(
                kSbDrmUpdateServerCertificateToCallbackHistogram),
            (4 * kStep).InMicroseconds());
}

}  // namespace
}  // namespace media
