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

#ifndef MEDIA_STARBOARD_STARBOARD_DRM_API_H_
#define MEDIA_STARBOARD_STARBOARD_DRM_API_H_

#include "media/base/media_export.h"
#include "starboard/drm.h"

namespace media {

// The Starboard DRM calls made by StarboardCdm that need a running Starboard
// DRM implementation. They are behind an interface so that unit tests, where
// there is none, can replace them.
//
// Lifetime and ownership: StarboardCdm is given an implementation when it is
// constructed and does not own it, so an implementation must outlive every
// StarboardCdm it is given. GetDefaultStarboardDrmApi() returns one that
// forwards to Starboard and is never destroyed; a test can pass its own.
//
// Threading model: StarboardCdm calls these methods on its CDM sequence (and
// DestroySystem() in its destructor), so implementations must be callable from
// whichever sequence owns or destroys StarboardCdm.
class MEDIA_EXPORT StarboardDrmApi {
 public:
  virtual ~StarboardDrmApi() = default;

  // See SbDrmCreateSystem().
  virtual SbDrmSystem CreateSystem(
      const char* key_system,
      void* context,
      SbDrmSessionUpdateRequestFunc update_request_callback,
      SbDrmSessionUpdatedFunc session_updated_callback,
      SbDrmSessionKeyStatusesChangedFunc key_statuses_changed_callback,
      SbDrmServerCertificateUpdatedFunc server_certificate_updated_callback,
      SbDrmSessionClosedFunc session_closed_callback) = 0;

  // See SbDrmGenerateSessionUpdateRequest().
  virtual void GenerateSessionUpdateRequest(SbDrmSystem drm_system,
                                            int ticket,
                                            const char* type,
                                            const void* initialization_data,
                                            int initialization_data_size) = 0;

  // See SbDrmUpdateSession().
  virtual void UpdateSession(SbDrmSystem drm_system,
                             int ticket,
                             const void* key,
                             int key_size,
                             const void* session_id,
                             int session_id_size) = 0;

  // See SbDrmCloseSession().
  virtual void CloseSession(SbDrmSystem drm_system,
                            const void* session_id,
                            int session_id_size) = 0;

  // See SbDrmIsServerCertificateUpdatable().
  virtual bool IsServerCertificateUpdatable(SbDrmSystem drm_system) = 0;

  // See SbDrmUpdateServerCertificate().
  virtual void UpdateServerCertificate(SbDrmSystem drm_system,
                                       int ticket,
                                       const void* certificate,
                                       int certificate_size) = 0;

  // See SbDrmGetMetrics().
  virtual const void* GetMetrics(SbDrmSystem drm_system, int* size) = 0;

  // See SbDrmDestroySystem().
  virtual void DestroySystem(SbDrmSystem drm_system) = 0;
};

// Returns the implementation that forwards every call to Starboard. It has no
// state, so a single instance is shared by every caller; it is created on first
// use and never destroyed. Can be called on any thread.
MEDIA_EXPORT StarboardDrmApi* GetDefaultStarboardDrmApi();

}  // namespace media

#endif  // MEDIA_STARBOARD_STARBOARD_DRM_API_H_
