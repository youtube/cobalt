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

// Generated from drm.widl. The host API of the interface `drm`: its constants
// and types, and the functions that host code implements (imports) and calls
// (exports). Do not edit.
//
// DRM systems for media decryption, following starboard/drm.h.
//
// Callbacks run on the instance's thread after the triggering import returns.
// Imports with an invalid `drm_system` handle or an empty input byte array
// (except `metrics` in get_metrics()) are no-ops and return TICKET_INVALID,
// false, or -1.
//
// To change this file, change the IDL file and run
// cobalt/wasm/tools/regen.py.

#ifndef COBALT_WASM_GEN_HOST_DRM_HOST_H_
#define COBALT_WASM_GEN_HOST_DRM_HOST_H_

#include <stddef.h>
#include <stdint.h>

#include <string_view>

#include "base/containers/span.h"
#include "base/functional/callback.h"
#include "cobalt/wasm/gen/host/runtime_host.h"
#include "cobalt/wasm/host/core/guest.h"
#include "cobalt/wasm/host/core/wasm_env.h"

namespace cobalt::wasm {

// Ticket used for unsolicited DRM callbacks, and returned when an async DRM
// call fails to start (in which case no callback will fire).
inline constexpr int32_t COBALT_DRM_TICKET_INVALID = -2147483648;

// Maximum length in bytes of a key ID or initialization vector.
inline constexpr uint32_t COBALT_DRM_KEY_ID_MAX_SIZE = 16;
inline constexpr uint32_t COBALT_DRM_INITIALIZATION_VECTOR_MAX_SIZE = 16;

// Session request type, matching EME MediaKeyMessageType.
enum CobaltDrmSessionRequestType : uint32_t {
  COBALT_DRM_SESSION_REQUEST_TYPE_LICENSE_REQUEST = 0,
  COBALT_DRM_SESSION_REQUEST_TYPE_LICENSE_RENEWAL = 1,
  COBALT_DRM_SESSION_REQUEST_TYPE_LICENSE_RELEASE = 2,
  COBALT_DRM_SESSION_REQUEST_TYPE_INDIVIDUALIZATION_REQUEST = 3,
};

// True for the values that the enum declares.
inline constexpr bool IsValid(CobaltDrmSessionRequestType value) {
  switch (value) {
    case COBALT_DRM_SESSION_REQUEST_TYPE_LICENSE_REQUEST:
    case COBALT_DRM_SESSION_REQUEST_TYPE_LICENSE_RENEWAL:
    case COBALT_DRM_SESSION_REQUEST_TYPE_LICENSE_RELEASE:
    case COBALT_DRM_SESSION_REQUEST_TYPE_INDIVIDUALIZATION_REQUEST:
      return true;
  }
  return false;
}

// Result of a DRM session operation, matching EME error names.
enum CobaltDrmStatus : uint32_t {
  COBALT_DRM_STATUS_SUCCESS = 0,
  COBALT_DRM_STATUS_TYPE_ERROR = 1,
  COBALT_DRM_STATUS_NOT_SUPPORTED_ERROR = 2,
  COBALT_DRM_STATUS_INVALID_STATE_ERROR = 3,
  COBALT_DRM_STATUS_QUOTA_EXCEEDED_ERROR = 4,
  // Unspecified error.
  COBALT_DRM_STATUS_UNKNOWN_ERROR = 5,
};

// True for the values that the enum declares.
inline constexpr bool IsValid(CobaltDrmStatus value) {
  switch (value) {
    case COBALT_DRM_STATUS_SUCCESS:
    case COBALT_DRM_STATUS_TYPE_ERROR:
    case COBALT_DRM_STATUS_NOT_SUPPORTED_ERROR:
    case COBALT_DRM_STATUS_INVALID_STATE_ERROR:
    case COBALT_DRM_STATUS_QUOTA_EXCEEDED_ERROR:
    case COBALT_DRM_STATUS_UNKNOWN_ERROR:
      return true;
  }
  return false;
}

// Media key status, matching EME MediaKeyStatus.
enum CobaltDrmKeyStatus : uint32_t {
  COBALT_DRM_KEY_STATUS_USABLE = 0,
  COBALT_DRM_KEY_STATUS_EXPIRED = 1,
  COBALT_DRM_KEY_STATUS_RELEASED = 2,
  COBALT_DRM_KEY_STATUS_RESTRICTED = 3,
  COBALT_DRM_KEY_STATUS_DOWNSCALED = 4,
  COBALT_DRM_KEY_STATUS_PENDING = 5,
  COBALT_DRM_KEY_STATUS_ERROR = 6,
};

// True for the values that the enum declares.
inline constexpr bool IsValid(CobaltDrmKeyStatus value) {
  switch (value) {
    case COBALT_DRM_KEY_STATUS_USABLE:
    case COBALT_DRM_KEY_STATUS_EXPIRED:
    case COBALT_DRM_KEY_STATUS_RELEASED:
    case COBALT_DRM_KEY_STATUS_RESTRICTED:
    case COBALT_DRM_KEY_STATUS_DOWNSCALED:
    case COBALT_DRM_KEY_STATUS_PENDING:
    case COBALT_DRM_KEY_STATUS_ERROR:
      return true;
  }
  return false;
}

// Clear and encrypted byte counts for a single subsample (clear bytes precede
// encrypted bytes). All subsamples in a sample share encryption parameters.
struct CobaltDrmSubSampleMapping {
  // Number of unencrypted leading bytes.
  int32_t clear_byte_count;
  // Number of encrypted bytes.
  int32_t encrypted_byte_count;
};
static_assert(sizeof(CobaltDrmSubSampleMapping) == 8 &&
              alignof(CobaltDrmSubSampleMapping) == 4);
static_assert(offsetof(CobaltDrmSubSampleMapping, clear_byte_count) == 0);
static_assert(offsetof(CobaltDrmSubSampleMapping, encrypted_byte_count) == 4);

// Key ID and its current status within a session.
struct CobaltDrmKeyInfo {
  base::span<const uint8_t> key_id;
  CobaltDrmKeyStatus status;
};

namespace guest {

// `CobaltDrmKeyInfo` as it is in the guest's memory and in a payload.
struct CobaltDrmKeyInfo {
  guest::span<const uint8_t> key_id;
  CobaltDrmKeyStatus status;
};
static_assert(sizeof(CobaltDrmKeyInfo) == 12 && alignof(CobaltDrmKeyInfo) == 4);
static_assert(offsetof(CobaltDrmKeyInfo, key_id) == 0);
static_assert(offsetof(CobaltDrmKeyInfo, status) == 8);

}  // namespace guest

// Sample encryption scheme per ISO/IEC 23001-7.
enum CobaltDrmEncryptionScheme : uint32_t {
  COBALT_DRM_ENCRYPTION_SCHEME_AES_CTR = 0,
  COBALT_DRM_ENCRYPTION_SCHEME_AES_CBC = 1,
};

// True for the values that the enum declares.
inline constexpr bool IsValid(CobaltDrmEncryptionScheme value) {
  switch (value) {
    case COBALT_DRM_ENCRYPTION_SCHEME_AES_CTR:
    case COBALT_DRM_ENCRYPTION_SCHEME_AES_CBC:
      return true;
  }
  return false;
}

// Sample encryption pattern per ISO/IEC 23001-7.
struct CobaltDrmEncryptionPattern {
  uint32_t crypt_byte_block;
  uint32_t skip_byte_block;
};
static_assert(sizeof(CobaltDrmEncryptionPattern) == 8 &&
              alignof(CobaltDrmEncryptionPattern) == 4);
static_assert(offsetof(CobaltDrmEncryptionPattern, crypt_byte_block) == 0);
static_assert(offsetof(CobaltDrmEncryptionPattern, skip_byte_block) == 4);

// Decryption parameters for a single media sample.
struct CobaltDrmSampleInfo {
  CobaltDrmEncryptionScheme encryption_scheme;
  CobaltDrmEncryptionPattern encryption_pattern;
  // Non-empty, at most INITIALIZATION_VECTOR_MAX_SIZE bytes. Shorter IVs
  // (e.g., 8 bytes) are zero-padded to that size.
  base::span<const uint8_t> initialization_vector;
  // Non-empty key ID used to decrypt this sample.
  base::span<const uint8_t> key_id;
  // Non-empty list of subsamples covering all bytes of the sample.
  base::span<const CobaltDrmSubSampleMapping> subsample_mapping;
};

namespace guest {

// `CobaltDrmSampleInfo` as it is in the guest's memory and in a payload.
struct CobaltDrmSampleInfo {
  CobaltDrmEncryptionScheme encryption_scheme;
  CobaltDrmEncryptionPattern encryption_pattern;
  guest::span<const uint8_t> initialization_vector;
  guest::span<const uint8_t> key_id;
  guest::span<const CobaltDrmSubSampleMapping> subsample_mapping;
};
static_assert(sizeof(CobaltDrmSampleInfo) == 36 &&
              alignof(CobaltDrmSampleInfo) == 4);
static_assert(offsetof(CobaltDrmSampleInfo, encryption_scheme) == 0);
static_assert(offsetof(CobaltDrmSampleInfo, encryption_pattern) == 4);
static_assert(offsetof(CobaltDrmSampleInfo, initialization_vector) == 12);
static_assert(offsetof(CobaltDrmSampleInfo, key_id) == 20);
static_assert(offsetof(CobaltDrmSampleInfo, subsample_mapping) == 28);

}  // namespace guest

// Delivers a session update request generated by the DRM system.
// `ticket` matches generate_session_update_request(), or is TICKET_INVALID
// for unsolicited requests (in which case `session_id` is non-empty).
// `error_message` provides details on failure (may be empty). `content` is
// the request payload for the license server; `url` is the optional target.
// typedef void SessionUpdateRequestCallback(Handle drm_system, int32_t ticket,
//                                           Status status,
//                                           SessionRequestType request_type,
//                                           string error_message,
//                                           ARRAY(uint8_t) session_id,
//                                           ARRAY(uint8_t) content,
//                                           string url);
using CobaltDrmSessionUpdateRequestCallback =
    base::RepeatingCallback<void(CobaltRuntimeHandle drm_system,
                                 int32_t ticket,
                                 CobaltDrmStatus status,
                                 CobaltDrmSessionRequestType request_type,
                                 std::string_view error_message,
                                 base::span<const uint8_t> session_id,
                                 base::span<const uint8_t> content,
                                 std::string_view url)>;

// Reports completion of update_session() for `ticket`. On SUCCESS, the
// session's keys are ready for decryption. `error_message` may be empty.
// typedef void SessionUpdatedCallback(Handle drm_system, int32_t ticket,
//                                     Status status, string error_message,
//                                     ARRAY(uint8_t) session_id);
using CobaltDrmSessionUpdatedCallback =
    base::RepeatingCallback<void(CobaltRuntimeHandle drm_system,
                                 int32_t ticket,
                                 CobaltDrmStatus status,
                                 std::string_view error_message,
                                 base::span<const uint8_t> session_id)>;

// Reports updated key statuses for `session_id`. `keys` contains the full set
// of active keys; any previously known key omitted here has been removed.
// typedef void SessionKeyStatusesChangedCallback(Handle drm_system,
//                                                ARRAY(uint8_t) session_id,
//                                                ARRAY(KeyInfo) keys);
using CobaltDrmSessionKeyStatusesChangedCallback =
    base::RepeatingCallback<void(CobaltRuntimeHandle drm_system,
                                 base::span<const uint8_t> session_id,
                                 base::span<const CobaltDrmKeyInfo> keys)>;

// Reports completion of update_server_certificate() for `ticket`.
// typedef void ServerCertificateUpdatedCallback(Handle drm_system,
//                                               int32_t ticket, Status status,
//                                               string error_message);
using CobaltDrmServerCertificateUpdatedCallback =
    base::RepeatingCallback<void(CobaltRuntimeHandle drm_system,
                                 int32_t ticket,
                                 CobaltDrmStatus status,
                                 std::string_view error_message)>;

// Notifies that the DRM system has closed `session_id`.
// typedef void SessionClosedCallback(Handle drm_system,
//                                    ARRAY(uint8_t) session_id);
using CobaltDrmSessionClosedCallback =
    base::RepeatingCallback<void(CobaltRuntimeHandle drm_system,
                                 base::span<const uint8_t> session_id)>;

// Imports: the host implements these.

// Creates a DRM system for `key_system` (exact lowercase platform name, e.g.,
// "com.example.somesystem"). Returns 0 if unsupported. The provided callbacks
// remain active for the lifetime of the DRM system.
// MODULE_IMPORT Handle create_system(
//     string key_system, SessionUpdateRequestCallback update_request_callback,
//     SessionUpdatedCallback session_updated_callback,
//     SessionKeyStatusesChangedCallback key_statuses_changed_callback,
//     ServerCertificateUpdatedCallback server_certificate_updated_callback,
//     SessionClosedCallback session_closed_callback);
CobaltRuntimeHandle cobalt_drm_create_system(
    const WasmEnvPtr& env,
    std::string_view key_system,
    CobaltDrmSessionUpdateRequestCallback update_request_callback,
    CobaltDrmSessionUpdatedCallback session_updated_callback,
    CobaltDrmSessionKeyStatusesChangedCallback key_statuses_changed_callback,
    CobaltDrmServerCertificateUpdatedCallback
        server_certificate_updated_callback,
    CobaltDrmSessionClosedCallback session_closed_callback);

// Requests a session update message for `initialization_data` of type
// `init_data_type` (case-sensitive, e.g., "cenc"). Returns a ticket unique
// among pending calls on this DRM system, echoed to
// SessionUpdateRequestCallback.
// MODULE_IMPORT int32_t generate_session_update_request(
//     Handle drm_system, string init_data_type,
//     ARRAY(uint8_t) initialization_data);
int32_t cobalt_drm_generate_session_update_request(
    const WasmEnvPtr& env,
    CobaltRuntimeHandle drm_system,
    std::string_view init_data_type,
    base::span<const uint8_t> initialization_data);

// Supplies license server response `key` for `session_id`. Returns a ticket
// echoed to SessionUpdatedCallback.
// MODULE_IMPORT int32_t update_session(Handle drm_system, ARRAY(uint8_t) key,
//                                      ARRAY(uint8_t) session_id);
int32_t cobalt_drm_update_session(const WasmEnvPtr& env,
                                  CobaltRuntimeHandle drm_system,
                                  base::span<const uint8_t> key,
                                  base::span<const uint8_t> session_id);

// Closes `session_id` and releases its resources.
// MODULE_IMPORT void close_session(Handle drm_system,
//                                  ARRAY(uint8_t) session_id);
void cobalt_drm_close_session(const WasmEnvPtr& env,
                              CobaltRuntimeHandle drm_system,
                              base::span<const uint8_t> session_id);

// Returns whether update_server_certificate() is supported (constant for the
// lifetime of the DRM system).
// MODULE_IMPORT bool is_server_certificate_updatable(Handle drm_system);
bool cobalt_drm_is_server_certificate_updatable(const WasmEnvPtr& env,
                                                CobaltRuntimeHandle drm_system);

// Installs the license server `certificate`. Returns a ticket echoed to
// ServerCertificateUpdatedCallback, or TICKET_INVALID if unsupported.
// MODULE_IMPORT int32_t update_server_certificate(Handle drm_system,
//                                                 ARRAY(uint8_t) certificate);
int32_t cobalt_drm_update_server_certificate(
    const WasmEnvPtr& env,
    CobaltRuntimeHandle drm_system,
    base::span<const uint8_t> certificate);

// Writes unpadded URL-safe base64 DRM metrics (no line breaks) into `metrics`.
// Returns the required byte length (0 if none, -1 if unavailable). Writes
// nothing if `metrics` is too small; call with an empty buffer to query the
// size, then retry with a buffer of at least that size (retrying again if
// metrics grew in between).
// MODULE_IMPORT int32_t get_metrics(Handle drm_system,
//                                   ARRAY(uint8_t)* metrics);
int32_t cobalt_drm_get_metrics(const WasmEnvPtr& env,
                               CobaltRuntimeHandle drm_system,
                               base::span<uint8_t> metrics);

// Destroys `drm_system` and its keys; no further callbacks will run. Destroy
// any players or decoders using it first: destroying a DRM system that a player
// still uses is a fault.
// MODULE_IMPORT void destroy_system(Handle drm_system);
void cobalt_drm_destroy_system(const WasmEnvPtr& env,
                               CobaltRuntimeHandle drm_system);

}  // namespace cobalt::wasm

#endif  // COBALT_WASM_GEN_HOST_DRM_HOST_H_
