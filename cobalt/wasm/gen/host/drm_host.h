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
// DRM systems: what the app needs to decrypt media, for the player and the
// decoder interfaces. It follows starboard/drm.h.
//
// A DRM system is named by a handle, which create_system() gives. Its
// callbacks run on the instance's thread, after the import that caused them
// has returned.
//
// An import does nothing if its `drm_system` is not the handle of a DRM
// system, or if an array of bytes that it gives to the DRM system is empty.
// Its result is then TICKET_INVALID, false, or -1. The buffer of
// get_metrics() is not such an array: it can be empty.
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

// The ticket of a callback that the DRM system itself started, and not a call
// of the app. It is also the result of an import that gives a ticket, if the
// call was not made: no callback answers it then.
inline constexpr int32_t COBALT_DRM_TICKET_INVALID = -2147483648;

// The most bytes that a key id or an initialization vector has.
inline constexpr uint32_t COBALT_DRM_KEY_ID_MAX_SIZE = 16;
inline constexpr uint32_t COBALT_DRM_INITIALIZATION_VECTOR_MAX_SIZE = 16;

// The type of a session request. The values are those of MediaKeyMessageType
// of Encrypted Media Extensions.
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

// How an operation on a session ended. The errors are the error names of
// Encrypted Media Extensions.
enum CobaltDrmStatus : uint32_t {
  COBALT_DRM_STATUS_SUCCESS = 0,
  COBALT_DRM_STATUS_TYPE_ERROR = 1,
  COBALT_DRM_STATUS_NOT_SUPPORTED_ERROR = 2,
  COBALT_DRM_STATUS_INVALID_STATE_ERROR = 3,
  COBALT_DRM_STATUS_QUOTA_EXCEEDED_ERROR = 4,
  // An error that is none of the others.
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

// The status of a media key. The values are those of MediaKeyStatus of
// Encrypted Media Extensions.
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

// The clear and the encrypted bytes of one subsample. In a sample, the clear
// bytes of a subsample come before its encrypted bytes. All subsamples of a
// sample use the same encryption parameters.
struct CobaltDrmSubSampleMapping {
  // The number of clear bytes, which are not encrypted.
  int32_t clear_byte_count;
  // The number of encrypted bytes.
  int32_t encrypted_byte_count;
};
static_assert(sizeof(CobaltDrmSubSampleMapping) == 8 &&
              alignof(CobaltDrmSubSampleMapping) == 4);
static_assert(offsetof(CobaltDrmSubSampleMapping, clear_byte_count) == 0);
static_assert(offsetof(CobaltDrmSubSampleMapping, encrypted_byte_count) == 4);

// A key of a session, and its status.
struct CobaltDrmKeyInfo {
  base::span<const uint8_t> key_id;
  CobaltDrmKeyStatus status;
};

namespace guest {

// `CobaltDrmKeyInfo` as it is in the guest's memory and in a payload.
struct CobaltDrmKeyInfo {
  span<const uint8_t> key_id;
  CobaltDrmKeyStatus status;
};
static_assert(sizeof(CobaltDrmKeyInfo) == 12 && alignof(CobaltDrmKeyInfo) == 4);
static_assert(offsetof(CobaltDrmKeyInfo, key_id) == 0);
static_assert(offsetof(CobaltDrmKeyInfo, status) == 8);

}  // namespace guest

// The encryption scheme of a sample, as ISO/IEC 23001 part 7 defines it.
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

// The encryption pattern of a sample, as ISO/IEC 23001 part 7 defines it.
struct CobaltDrmEncryptionPattern {
  // Each is at most 2147483647.
  uint32_t crypt_byte_block;
  uint32_t skip_byte_block;
};
static_assert(sizeof(CobaltDrmEncryptionPattern) == 8 &&
              alignof(CobaltDrmEncryptionPattern) == 4);
static_assert(offsetof(CobaltDrmEncryptionPattern, crypt_byte_block) == 0);
static_assert(offsetof(CobaltDrmEncryptionPattern, skip_byte_block) == 4);

// What the player needs to know to decrypt one sample.
struct CobaltDrmSampleInfo {
  CobaltDrmEncryptionScheme encryption_scheme;
  CobaltDrmEncryptionPattern encryption_pattern;
  // At most INITIALIZATION_VECTOR_MAX_SIZE bytes, and not empty. A shorter
  // one, as of 8 bytes, is filled with zeros to that size.
  base::span<const uint8_t> initialization_vector;
  // The key that decrypts the sample. It is not empty.
  base::span<const uint8_t> key_id;
  // The subsamples of the sample: at least one. Together they are all the
  // bytes of the sample.
  base::span<const CobaltDrmSubSampleMapping> subsample_mapping;
};

namespace guest {

// `CobaltDrmSampleInfo` as it is in the guest's memory and in a payload.
struct CobaltDrmSampleInfo {
  CobaltDrmEncryptionScheme encryption_scheme;
  CobaltDrmEncryptionPattern encryption_pattern;
  span<const uint8_t> initialization_vector;
  span<const uint8_t> key_id;
  span<const CobaltDrmSubSampleMapping> subsample_mapping;
};
static_assert(sizeof(CobaltDrmSampleInfo) == 36 &&
              alignof(CobaltDrmSampleInfo) == 4);
static_assert(offsetof(CobaltDrmSampleInfo, encryption_scheme) == 0);
static_assert(offsetof(CobaltDrmSampleInfo, encryption_pattern) == 4);
static_assert(offsetof(CobaltDrmSampleInfo, initialization_vector) == 12);
static_assert(offsetof(CobaltDrmSampleInfo, key_id) == 20);
static_assert(offsetof(CobaltDrmSampleInfo, subsample_mapping) == 28);

}  // namespace guest

// Gives a session update request that the DRM system has made.
// `ticket` is that of the call of generate_session_update_request() that
// asked for it, or TICKET_INVALID if the DRM system made the request by
// itself. `error_message` says more if `status` is not SUCCESS: it can be
// empty. `session_id` is not empty if `ticket` is TICKET_INVALID. `content`
// is the request, to be sent to the license server, and `url` is where to
// send it, if the DRM system knows: it can be empty.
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

// Says how update_session() ended: with SUCCESS, the samples that the keys of
// the session decrypt can be decoded. `ticket` is that of the call.
// `error_message` says more if `status` is not SUCCESS: it can be empty.
// typedef void SessionUpdatedCallback(Handle drm_system, int32_t ticket,
//                                     Status status, string error_message,
//                                     ARRAY(uint8_t) session_id);
using CobaltDrmSessionUpdatedCallback =
    base::RepeatingCallback<void(CobaltRuntimeHandle drm_system,
                                 int32_t ticket,
                                 CobaltDrmStatus status,
                                 std::string_view error_message,
                                 base::span<const uint8_t> session_id)>;

// Says that the status of one or more keys of a session has changed. `keys`
// has every key of the session, with its status. A key that is not in it is
// gone.
// typedef void SessionKeyStatusesChangedCallback(Handle drm_system,
//                                                ARRAY(uint8_t) session_id,
//                                                ARRAY(KeyInfo) keys);
using CobaltDrmSessionKeyStatusesChangedCallback =
    base::RepeatingCallback<void(CobaltRuntimeHandle drm_system,
                                 base::span<const uint8_t> session_id,
                                 base::span<const CobaltDrmKeyInfo> keys)>;

// Says how update_server_certificate() ended. `ticket` is that of the call.
// typedef void ServerCertificateUpdatedCallback(Handle drm_system,
//                                               int32_t ticket, Status status,
//                                               string error_message);
using CobaltDrmServerCertificateUpdatedCallback =
    base::RepeatingCallback<void(CobaltRuntimeHandle drm_system,
                                 int32_t ticket,
                                 CobaltDrmStatus status,
                                 std::string_view error_message)>;

// Says that the DRM system has closed a session.
// typedef void SessionClosedCallback(Handle drm_system,
//                                    ARRAY(uint8_t) session_id);
using CobaltDrmSessionClosedCallback =
    base::RepeatingCallback<void(CobaltRuntimeHandle drm_system,
                                 base::span<const uint8_t> session_id)>;

// Imports: the host implements these.

// Makes a DRM system, for a player or a decoder. `key_system` is such as
// "com.example.somesystem", in lower-case letters: it has to be a key system
// of the platform, exactly. The result is 0 if the platform does not have it.
// The callbacks are those of the DRM system for as long as it exists.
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

// Asks the DRM system for a session update request, for the initialization
// data of a media stream. `init_data_type` is the type of that data, such as
// "cenc": upper-case and lower-case letters are different in it. The result
// is the ticket of the call: the answer comes with the
// SessionUpdateRequestCallback, with that ticket. No two calls of a DRM
// system whose answers are still to come have the same ticket.
// MODULE_IMPORT int32_t generate_session_update_request(
//     Handle drm_system, string init_data_type,
//     ARRAY(uint8_t) initialization_data);
int32_t cobalt_drm_generate_session_update_request(
    const WasmEnvPtr& env,
    CobaltRuntimeHandle drm_system,
    std::string_view init_data_type,
    base::span<const uint8_t> initialization_data);

// Gives the DRM system the answer of the license server, `key`, for the
// session `session_id`. The result is the ticket of the call: the answer
// comes with the SessionUpdatedCallback, with that ticket.
// MODULE_IMPORT int32_t update_session(Handle drm_system, ARRAY(uint8_t) key,
//                                      ARRAY(uint8_t) session_id);
int32_t cobalt_drm_update_session(const WasmEnvPtr& env,
                                  CobaltRuntimeHandle drm_system,
                                  base::span<const uint8_t> key,
                                  base::span<const uint8_t> session_id);

// Closes a session: the DRM system frees what it has for it.
// MODULE_IMPORT void close_session(Handle drm_system,
//                                  ARRAY(uint8_t) session_id);
void cobalt_drm_close_session(const WasmEnvPtr& env,
                              CobaltRuntimeHandle drm_system,
                              base::span<const uint8_t> session_id);

// Says whether update_server_certificate() can be used with the DRM system.
// The answer is the same for as long as the DRM system exists.
// MODULE_IMPORT bool is_server_certificate_updatable(Handle drm_system);
bool cobalt_drm_is_server_certificate_updatable(const WasmEnvPtr& env,
                                                CobaltRuntimeHandle drm_system);

// Gives the DRM system the certificate of the license server. The result is
// the ticket of the call: the answer comes with the
// ServerCertificateUpdatedCallback, with that ticket. If
// is_server_certificate_updatable() is false, it does nothing, and the result
// is TICKET_INVALID.
// MODULE_IMPORT int32_t update_server_certificate(Handle drm_system,
//                                                 ARRAY(uint8_t) certificate);
int32_t cobalt_drm_update_server_certificate(
    const WasmEnvPtr& env,
    CobaltRuntimeHandle drm_system,
    base::span<const uint8_t> certificate);

// Writes the metrics of the DRM system to `metrics`: bytes in URL-safe
// base64, with no padding and no line breaks. The result is the size of the
// metrics in bytes: 0 if there are none, or -1 if the DRM system has no
// metrics or can't get them. If the result is larger than `metrics`, nothing
// is written. So the app calls it twice: with an empty buffer, for the size,
// and then with a buffer of that size. The metrics can have grown between
// the two calls: the app then calls once more.
// MODULE_IMPORT int32_t get_metrics(Handle drm_system,
//                                   ARRAY(uint8_t)* metrics);
int32_t cobalt_drm_get_metrics(const WasmEnvPtr& env,
                               CobaltRuntimeHandle drm_system,
                               base::span<uint8_t> metrics);

// Destroys a DRM system, with its keys: its callbacks do not run any more.
// Destroy the players and the decoders that use it first.
// MODULE_IMPORT void destroy_system(Handle drm_system);
void cobalt_drm_destroy_system(const WasmEnvPtr& env,
                               CobaltRuntimeHandle drm_system);

}  // namespace cobalt::wasm

#endif  // COBALT_WASM_GEN_HOST_DRM_HOST_H_
