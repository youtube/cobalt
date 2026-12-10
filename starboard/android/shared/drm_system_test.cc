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

#include "starboard/android/shared/drm_system.h"

#include <stdint.h>

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "base/memory/raw_ptr.h"
#include "starboard/android/shared/media_drm_bridge.h"
#include "starboard/common/span.h"
#include "starboard/drm.h"
#include "testing/gmock/include/gmock/gmock.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "third_party/jni_zero/jni_zero.h"

namespace starboard {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;
using ::testing::StartsWith;

constexpr char kKeySystem[] = "com.widevine.alpha";
constexpr char kMimeType[] = "cenc";
constexpr uint8_t kInitData[] = {1, 2, 3, 4};
constexpr uint8_t kResponse[] = {5, 6, 7, 8};
constexpr char kMediaDrmSessionId[] = "media_drm_session_id";
constexpr char kLicenseRequest[] = "license_request";
constexpr char kProvisionRequest[] = "provision_request";
constexpr int kTicket = 1;

// Stands in for MediaDrm, so that the tests need neither Java nor a
// provisioned device. It only records calls and returns canned results. Java
// reports a created session from inside CreateSession(); the tests report it
// themselves after the call returns, through the MediaDrmBridge::Host methods
// of DrmSystem.
class FakeMediaDrm : public MediaDrm {
 public:
  // The calls made so far. Owned by the test, as DrmSystem owns the fake.
  struct Calls {
    std::vector<int> create_session_tickets;
    int provision_responses = 0;
    std::vector<std::string> closed_session_ids;
  };

  FakeMediaDrm(Calls* calls, const DrmOperationStatus* create_session_status)
      : calls_(calls), create_session_status_(create_session_status) {}

  const jni_zero::JavaRef<jobject>& GetMediaCrypto() const override {
    return j_media_crypto_;
  }

  OperationResult CreateSession(int ticket,
                                span<const uint8_t> init_data,
                                std::string_view mime) const override {
    calls_->create_session_tickets.push_back(ticket);
    return {*create_session_status_};
  }

  std::string GenerateProvisionRequest() const override {
    return kProvisionRequest;
  }

  OperationResult ProvideProvisionResponse(
      span<const uint8_t> response) const override {
    ++calls_->provision_responses;
    return {};
  }

  OperationResult UpdateSession(int ticket,
                                span<const uint8_t> key,
                                std::string_view session_id) const override {
    return {};
  }

  void CloseSession(std::string_view session_id) const override {
    calls_->closed_session_ids.emplace_back(session_id);
  }

  std::optional<std::string_view> GetMetrics() override { return std::nullopt; }

 private:
  const raw_ptr<Calls> calls_;
  const raw_ptr<const DrmOperationStatus> create_session_status_;
  const jni_zero::ScopedJavaGlobalRef<jobject> j_media_crypto_;
};

class DrmSystemTest : public ::testing::Test {
 protected:
  struct UpdateRequest {
    int ticket;
    SbDrmSessionRequestType type;
    std::string session_id;
    std::string content;
  };

  DrmSystemTest()
      : drm_system_(DrmSystem::CreateForTesting(
            kKeySystem,
            this,
            {OnUpdateRequest, OnSessionUpdated, OnKeyStatusesChanged,
             OnSessionClosed},
            std::make_unique<FakeMediaDrm>(&media_drm_calls_,
                                           &create_session_status_))) {}

  // Requests a session on a device that is not provisioned, and returns the ID
  // of the provisioning session that DrmSystem answers with.
  std::string RequestSessionWhenNotProvisioned() {
    create_session_status_ = DRM_OPERATION_STATUS_NOT_PROVISIONED;
    drm_system_->GenerateSessionUpdateRequest(kTicket, kMimeType, kInitData);

    EXPECT_EQ(update_requests_.size(), 1u);
    if (update_requests_.empty()) {
      return "";
    }
    EXPECT_EQ(update_requests_.back().ticket, kTicket);
    EXPECT_EQ(update_requests_.back().type,
              kSbDrmSessionRequestTypeIndividualizationRequest);
    EXPECT_EQ(update_requests_.back().content, kProvisionRequest);
    return update_requests_.back().session_id;
  }

  // Reports the session that MediaDrm created for the last CreateSession()
  // call, which Java does from inside that call.
  void ReportSessionCreated() {
    ASSERT_FALSE(media_drm_calls_.create_session_tickets.empty());
    drm_system_->OnSessionUpdate(media_drm_calls_.create_session_tickets.back(),
                                 kSbDrmSessionRequestTypeLicenseRequest,
                                 kMediaDrmSessionId, kLicenseRequest);
  }

  FakeMediaDrm::Calls media_drm_calls_;
  DrmOperationStatus create_session_status_ = DRM_OPERATION_STATUS_SUCCESS;

