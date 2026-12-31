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

#include "media/starboard/fake_starboard_drm_api.h"

#include <cstdint>

#include "base/check.h"
#include "base/check_op.h"

namespace media {

FakeStarboardDrmApi::FakeStarboardDrmApi() = default;
FakeStarboardDrmApi::~FakeStarboardDrmApi() {
  CHECK(live_systems_.empty());
}

SbDrmSystem FakeStarboardDrmApi::CreateSystem(
    const char* key_system,
    void* context,
    SbDrmSessionUpdateRequestFunc update_request_callback,
    SbDrmSessionUpdatedFunc session_updated_callback,
    SbDrmSessionKeyStatusesChangedFunc key_statuses_changed_callback,
    SbDrmServerCertificateUpdatedFunc server_certificate_updated_callback,
    SbDrmSessionClosedFunc session_closed_callback) {
  if (!create_succeeds_) {
    return kSbDrmSystemInvalid;
  }
  ++create_count_;
  context_ = context;
  update_request_callback_ = update_request_callback;
  server_certificate_updated_callback_ = server_certificate_updated_callback;
  SbDrmSystem drm_system =
      reinterpret_cast<SbDrmSystem>(static_cast<uintptr_t>(next_handle_id_++));
  live_systems_.insert(drm_system);
  last_created_drm_system_ = drm_system;
  return drm_system;
}

void FakeStarboardDrmApi::GenerateSessionUpdateRequest(
    SbDrmSystem drm_system,
    int ticket,
    const char* type,
    const void* initialization_data,
    int initialization_data_size) {
  CheckLive(drm_system);
  ++generate_session_update_request_count_;
  pending_request_ = PendingRequest{.drm_system = drm_system, .ticket = ticket};
  if (on_generate_session_update_request_) {
    on_generate_session_update_request_.Run();
  }
}

void FakeStarboardDrmApi::UpdateSession(SbDrmSystem drm_system,
                                        int ticket,
                                        const void* key,
                                        int key_size,
                                        const void* session_id,
                                        int session_id_size) {
  CheckLive(drm_system);
  ++update_session_count_;
  if (on_update_session_) {
    on_update_session_.Run();
  }
}

void FakeStarboardDrmApi::CloseSession(SbDrmSystem drm_system,
                                       const void* session_id,
                                       int session_id_size) {
  CheckLive(drm_system);
  ++close_session_count_;
  if (on_close_session_) {
    on_close_session_.Run();
  }
}

bool FakeStarboardDrmApi::IsServerCertificateUpdatable(SbDrmSystem drm_system) {
  CheckLive(drm_system);
  return server_certificate_updatable_;
}

void FakeStarboardDrmApi::UpdateServerCertificate(SbDrmSystem drm_system,
                                                  int ticket,
                                                  const void* certificate,
                                                  int certificate_size) {
  CheckLive(drm_system);
  server_certificate_tickets_.push_back(ticket);
  if (on_update_server_certificate_) {
    on_update_server_certificate_.Run();
  }
}

const void* FakeStarboardDrmApi::GetMetrics(SbDrmSystem drm_system, int* size) {
  CheckLive(drm_system);
  ++get_metrics_count_;
  if (!metrics_.has_value()) {
    *size = reported_size_override_.value_or(0);
    return nullptr;
  }
  *size = reported_size_override_.value_or(static_cast<int>(metrics_->size()));
  return metrics_->data();
}

void FakeStarboardDrmApi::DestroySystem(SbDrmSystem drm_system) {
  // Fails for a DRM system this object did not create, or already destroyed.
  CHECK_EQ(live_systems_.erase(drm_system), 1u);
  ++destroy_count_;
}

void FakeStarboardDrmApi::RunSessionUpdateRequestCallback(
    std::string_view session_id) {
  CHECK(pending_request_);
  const PendingRequest request = *pending_request_;
  CheckLive(request.drm_system);
  CHECK_EQ(request.drm_system, last_created_drm_system_);
  pending_request_.reset();
  update_request_callback_(
      request.drm_system, context_, request.ticket, kSbDrmStatusSuccess,
      kSbDrmSessionRequestTypeLicenseRequest,
      /*error_message=*/nullptr, session_id.data(),
      static_cast<int>(session_id.size()), /*content=*/nullptr,
      /*content_size=*/0, /*url=*/nullptr);
}

void FakeStarboardDrmApi::RunServerCertificateUpdatedCallback(
    int ticket,
    SbDrmStatus status) {
  CheckLive(last_created_drm_system_);
  // Tickets are only unique within a DRM system.
  CHECK_EQ(live_systems_.size(), 1u);
  server_certificate_updated_callback_(last_created_drm_system_, context_,
                                       ticket, status,
                                       /*error_message=*/nullptr);
}

void FakeStarboardDrmApi::CheckLive(SbDrmSystem drm_system) const {
  CHECK(live_systems_.contains(drm_system));
}

}  // namespace media
