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
#include <string>
#include <utility>

#include "media/starboard/starboard_drm_api.h"

namespace media {

// Fake StarboardDrmApi for StarboardCdm unit tests. Hands out distinct dummy
// SbDrmSystem handles, tracks how many are live, and lets tests configure the
// result of CreateSystem() and GetMetrics().
//
// Lifetime and ownership: Owned by the test fixture; must outlive every
// StarboardCdm created with it.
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
  int live_system_count() const { return create_count_ - destroy_count_; }
  int get_metrics_count() const { return get_metrics_count_; }

 private:
  bool create_succeeds_ = true;
  std::optional<std::string> metrics_;
  std::optional<int> reported_size_override_;
  int next_handle_id_ = 1;
  int create_count_ = 0;
  int destroy_count_ = 0;
  int get_metrics_count_ = 0;
};

}  // namespace media

#endif  // MEDIA_STARBOARD_FAKE_STARBOARD_DRM_API_H_
