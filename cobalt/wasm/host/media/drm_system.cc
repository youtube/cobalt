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

#include "cobalt/wasm/host/media/drm_system.h"

#include <stddef.h>
#include <string.h>

#include <algorithm>
#include <limits>
#include <utility>

#include "base/functional/bind.h"
#include "base/location.h"
#include "base/logging.h"
#include "cobalt/wasm/host/common/starboard_conversions.h"

namespace cobalt::wasm {

namespace {

// Gives the ticket of a call that has an answer, which is `next_ticket`, and
// sets `next_ticket` to the one after it: 0 after the last one, and so never
// COBALT_DRM_TICKET_INVALID.
int32_t NextTicket(int32_t& next_ticket) {
  const int32_t ticket = next_ticket;
  next_ticket = ticket == std::numeric_limits<int32_t>::max() ? 0 : ticket + 1;
  return ticket;
}

}  // namespace

// static
SbDrmSystem DrmSystem::GetSbDrmSystem(WasmEnv& env,
                                      CobaltRuntimeHandle drm_system_handle) {
  auto* drm_system =
      static_cast<DrmSystem*>(env.GetResource(drm_system_handle, kType));
  return drm_system ? drm_system->sb_drm_system_ : kSbDrmSystemInvalid;
}

DrmSystem::DrmSystem(
    const WasmEnvPtr& env,
    const std::string& key_system,
    CobaltDrmSessionUpdateRequestCallback update_request_callback,
    CobaltDrmSessionUpdatedCallback session_updated_callback,
    CobaltDrmSessionKeyStatusesChangedCallback key_statuses_changed_callback,
    CobaltDrmServerCertificateUpdatedCallback
        server_certificate_updated_callback,
    CobaltDrmSessionClosedCallback session_closed_callback)
    : WasmResource(kType),
      task_runner_(env->task_runner()),
      update_request_callback_(std::move(update_request_callback)),
      session_updated_callback_(std::move(session_updated_callback)),
      key_statuses_changed_callback_(std::move(key_statuses_changed_callback)),
      server_certificate_updated_callback_(
          std::move(server_certificate_updated_callback)),
      session_closed_callback_(std::move(session_closed_callback)) {
  weak_this_ = weak_factory_.GetWeakPtr();
  // Last: Starboard can call back before this returns.
  sb_drm_system_ = SbDrmCreateSystem(
      key_system.c_str(), this, &DrmSystem::OnSbSessionUpdateRequest,
      &DrmSystem::OnSbSessionUpdated, &DrmSystem::OnSbSessionKeyStatusesChanged,
      &DrmSystem::OnSbServerCertificateUpdated, &DrmSystem::OnSbSessionClosed);
}

DrmSystem::~DrmSystem() {
  if (is_valid()) {
    // No callback of Starboard runs after this. The tasks that they have
    // posted do nothing: `weak_factory_` is destroyed next.
    SbDrmDestroySystem(sb_drm_system_);
  }
}

// The functions below call Starboard for the imports of the guest.
//
// Starboard can answer a call before the call returns, on this thread, or
// later on another thread. Both are handled in the same way: the callback of
// Starboard, one of the OnSb functions, does not run the guest's callback. It
// posts it to the instance's thread, where it runs from a task of its own,
// after the import has returned.
//
// Starboard takes the size of an array as an int. The memory of a guest is
// smaller than 2 GiB (R14.1 of cobalt/wasm/cobalt_wasm_idl_spec.md), so the
// size of an array of the guest is an int.

int32_t DrmSystem::GenerateSessionUpdateRequest(
    std::string_view init_data_type,
    base::span<const uint8_t> initialization_data) {
  if (initialization_data.empty()) {
    LOG(ERROR) << "drm: generate_session_update_request() with no "
                  "initialization data.";
    return COBALT_DRM_TICKET_INVALID;
  }
  const std::string c_init_data_type = ToCString(init_data_type);
  const int32_t ticket = NextTicket(next_ticket_);
  // The answer is posted to the instance's thread: OnSbSessionUpdateRequest().
  SbDrmGenerateSessionUpdateRequest(
      sb_drm_system_, ticket, c_init_data_type.c_str(),
      initialization_data.data(), static_cast<int>(initialization_data.size()));
  return ticket;
}

int32_t DrmSystem::UpdateSession(base::span<const uint8_t> key,
                                 base::span<const uint8_t> session_id) {
  if (key.empty() || session_id.empty()) {
    LOG(ERROR) << "drm: update_session() with an empty key or session id.";
    return COBALT_DRM_TICKET_INVALID;
  }
  const int32_t ticket = NextTicket(next_ticket_);
  // The answer is posted to the instance's thread: OnSbSessionUpdated().
  SbDrmUpdateSession(sb_drm_system_, ticket, key.data(),
                     static_cast<int>(key.size()), session_id.data(),
                     static_cast<int>(session_id.size()));
  return ticket;
}

void DrmSystem::CloseSession(base::span<const uint8_t> session_id) {
  if (session_id.empty()) {
    LOG(ERROR) << "drm: close_session() with an empty session id.";
    return;
  }
  SbDrmCloseSession(sb_drm_system_, session_id.data(),
                    static_cast<int>(session_id.size()));
}

bool DrmSystem::IsServerCertificateUpdatable() const {
  return SbDrmIsServerCertificateUpdatable(sb_drm_system_);
}

int32_t DrmSystem::UpdateServerCertificate(
    base::span<const uint8_t> certificate) {
  if (!IsServerCertificateUpdatable()) {
    LOG(ERROR) << "drm: update_server_certificate() on a DRM system that "
                  "takes no server certificate.";
    return COBALT_DRM_TICKET_INVALID;
  }
  if (certificate.empty()) {
    LOG(ERROR) << "drm: update_server_certificate() with an empty "
                  "certificate.";
    return COBALT_DRM_TICKET_INVALID;
  }
  const int32_t ticket = NextTicket(next_ticket_);
  // The answer is posted to the instance's thread:
  // OnSbServerCertificateUpdated().
  SbDrmUpdateServerCertificate(sb_drm_system_, ticket, certificate.data(),
                               static_cast<int>(certificate.size()));
  return ticket;
}

int32_t DrmSystem::GetMetrics(base::span<uint8_t> metrics) {
  int size = 0;
  const void* data = SbDrmGetMetrics(sb_drm_system_, &size);
  if (!data || size < 0) {
    return -1;  // The DRM system has no metrics, or can't get them.
  }
  // Written only if all of it fits: the guest then asks again, with a
  // buffer of the size that this gives.
  if (size > 0 && static_cast<size_t>(size) <= metrics.size()) {
    memcpy(metrics.data(), data, static_cast<size_t>(size));
  }
  return size;
}

// static
void DrmSystem::OnSbSessionUpdateRequest(SbDrmSystem sb_drm_system,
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
  DrmSystem* self = static_cast<DrmSystem*>(context);
  self->task_runner_->PostTask(
      FROM_HERE,
      base::BindOnce(&DrmSystem::RunSessionUpdateRequest, self->weak_this_,
                     ticket, static_cast<CobaltDrmStatus>(status),
                     static_cast<CobaltDrmSessionRequestType>(type),
                     FromSbString(error_message),
                     FromSbBytes(session_id, session_id_size),
                     FromSbBytes(content, content_size), FromSbString(url)));
}

// static
void DrmSystem::OnSbSessionUpdated(SbDrmSystem sb_drm_system,
                                   void* context,
                                   int ticket,
                                   SbDrmStatus status,
                                   const char* error_message,
                                   const void* session_id,
                                   int session_id_size) {
  DrmSystem* self = static_cast<DrmSystem*>(context);
  self->task_runner_->PostTask(
      FROM_HERE, base::BindOnce(&DrmSystem::RunSessionUpdated, self->weak_this_,
                                ticket, static_cast<CobaltDrmStatus>(status),
                                FromSbString(error_message),
                                FromSbBytes(session_id, session_id_size)));
}

// static
void DrmSystem::OnSbSessionKeyStatusesChanged(
    SbDrmSystem sb_drm_system,
    void* context,
    const void* session_id,
    int session_id_size,
    int number_of_keys,
    const SbDrmKeyId* key_ids,
    const SbDrmKeyStatus* key_statuses) {
  DrmSystem* self = static_cast<DrmSystem*>(context);
  std::vector<SbDrmKeyId> key_ids_copy;
  std::vector<CobaltDrmKeyStatus> key_statuses_copy;
  if (key_ids && key_statuses) {
    // Starboard gives `number_of_keys` elements at each of the two.
    for (int i = 0; i < number_of_keys; ++i) {
      key_ids_copy.push_back(key_ids[i]);
      key_statuses_copy.push_back(
          static_cast<CobaltDrmKeyStatus>(key_statuses[i]));
    }
  }
  self->task_runner_->PostTask(
      FROM_HERE,
      base::BindOnce(&DrmSystem::RunSessionKeyStatusesChanged, self->weak_this_,
                     FromSbBytes(session_id, session_id_size),
                     std::move(key_ids_copy), std::move(key_statuses_copy)));
}

// static
void DrmSystem::OnSbServerCertificateUpdated(SbDrmSystem sb_drm_system,
                                             void* context,
                                             int ticket,
                                             SbDrmStatus status,
                                             const char* error_message) {
  DrmSystem* self = static_cast<DrmSystem*>(context);
  self->task_runner_->PostTask(
      FROM_HERE,
      base::BindOnce(&DrmSystem::RunServerCertificateUpdated, self->weak_this_,
                     ticket, static_cast<CobaltDrmStatus>(status),
                     FromSbString(error_message)));
}

// static
void DrmSystem::OnSbSessionClosed(SbDrmSystem sb_drm_system,
                                  void* context,
                                  const void* session_id,
                                  int session_id_size) {
  DrmSystem* self = static_cast<DrmSystem*>(context);
  self->task_runner_->PostTask(
      FROM_HERE, base::BindOnce(&DrmSystem::RunSessionClosed, self->weak_this_,
                                FromSbBytes(session_id, session_id_size)));
}

// In each Run function, the guest can destroy the DRM system in the callback,
// and with it the callback that is running: Run() keeps what it needs of the
// callback by itself. Nothing of `this` is used after it.

void DrmSystem::RunSessionUpdateRequest(
    int32_t ticket,
    CobaltDrmStatus status,
    CobaltDrmSessionRequestType request_type,
    const std::string& error_message,
    const std::vector<uint8_t>& session_id,
    const std::vector<uint8_t>& content,
    const std::string& url) {
  update_request_callback_.Run(handle(), ticket, status, request_type,
                               error_message, session_id, content, url);
}

void DrmSystem::RunSessionUpdated(int32_t ticket,
                                  CobaltDrmStatus status,
                                  const std::string& error_message,
                                  const std::vector<uint8_t>& session_id) {
  session_updated_callback_.Run(handle(), ticket, status, error_message,
                                session_id);
}

void DrmSystem::RunSessionKeyStatusesChanged(
    const std::vector<uint8_t>& session_id,
    const std::vector<SbDrmKeyId>& key_ids,
    const std::vector<CobaltDrmKeyStatus>& key_statuses) {
  // The key ids of `keys` are in `key_ids`, which the task owns.
  std::vector<CobaltDrmKeyInfo> keys;
  keys.reserve(key_ids.size());
  for (size_t i = 0; i < key_ids.size(); ++i) {
    const base::span<const uint8_t> identifier(key_ids[i].identifier);
    const size_t identifier_size = static_cast<size_t>(std::clamp(
        key_ids[i].identifier_size, 0, static_cast<int>(identifier.size())));
    keys.push_back({identifier.first(identifier_size), key_statuses[i]});
  }
  key_statuses_changed_callback_.Run(handle(), session_id, keys);
}

void DrmSystem::RunServerCertificateUpdated(int32_t ticket,
                                            CobaltDrmStatus status,
                                            const std::string& error_message) {
  server_certificate_updated_callback_.Run(handle(), ticket, status,
                                           error_message);
}

void DrmSystem::RunSessionClosed(const std::vector<uint8_t>& session_id) {
  session_closed_callback_.Run(handle(), session_id);
}

}  // namespace cobalt::wasm
