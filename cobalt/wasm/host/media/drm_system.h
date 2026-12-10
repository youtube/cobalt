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

#ifndef COBALT_WASM_HOST_MEDIA_DRM_SYSTEM_H_
#define COBALT_WASM_HOST_MEDIA_DRM_SYSTEM_H_

#include <stdint.h>

#include <string>
#include <string_view>
#include <vector>

#include "base/containers/span.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "base/task/single_thread_task_runner.h"
#include "cobalt/wasm/gen/host/drm_host.h"
#include "cobalt/wasm/gen/host/runtime_host.h"
#include "cobalt/wasm/host/core/wasm_env.h"
#include "cobalt/wasm/host/core/wasm_resource.h"
#include "starboard/drm.h"

namespace cobalt::wasm {

// A DRM system of drm.widl: an SbDrmSystem, and the callbacks of the guest
// for it. The env of the instance owns it, as a resource: create_system()
// gives it to the env, and destroy_system() removes it.
//
// Starboard calls back on any thread, also inside the call that asked. Each
// callback is copied and posted to the instance's thread, where it runs the
// guest's callback: after the import that caused it has returned.
class DrmSystem final : public WasmResource {
 public:
  static constexpr WasmResourceType kType = WasmResourceType::kDrmSystem;

  // The SbDrmSystem of the DRM system with `drm_system_handle`, for a player
  // that uses it. kSbDrmSystemInvalid if it is not the handle of a DRM system:
  // the guest can give any number.
  static SbDrmSystem GetSbDrmSystem(WasmEnv& env,
                                    CobaltRuntimeHandle drm_system_handle);

  // Asks Starboard for a DRM system of `key_system`. The callbacks run from
  // tasks on the instance's thread. `env` is not null. If is_valid() is
  // true, the caller gives the object to that env at once, with
  // AddResource().
  DrmSystem(
      const WasmEnvPtr& env,
      const std::string& key_system,
      CobaltDrmSessionUpdateRequestCallback update_request_callback,
      CobaltDrmSessionUpdatedCallback session_updated_callback,
      CobaltDrmSessionKeyStatusesChangedCallback key_statuses_changed_callback,
      CobaltDrmServerCertificateUpdatedCallback
          server_certificate_updated_callback,
      CobaltDrmSessionClosedCallback session_closed_callback);
  // Destroys the SbDrmSystem, which waits for the callbacks of Starboard
  // that are running.
  ~DrmSystem() override;

  // Whether the platform has the key system.
  bool is_valid() const { return SbDrmSystemIsValid(sb_drm_system_); }

  // The imports of drm.widl, one for one. Each checks what the guest gave,
  // and calls Starboard. If an array of bytes for Starboard is empty, the
  // call is not made: Starboard takes pointers that are not null. The three
  // that have an answer give the ticket of the call, or
  // COBALT_DRM_TICKET_INVALID if the call is not made. The buffer of
  // GetMetrics() can be empty.
  int32_t GenerateSessionUpdateRequest(
      std::string_view init_data_type,
      base::span<const uint8_t> initialization_data);
  int32_t UpdateSession(base::span<const uint8_t> key,
                        base::span<const uint8_t> session_id);
  void CloseSession(base::span<const uint8_t> session_id);
  bool IsServerCertificateUpdatable() const;
  // The call is not made either if IsServerCertificateUpdatable() is false.
  int32_t UpdateServerCertificate(base::span<const uint8_t> certificate);
  int32_t GetMetrics(base::span<uint8_t> metrics);

 private:
  // The callbacks of Starboard, on any thread. `context` is the DrmSystem.
  // Each copies its data, which is gone when it returns, and posts the Run
  // function of the same name.
  static void OnSbSessionUpdateRequest(SbDrmSystem sb_drm_system,
                                       void* context,
                                       int ticket,
                                       SbDrmStatus status,
                                       SbDrmSessionRequestType type,
                                       const char* error_message,
                                       const void* session_id,
                                       int session_id_size,
                                       const void* content,
                                       int content_size,
                                       const char* url);
  static void OnSbSessionUpdated(SbDrmSystem sb_drm_system,
                                 void* context,
                                 int ticket,
                                 SbDrmStatus status,
                                 const char* error_message,
                                 const void* session_id,
                                 int session_id_size);
  static void OnSbSessionKeyStatusesChanged(SbDrmSystem sb_drm_system,
                                            void* context,
                                            const void* session_id,
                                            int session_id_size,
                                            int number_of_keys,
                                            const SbDrmKeyId* key_ids,
                                            const SbDrmKeyStatus* key_statuses);
  static void OnSbServerCertificateUpdated(SbDrmSystem sb_drm_system,
                                           void* context,
                                           int ticket,
                                           SbDrmStatus status,
                                           const char* error_message);
  static void OnSbSessionClosed(SbDrmSystem sb_drm_system,
                                void* context,
                                const void* session_id,
                                int session_id_size);

  // On the instance's thread, from a task: each runs a callback of the
  // guest. The guest can destroy the DRM system in it, so nothing of `this`
  // is used after the callback has run.
  void RunSessionUpdateRequest(int32_t ticket,
                               CobaltDrmStatus status,
                               CobaltDrmSessionRequestType request_type,
                               const std::string& error_message,
                               const std::vector<uint8_t>& session_id,
                               const std::vector<uint8_t>& content,
                               const std::string& url);
  void RunSessionUpdated(int32_t ticket,
                         CobaltDrmStatus status,
                         const std::string& error_message,
                         const std::vector<uint8_t>& session_id);
  // `key_ids` and `key_statuses` have one element for each key.
  void RunSessionKeyStatusesChanged(
      const std::vector<uint8_t>& session_id,
      const std::vector<SbDrmKeyId>& key_ids,
      const std::vector<CobaltDrmKeyStatus>& key_statuses);
  void RunServerCertificateUpdated(int32_t ticket,
                                   CobaltDrmStatus status,
                                   const std::string& error_message);
  void RunSessionClosed(const std::vector<uint8_t>& session_id);

  const scoped_refptr<base::SingleThreadTaskRunner> task_runner_;
  const CobaltDrmSessionUpdateRequestCallback update_request_callback_;
  const CobaltDrmSessionUpdatedCallback session_updated_callback_;
  const CobaltDrmSessionKeyStatusesChangedCallback
      key_statuses_changed_callback_;
  const CobaltDrmServerCertificateUpdatedCallback
      server_certificate_updated_callback_;
  const CobaltDrmSessionClosedCallback session_closed_callback_;
  // The ticket of the next call that has an answer.
  int32_t next_ticket_ = 0;
  SbDrmSystem sb_drm_system_ = kSbDrmSystemInvalid;
  // Set before the SbDrmSystem is made, and the same from then on: a
  // callback of Starboard copies it on its own thread. A weak pointer may be
  // copied on any thread. The factory may not be asked for one there.
  base::WeakPtr<DrmSystem> weak_this_;
  base::WeakPtrFactory<DrmSystem> weak_factory_{this};
};

}  // namespace cobalt::wasm

#endif  // COBALT_WASM_HOST_MEDIA_DRM_SYSTEM_H_
