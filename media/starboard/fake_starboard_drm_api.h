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

#ifndef MEDIA_STARBOARD_FAKE_STARBOARD_DRM_API_H_
#define MEDIA_STARBOARD_FAKE_STARBOARD_DRM_API_H_

#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/functional/callback.h"
#include "media/starboard/starboard_drm_api.h"

namespace media {

// Fake StarboardDrmApi for StarboardCdm unit tests. Hands out distinct dummy
// SbDrmSystem handles that are not backed by a Starboard DRM system, lets tests
// configure the result of CreateSystem(), IsServerCertificateUpdatable() and
// GetMetrics(), and only invokes a DRM callback when a test asks it to (see
// RunSessionUpdateRequestCallback() and RunServerCertificateUpdatedCallback()).
// It tracks which handles are live and CHECKs that every call is given one, so
// that a double, unknown or use-after-destroy call fails the test.
//
// Lifetime and ownership: Owned by the test fixture; must outlive every
// StarboardCdm created with it. Every DRM system it creates must be passed to
// DestroySystem() before it is destroyed.
//
// Threading model: Not thread-safe; intended for single-threaded unit tests.
class FakeStarboardDrmApi final : public StarboardDrmApi {
 public:
  FakeStarboardDrmApi();
  ~FakeStarboardDrmApi() override;

  FakeStarboardDrmApi(const FakeStarboardDrmApi&) = delete;
  FakeStarboardDrmApi& operator=(const FakeStarboardDrmApi&) = delete;

  // StarboardDrmApi implementation:
  SbDrmSystem CreateSystem(
      const char* key_system,
      void* context,
      SbDrmSessionUpdateRequestFunc update_request_callback,
      SbDrmSessionUpdatedFunc session_updated_callback,
      SbDrmSessionKeyStatusesChangedFunc key_statuses_changed_callback,
      SbDrmServerCertificateUpdatedFunc server_certificate_updated_callback,
      SbDrmSessionClosedFunc session_closed_callback) override;
  void GenerateSessionUpdateRequest(SbDrmSystem drm_system,
                                    int ticket,
                                    const char* type,
                                    const void* initialization_data,
                                    int initialization_data_size) override;
  void UpdateSession(SbDrmSystem drm_system,
                     int ticket,
                     const void* key,
                     int key_size,
                     const void* session_id,
                     int session_id_size) override;
  void CloseSession(SbDrmSystem drm_system,
                    const void* session_id,
                    int session_id_size) override;
  bool IsServerCertificateUpdatable(SbDrmSystem drm_system) override;
  void UpdateServerCertificate(SbDrmSystem drm_system,
                               int ticket,
                               const void* certificate,
                               int certificate_size) override;
  const void* GetMetrics(SbDrmSystem drm_system, int* size) override;
  void DestroySystem(SbDrmSystem drm_system) override;

  void set_create_succeeds(bool succeeds) { create_succeeds_ = succeeds; }

  // Sets a closure to run inside every GenerateSessionUpdateRequest() call.
  void set_on_generate_session_update_request(base::RepeatingClosure closure) {
    on_generate_session_update_request_ = std::move(closure);
  }

  // Sets a closure to run inside every UpdateSession() call.
  void set_on_update_session(base::RepeatingClosure closure) {
    on_update_session_ = std::move(closure);
  }

  // Sets a closure to run inside every CloseSession() call.
  void set_on_close_session(base::RepeatingClosure closure) {
    on_close_session_ = std::move(closure);
  }

  void set_server_certificate_updatable(bool updatable) {
    server_certificate_updatable_ = updatable;
  }

  // Sets a closure to run inside every UpdateServerCertificate() call.
  void set_on_update_server_certificate(base::RepeatingClosure closure) {
    on_update_server_certificate_ = std::move(closure);
  }

  // Configures GetMetrics() to return |metrics| (or nullptr if std::nullopt).
  // When |reported_size_override| is set, writes that value to |*size| instead
  // of |metrics->size()| (for testing invalid/oversized sizes).
  void set_metrics(std::optional<std::string> metrics,
                   std::optional<int> reported_size_override = std::nullopt) {
    metrics_ = std::move(metrics);
    reported_size_override_ = reported_size_override;
    // Keep the returned buffer at least as large as the reported size, so a
    // caller that reads |*size| bytes never reads past the end.
    if (metrics_ && reported_size_override_ &&
        *reported_size_override_ > static_cast<int>(metrics_->size())) {
      metrics_->resize(*reported_size_override_, '\0');
    }
  }

  int create_count() const { return create_count_; }
  int destroy_count() const { return destroy_count_; }
  // The number of DRM systems created and not destroyed yet.
  int live_system_count() const {
    return static_cast<int>(live_systems_.size());
  }
  int get_metrics_count() const { return get_metrics_count_; }
  int generate_session_update_request_count() const {
    return generate_session_update_request_count_;
  }
  int update_session_count() const { return update_session_count_; }
  int close_session_count() const { return close_session_count_; }
  // The ticket of every UpdateServerCertificate() call, in call order.
  const std::vector<int>& server_certificate_tickets() const {
    return server_certificate_tickets_;
  }

  // Answers and consumes the pending GenerateSessionUpdateRequest() call by
  // invoking its callback with a successful license request for |session_id|.
  // The request must belong to the most recently created DRM system.
  void RunSessionUpdateRequestCallback(std::string_view session_id);

  // Invokes the server certificate updated callback of the most recently
  // created DRM system, which must be the only live one, with |ticket| and
  // |status|.
  void RunServerCertificateUpdatedCallback(int ticket, SbDrmStatus status);

 private:
  // CHECKs that |drm_system| was created by this object and not destroyed yet.
  void CheckLive(SbDrmSystem drm_system) const;

  bool create_succeeds_ = true;
  base::RepeatingClosure on_generate_session_update_request_;
  base::RepeatingClosure on_update_session_;
  base::RepeatingClosure on_close_session_;
  bool server_certificate_updatable_ = false;
  base::RepeatingClosure on_update_server_certificate_;
  std::vector<int> server_certificate_tickets_;
  std::optional<std::string> metrics_;
  std::optional<int> reported_size_override_;
  int next_handle_id_ = 1;
  int create_count_ = 0;
  int destroy_count_ = 0;
  int get_metrics_count_ = 0;
  int generate_session_update_request_count_ = 0;
  int update_session_count_ = 0;
  int close_session_count_ = 0;
  // The DRM system, context, update request callback and server certificate
  // updated callback of the most recent successful CreateSystem() call.
  SbDrmSystem last_created_drm_system_ = kSbDrmSystemInvalid;
  void* context_ = nullptr;
  SbDrmSessionUpdateRequestFunc update_request_callback_ = nullptr;
  SbDrmServerCertificateUpdatedFunc server_certificate_updated_callback_ =
      nullptr;
  struct PendingRequest {
    SbDrmSystem drm_system;
    int ticket;
  };
  std::optional<PendingRequest> pending_request_;
  std::set<SbDrmSystem> live_systems_;
};

}  // namespace media

#endif  // MEDIA_STARBOARD_FAKE_STARBOARD_DRM_API_H_
