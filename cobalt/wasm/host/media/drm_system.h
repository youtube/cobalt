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

// Wraps an SbDrmSystem as a WasmResource. Starboard callbacks may fire on any
// thread or synchronously inside a Starboard call, so all callbacks copy their
// arguments and post to the instance thread before invoking the guest.
class DrmSystem final : public WasmResource {
 public:
  static constexpr WasmResourceType kType = WasmResourceType::kDrmSystem;

  // Returns the underlying SbDrmSystem for `drm_system_handle`, or
  // kSbDrmSystemInvalid if the handle is invalid.
  static SbDrmSystem GetSbDrmSystem(WasmEnv& env,
                                    CobaltRuntimeHandle drm_system_handle);

  // Creates an SbDrmSystem for `key_system`. If is_valid() is true, register
  // with `env->AddResource()`.
  DrmSystem(
      const WasmEnvPtr& env,
      const std::string& key_system,
      CobaltDrmSessionUpdateRequestCallback update_request_callback,
      CobaltDrmSessionUpdatedCallback session_updated_callback,
      CobaltDrmSessionKeyStatusesChangedCallback key_statuses_changed_callback,
      CobaltDrmServerCertificateUpdatedCallback
          server_certificate_updated_callback,
      CobaltDrmSessionClosedCallback session_closed_callback);
  ~DrmSystem() override;

  bool is_valid() const { return SbDrmSystemIsValid(sb_drm_system_); }

  // Starboard DRM operations. Empty byte spans (except GetMetrics()) are
  // rejected because Starboard requires non-null pointers; ticket-returning
  // methods return COBALT_DRM_TICKET_INVALID on rejection.
  int32_t GenerateSessionUpdateRequest(
      std::string_view init_data_type,
      base::span<const uint8_t> initialization_data);
  int32_t UpdateSession(base::span<const uint8_t> key,
                        base::span<const uint8_t> session_id);
  void CloseSession(base::span<const uint8_t> session_id);
  bool IsServerCertificateUpdatable() const;
  // Also rejected if IsServerCertificateUpdatable() is false.
  int32_t UpdateServerCertificate(base::span<const uint8_t> certificate);
  int32_t GetMetrics(base::span<uint8_t> metrics);

 private:
  // Starboard callbacks (may run on any thread). Copy payload data and post
  // the corresponding Run*() method to `task_runner_`.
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

  // Instance-thread dispatchers. Guest callbacks may destroy `this`, so no
  // member may be touched after Run().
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
  int32_t next_ticket_ = 0;
  SbDrmSystem sb_drm_system_ = kSbDrmSystemInvalid;
  // Initialized before SbDrmCreateSystem() so Starboard threads can safely
  // copy it (WeakPtrFactory::GetWeakPtr() is not thread-safe).
  base::WeakPtr<DrmSystem> weak_this_;
  base::WeakPtrFactory<DrmSystem> weak_factory_{this};
};

}  // namespace cobalt::wasm

#endif  // COBALT_WASM_HOST_MEDIA_DRM_SYSTEM_H_
