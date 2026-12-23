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

#ifndef STARBOARD_ANDROID_SHARED_DECODE_TARGET_MANAGER_H_
#define STARBOARD_ANDROID_SHARED_DECODE_TARGET_MANAGER_H_

#include <atomic>
#include <memory>
#include <mutex>
#include <vector>

#include "starboard/android/shared/decode_target.h"
#include "starboard/android/shared/media_codec.h"
#include "starboard/android/shared/video_surface_texture_bridge.h"
#include "starboard/common/result.h"
#include "starboard/decode_target.h"
#include "third_party/jni_zero/jni_zero.h"

namespace starboard {

// Manages the Android decode-to-texture DecodeTarget, SurfaceTexture frame
// callbacks, and frame crop/dimension metadata for MediaCodecVideoDecoder.
class DecodeTargetManager final : private VideoSurfaceTextureBridge::Host {
 public:
  explicit DecodeTargetManager(
      SbDecodeTargetGraphicsContextProvider* graphics_context_provider);
  ~DecodeTargetManager();

  DecodeTargetManager(const DecodeTargetManager&) = delete;
  DecodeTargetManager& operator=(const DecodeTargetManager&) = delete;

  // Returns an output Surface backed by a DecodeTarget, reusing an existing
  // one if |reuse_existing| is true and a DecodeTarget is already alive.
  Result<jni_zero::ScopedJavaLocalRef<jobject>> AcquireOutputSurface(
      bool reuse_existing);

  // Releases the active DecodeTarget outside |decode_target_mutex_| to avoid
  // deadlocking with the renderer thread.
  void Release();

  // Records output dimensions from a MediaFormat update on the decoder thread.
  void RecordOutputSize(const FrameSize& output_size);

  // Returns the current decode target with an added reference, or
  // kSbDecodeTargetInvalid. Thread-safe; called on the renderer thread.
  SbDecodeTarget GetCurrentDecodeTarget();

 private:
  // VideoSurfaceTextureBridge::Host implementation.
  void OnFrameAvailable() override;

  void UpdateDecodeTargetSizeAndContentRegion_Locked();

  SbDecodeTargetGraphicsContextProvider* const graphics_context_provider_;

  // Since GetCurrentDecodeTarget() needs to be called from an arbitrary thread
  // to obtain the current decode target (which ultimately ends up being a
  // copy of |decode_target_|), we need to safe-guard access to |decode_target_|
  // and we do so through this mutex.
  std::mutex decode_target_mutex_;

  // If decode-to-texture is enabled, then we store the decode target texture
  // inside of this |decode_target_| member.
  DecodeTarget* decode_target_ = nullptr;

  // The size infos of the frames in use, i.e. the frames being displayed, and
  // the frames recently decoded and pending display.
  // They are the same at most of the time, but they can be different when there
  // is a format change. For example, when the newly decoded frames are at
  // 1080p, and the frames being played are still at 480p.
  std::vector<FrameSize> frame_sizes_;

  bool first_texture_received_ = false;
  std::atomic_bool has_new_texture_available_{false};

  const std::unique_ptr<VideoSurfaceTextureBridge> surface_texture_bridge_;
};

}  // namespace starboard

#endif  // STARBOARD_ANDROID_SHARED_DECODE_TARGET_MANAGER_H_
