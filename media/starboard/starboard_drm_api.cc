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

#include "media/starboard/starboard_drm_api.h"

#include "base/no_destructor.h"

namespace media {

namespace {

// Forwards every call to Starboard.
//
// Lifetime and ownership: Only created by GetDefaultStarboardDrmApi(), which
// keeps a single instance in a base::NoDestructor, so it is never destroyed.
//
// Threading model: It has no state, so it can be called from any thread.
class DefaultStarboardDrmApi final : public StarboardDrmApi {
 public:
  SbDrmSystem CreateSystem(
      const char* key_system,
      void* context,
      SbDrmSessionUpdateRequestFunc update_request_callback,
      SbDrmSessionUpdatedFunc session_updated_callback,
      SbDrmSessionKeyStatusesChangedFunc key_statuses_changed_callback,
      SbDrmServerCertificateUpdatedFunc server_certificate_updated_callback,
      SbDrmSessionClosedFunc session_closed_callback) override {
    return SbDrmCreateSystem(
        key_system, context, update_request_callback, session_updated_callback,
        key_statuses_changed_callback, server_certificate_updated_callback,
        session_closed_callback);
  }

  void GenerateSessionUpdateRequest(SbDrmSystem drm_system,
                                    int ticket,
                                    const char* type,
                                    const void* initialization_data,
                                    int initialization_data_size) override {
    SbDrmGenerateSessionUpdateRequest(drm_system, ticket, type,
                                      initialization_data,
                                      initialization_data_size);
  }

  void UpdateSession(SbDrmSystem drm_system,
                     int ticket,
                     const void* key,
                     int key_size,
                     const void* session_id,
                     int session_id_size) override {
    SbDrmUpdateSession(drm_system, ticket, key, key_size, session_id,
                       session_id_size);
  }

  void CloseSession(SbDrmSystem drm_system,
                    const void* session_id,
                    int session_id_size) override {
    SbDrmCloseSession(drm_system, session_id, session_id_size);
  }

  bool IsServerCertificateUpdatable(SbDrmSystem drm_system) override {
    return SbDrmIsServerCertificateUpdatable(drm_system);
  }

  void UpdateServerCertificate(SbDrmSystem drm_system,
                               int ticket,
                               const void* certificate,
                               int certificate_size) override {
    SbDrmUpdateServerCertificate(drm_system, ticket, certificate,
                                 certificate_size);
  }

  const void* GetMetrics(SbDrmSystem drm_system, int* size) override {
    return SbDrmGetMetrics(drm_system, size);
  }

  void DestroySystem(SbDrmSystem drm_system) override {
    SbDrmDestroySystem(drm_system);
  }
};

}  // namespace

StarboardDrmApi* GetDefaultStarboardDrmApi() {
  static base::NoDestructor<DefaultStarboardDrmApi> default_api;
  return default_api.get();
}

}  // namespace media
