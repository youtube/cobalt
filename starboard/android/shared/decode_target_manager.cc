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

#include "starboard/android/shared/decode_target_manager.h"

#include <jni.h>

#include <cstdlib>

#include "build/build_config.h"
#include "build/buildflag.h"
#include "starboard/android/shared/media_codec_video_decoder_helpers.h"
#include "starboard/common/check_op.h"
#include "starboard/common/log.h"
#include "starboard/common/ref_counted.h"

namespace starboard {
namespace {

using jni_zero::AttachCurrentThread;

}  // namespace

DecodeTargetManager::DecodeTargetManager(
    SbDecodeTargetGraphicsContextProvider* graphics_context_provider)
    : graphics_context_provider_(graphics_context_provider),
      surface_texture_bridge_(std::make_unique<VideoSurfaceTextureBridge>(
          static_cast<VideoSurfaceTextureBridge::Host*>(this))) {}

DecodeTargetManager::~DecodeTargetManager() {
  SB_DCHECK(!decode_target_);
}

Result<jni_zero::ScopedJavaLocalRef<jobject>>
DecodeTargetManager::AcquireOutputSurface(bool reuse_existing) {
  JNIEnv* env = AttachCurrentThread();
  // A decode target kept from a failed attempt only exists with codec
  // creation retries enabled.
  if (reuse_existing) {
    std::lock_guard lock(decode_target_mutex_);
    if (decode_target_) {
      return jni_zero::ScopedJavaLocalRef<jobject>(env,
                                                   decode_target_->surface());
    }
  }
  // A width and height of (0, 0) is provided here because Android doesn't
  // actually allocate any memory into the texture at this time.  That is
  // done behind the scenes, the acquired texture is not actually backed
  // by texture data until UpdateTexImage() is called on it.
  if (!graphics_context_provider_) {
    return Failure("Invalid decode target graphics context provider.");
  }
  scoped_refptr<DecodeTarget> decode_target =
      DecodeTarget::Create(graphics_context_provider_);
  if (!SbDecodeTargetIsValid(decode_target.get())) {
    // Either the provider is unusable or the GLES context runner could
    // not run the creation closure (b/565889635). Fail the codec
    // initialization; the player reports a decode error and the web app
    // can retry.
    return Failure("Could not acquire a decode target from provider.");
  }
  jni_zero::ScopedJavaLocalRef<jobject> j_output_surface(
      env, decode_target->surface());

  surface_texture_bridge_->SetOnFrameAvailableListener(
      env, decode_target->surface_texture());

  std::lock_guard lock(decode_target_mutex_);
  SB_CHECK(!decode_target_);
  // Transfer the reference into the raw `decode_target_` pointer. Starboard
  // keeps this initial ownership so that handing out references to
  // Chromium (GetCurrentDecodeTarget()) cannot delete the texture
  // prematurely during TeardownCodec().
  decode_target.swap(&decode_target_);
  return j_output_surface;
}

void DecodeTargetManager::Release() {
  SbDecodeTarget decode_target_to_release = kSbDecodeTargetInvalid;
  {
    std::lock_guard lock(decode_target_mutex_);
    if (decode_target_ != nullptr) {
      // Remove OnFrameAvailableListener to make sure the callback
      // would not be called.
      JNIEnv* env = AttachCurrentThread();
      surface_texture_bridge_->RemoveOnFrameAvailableListener(
          env, decode_target_->surface_texture());

      decode_target_to_release = decode_target_;
      decode_target_ = nullptr;
      first_texture_received_ = false;
      has_new_texture_available_.store(false);
    } else {
      // If |decode_target_| is not created, |first_texture_received_| and
      // |has_new_texture_available_| should always be false.
      SB_DCHECK(!first_texture_received_);
      SB_DCHECK(!has_new_texture_available_.load());
    }
  }
  // Release SbDecodeTarget on renderer thread. As |decode_target_mutex_| may
  // be required in renderer thread, SbDecodeTargetReleaseInGlesContext() must
  // be called when |decode_target_mutex_| is not locked, or we may get
  // deadlock.
  if (SbDecodeTargetIsValid(decode_target_to_release)) {
    SbDecodeTargetReleaseInGlesContext(graphics_context_provider_,
                                       decode_target_to_release);
  }
}

void DecodeTargetManager::RecordOutputSize(const FrameSize& output_size) {
  std::lock_guard lock(decode_target_mutex_);
  frame_sizes_.push_back(output_size);
}

SbDecodeTarget DecodeTargetManager::GetCurrentDecodeTarget() {
  // We must take a lock here since this function can be called from a separate
  // thread.
  std::lock_guard lock(decode_target_mutex_);
  if (decode_target_ != nullptr) {
    bool has_new_texture = has_new_texture_available_.exchange(false);
    if (has_new_texture) {
      VideoSurfaceTextureBridge::UpdateTexImage(
          AttachCurrentThread(), decode_target_->surface_texture());
      UpdateDecodeTargetSizeAndContentRegion_Locked();

      if (!first_texture_received_) {
        first_texture_received_ = true;
      }
    }

    if (first_texture_received_) {
      decode_target_->AddRef();
      return decode_target_;
    }
  }
  return kSbDecodeTargetInvalid;
}

void DecodeTargetManager::OnFrameAvailable() {
  has_new_texture_available_.store(true);
}

void DecodeTargetManager::UpdateDecodeTargetSizeAndContentRegion_Locked() {
  SB_DCHECK(!frame_sizes_.empty());

  JNIEnv* env = AttachCurrentThread();

  while (!frame_sizes_.empty()) {
    const auto& frame_size = frame_sizes_.front();
    if (frame_size.has_crop_values) {
      auto matrix4x4 = VideoSurfaceTextureBridge::GetTransformMatrix(
          env, decode_target_->surface_texture());
      auto [content_region, coded_size] =
          GetDecodeTargetGeometryFromMatrix(matrix4x4, frame_size.display_size);

      decode_target_->set_dimension(coded_size);
      decode_target_->set_content_region(content_region);

      // Now we have two crop rectangles, one from the MediaFormat, one from the
      // transform of the surface texture.  Their sizes should match.
      // Note that we cannot compare individual corners directly, as the values
      // retrieving from the surface texture can be flipped.
      int content_region_width =
          std::abs(content_region.left - content_region.right);
      int content_region_height =
          std::abs(content_region.bottom - content_region.top);
      // Using 2 as epsilon, as the texture may get clipped by one pixel from
      // each side.
      const auto display_size = frame_size.display_size;
      bool are_crop_values_matching =
          std::abs(content_region_width - display_size.width) <= 2 &&
          std::abs(content_region_height - display_size.height) <= 2;
      if (are_crop_values_matching) {
        return;
      }

#if !BUILDFLAG(COBALT_IS_RELEASE_BUILD)
      // If we failed to find any matching clip regions, the crop values
      // returned from the platform may be inconsistent.
      // Crash in non-gold mode, and fallback to the old logic in gold mode to
      // avoid terminating the app in production.
      SB_LOG_IF(WARNING, frame_sizes_.size() <= 1)
          << frame_size << " - (" << content_region.left << ", "
          << content_region.top << ", " << content_region.right << ", "
          << content_region.bottom << ")";
#endif  // !BUILDFLAG(COBALT_IS_RELEASE_BUILD)
    } else {
      SB_LOG(WARNING) << "Crop values not set.";
    }

    if (frame_sizes_.size() == 1) {
      SB_LOG(WARNING) << "Setting content region frame width/height failed,"
                      << " fallback to the legacy logic.";
      break;
    }

    frame_sizes_.erase(frame_sizes_.begin());
  }

  SB_DCHECK(!frame_sizes_.empty());
  if (frame_sizes_.empty()) {
    // This should never happen.  Appending a default value so it aligns to the
    // legacy behavior, where a single value (instead of an std::vector<>) is
    // used.
    frame_sizes_.resize(1);
  }

  // The legacy logic works when the crop rectangle has the same aspect ratio as
  // the video texture, which is true for most of the playbacks.
  // Leaving the legacy logic in place in case the new logic above doesn't work
  // on some devices, so at least the majority of playbacks still work.
  auto matrix4x4 = VideoSurfaceTextureBridge::GetTransformMatrix(
      env, decode_target_->surface_texture());
  auto [content_region, coded_size] = GetDecodeTargetGeometryFromMatrix(
      matrix4x4, frame_sizes_.back().display_size);
  decode_target_->set_dimension(coded_size);
  decode_target_->set_content_region(content_region);
}

}  // namespace starboard