  std::vector<UpdateRequest> update_requests_;
  std::vector<std::string> closed_session_ids_;

  // Declared last, so that it is destroyed before what the fake points to.
  const std::unique_ptr<DrmSystem> drm_system_;

 private:
  static void OnUpdateRequest(SbDrmSystem drm_system,
                              void* context,
                              int ticket,
                              SbDrmStatus status,
                              SbDrmSessionRequestType type,
                              const char* error_message,
                              const void* session_id,
                              int session_id_size,
                              const void* content,
                              int content_size,
                              const char* url) {
    EXPECT_EQ(status, kSbDrmStatusSuccess);
    static_cast<DrmSystemTest*>(context)->update_requests_.push_back(
        {ticket, type,
         std::string(static_cast<const char*>(session_id), session_id_size),
         std::string(static_cast<const char*>(content), content_size)});
  }

  static void OnSessionUpdated(SbDrmSystem drm_system,
                               void* context,
                               int ticket,
                               SbDrmStatus status,
                               const char* error_message,
                               const void* session_id,
                               int session_id_size) {
    EXPECT_EQ(status, kSbDrmStatusSuccess);
  }

  static void OnKeyStatusesChanged(SbDrmSystem drm_system,
                                   void* context,
                                   const void* session_id,
                                   int session_id_size,
                                   int number_of_keys,
                                   const SbDrmKeyId* key_ids,
                                   const SbDrmKeyStatus* key_statuses) {}

  static void OnSessionClosed(SbDrmSystem drm_system,
                              void* context,
                              const void* session_id,
                              int session_id_size) {
    static_cast<DrmSystemTest*>(context)->closed_session_ids_.emplace_back(
        static_cast<const char*>(session_id), session_id_size);
  }
};

TEST_F(DrmSystemTest, CloseSessionClosesMediaDrmSession) {
  drm_system_->GenerateSessionUpdateRequest(kTicket, kMimeType, kInitData);
  ASSERT_NO_FATAL_FAILURE(ReportSessionCreated());
  ASSERT_EQ(update_requests_.size(), 1u);
  ASSERT_EQ(update_requests_[0].session_id, kMediaDrmSessionId);

  drm_system_->CloseSession(kMediaDrmSessionId);

  EXPECT_THAT(media_drm_calls_.closed_session_ids,
              ElementsAre(kMediaDrmSessionId));
  EXPECT_THAT(closed_session_ids_, ElementsAre(kMediaDrmSessionId));
}

// A provisioning session has no session in MediaDrm, but DrmSystem gave its ID
// to the client, so closing it has to be reported like any other session.
TEST_F(DrmSystemTest, CloseSessionReportsProvisioningSessionAsClosed) {
  const std::string session_id = RequestSessionWhenNotProvisioned();
  ASSERT_THAT(session_id, StartsWith("cobalt.sid."));

  drm_system_->CloseSession(session_id);

  EXPECT_THAT(media_drm_calls_.closed_session_ids, IsEmpty());
  EXPECT_THAT(closed_session_ids_, ElementsAre(session_id));
}

// Once the device is provisioned, the provisioning session stands for the
// session that MediaDrm creates for the deferred request.
TEST_F(DrmSystemTest, CloseSessionClosesMediaDrmSessionAfterProvisioning) {
  const std::string session_id = RequestSessionWhenNotProvisioned();
  ASSERT_THAT(session_id, StartsWith("cobalt.sid."));

  create_session_status_ = DRM_OPERATION_STATUS_SUCCESS;
  drm_system_->UpdateSession(kTicket + 1, kResponse, session_id);
  ASSERT_EQ(media_drm_calls_.provision_responses, 1);
  // The deferred request is generated again, without its ticket: the
  // provisioning request already answered it.
  ASSERT_THAT(media_drm_calls_.create_session_tickets,
              ElementsAre(kTicket, kSbDrmTicketInvalid));
  ASSERT_NO_FATAL_FAILURE(ReportSessionCreated());
  ASSERT_EQ(update_requests_.size(), 2u);
  ASSERT_EQ(update_requests_[1].type, kSbDrmSessionRequestTypeLicenseRequest);
  ASSERT_EQ(update_requests_[1].session_id, session_id);

  drm_system_->CloseSession(session_id);

  EXPECT_THAT(media_drm_calls_.closed_session_ids,
              ElementsAre(kMediaDrmSessionId));
  EXPECT_THAT(closed_session_ids_, ElementsAre(session_id));
}

TEST_F(DrmSystemTest, CloseSessionIgnoresEmptySessionId) {
  drm_system_->CloseSession("");

  EXPECT_THAT(media_drm_calls_.closed_session_ids, IsEmpty());
  EXPECT_THAT(closed_session_ids_, IsEmpty());
}

}  // namespace
}  // namespace starboard
