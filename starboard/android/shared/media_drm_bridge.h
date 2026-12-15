// Copyright 2025 The Cobalt Authors. All Rights Reserved.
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

#ifndef STARBOARD_ANDROID_SHARED_MEDIA_DRM_BRIDGE_H_
#define STARBOARD_ANDROID_SHARED_MEDIA_DRM_BRIDGE_H_

#include <jni.h>
#include <stdint.h>

#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

#include "base/memory/raw_ref.h"
#include "starboard/common/pass_key.h"
#include "starboard/common/span.h"
#include "starboard/drm.h"
#include "third_party/jni_zero/jni_zero.h"

namespace starboard {

// A "status" for MediaDrmBridge operations.
// GENERATED_JAVA_ENUM_PACKAGE: dev.cobalt.media
enum DrmOperationStatus {
  DRM_OPERATION_STATUS_SUCCESS,
  DRM_OPERATION_STATUS_OPERATION_FAILED,
  DRM_OPERATION_STATUS_NOT_PROVISIONED,
};

/**
 * Holds the key ID and its corresponding status for DRM.
 * This struct is used to transfer key status information from Java to C++ via
 * JNI. It is owned by the caller and can be used from any thread.
 */
struct DrmKeyStatusInfo {
  std::vector<uint8_t> key_id;
  SbDrmKeyStatus status;
};

// The MediaDrm operations that DrmSystem depends on. MediaDrmBridge implements
// them on top of Java. Tests replace them through
// DrmSystem::CreateForTesting().
class MediaDrm {
 public:
  struct OperationResult {
    DrmOperationStatus status = DRM_OPERATION_STATUS_SUCCESS;
    std::string error_message;

    bool ok() const { return status == DRM_OPERATION_STATUS_SUCCESS; }
  };

  virtual ~MediaDrm() = default;

  virtual const jni_zero::JavaRef<jobject>& GetMediaCrypto() const = 0;

  virtual OperationResult CreateSession(int ticket,
                                        span<const uint8_t> init_data,
                                        std::string_view mime) const = 0;
  virtual std::string GenerateProvisionRequest() const = 0;
  virtual OperationResult ProvideProvisionResponse(
      span<const uint8_t> response) const = 0;

  virtual OperationResult UpdateSession(int ticket,
                                        span<const uint8_t> key,
                                        std::string_view session_id) const = 0;
  virtual void CloseSession(std::string_view session_id) const = 0;
  virtual std::optional<std::string_view> GetMetrics() = 0;
};

class MediaDrmBridge : public MediaDrm {
 public:
  class Host {
   public:
    virtual void OnSessionUpdate(int ticket,
                                 SbDrmSessionRequestType request_type,
                                 std::string_view session_id,
                                 std::string_view content) = 0;
    virtual void OnProvisioningRequest(std::string_view content) = 0;
    virtual void OnKeyStatusChange(
        std::string_view session_id,
        const std::vector<SbDrmKeyId>& drm_key_ids,
        const std::vector<SbDrmKeyStatus>& drm_key_statuses) = 0;

   protected:
    ~Host() = default;
  };

  static std::unique_ptr<MediaDrmBridge> Create(
      base::raw_ref<MediaDrmBridge::Host> host,
      std::string_view key_system);

  MediaDrmBridge(PassKey<MediaDrmBridge>,
                 base::raw_ref<MediaDrmBridge::Host> host);
  ~MediaDrmBridge() override;

  MediaDrmBridge(const MediaDrmBridge&) = delete;
  MediaDrmBridge& operator=(const MediaDrmBridge&) = delete;

  // MediaDrm implementation.
  const jni_zero::JavaRef<jobject>& GetMediaCrypto() const override {
    return j_media_crypto_;
  }

  OperationResult CreateSession(int ticket,
                                span<const uint8_t> init_data,
                                std::string_view mime) const override;
  std::string GenerateProvisionRequest() const override;
  OperationResult ProvideProvisionResponse(
      span<const uint8_t> response) const override;

  OperationResult UpdateSession(int ticket,
                                span<const uint8_t> key,
                                std::string_view session_id) const override;
  void CloseSession(std::string_view session_id) const override;
  std::optional<std::string_view> GetMetrics() override;

  void OnSessionMessage(JNIEnv* env,
                        jint ticket,
                        const jni_zero::JavaParamRef<jbyteArray>& session_id,
                        jint request_type,
                        const jni_zero::JavaParamRef<jbyteArray>& message);
  void OnKeyStatusChange(JNIEnv* env,
                         const jni_zero::JavaParamRef<jbyteArray>& session_id,
                         const std::vector<DrmKeyStatusInfo>& key_information);

  static bool IsWidevineSupported(JNIEnv* env);
  static bool IsCbcsSupported(JNIEnv* env);

 private:
  bool Initialize(std::string_view key_system);

  const base::raw_ref<MediaDrmBridge::Host> host_;
  std::vector<uint8_t> metrics_;

  // The factory method guarantees that |j_media_drm_bridge_| is non-null.
  // Instances are only returned if initialization succeeds; therefore, this
  // member is guaranteed to be valid for the lifetime of the object.
  jni_zero::ScopedJavaGlobalRef<jobject> j_media_drm_bridge_;

  // |j_media_crypto_| is non-null after initialization.
  jni_zero::ScopedJavaGlobalRef<jobject> j_media_crypto_;
};

std::ostream& operator<<(std::ostream& os, DrmOperationStatus);
std::ostream& operator<<(std::ostream& os,
                         const MediaDrm::OperationResult& result);

}  // namespace starboard

namespace jni_zero {
template <>
starboard::DrmKeyStatusInfo FromJniType<starboard::DrmKeyStatusInfo>(
    JNIEnv* env,
    const JavaRef<jobject>& j_key_status);
}  // namespace jni_zero

#endif  // STARBOARD_ANDROID_SHARED_MEDIA_DRM_BRIDGE_H_
