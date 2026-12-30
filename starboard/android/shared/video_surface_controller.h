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

#ifndef STARBOARD_ANDROID_SHARED_VIDEO_SURFACE_CONTROLLER_H_
#define STARBOARD_ANDROID_SHARED_VIDEO_SURFACE_CONTROLLER_H_

#include <jni.h>

#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>

#include "starboard/android/shared/video_window.h"
#include "starboard/decode_target.h"
#include "starboard/player.h"
#include "starboard/shared/starboard/player/job_queue.h"
#include "third_party/jni_zero/jni_zero.h"

namespace starboard {

// Manages punch-out Android video surface ownership, visibility transitions,
// teardown cleanup, and cross-thread surface-destruction synchronization for
// MediaCodecVideoDecoder.
class VideoSurfaceController final : private VideoSurfaceHolder {
 public:
  // Operations on the video surface of VideoSurfaceView, which punch-out
  // decoders render to unless |Config::surface_view| is set. They are
  // forwarded to the corresponding VideoSurfaceHolder functions, e.g. Acquire()
  // to AcquireVideoSurface(), unless replaced in tests.
  class VideoSurface {
   public:
    virtual ~VideoSurface() = default;

    virtual jni_zero::ScopedJavaLocalRef<jobject> Acquire() = 0;
    virtual void Release() = 0;
    virtual bool IsHeldByAnotherHolder() const = 0;
    virtual void CleanUp(
        SbDecodeTargetGraphicsContextProvider* gpu_provider) = 0;
    virtual void Reset() = 0;
    virtual void SetVisible(bool visible) = 0;
    virtual void ShowWithNextFrame() = 0;
  };

  struct Config {
    SbPlayerOutputMode output_mode = kSbPlayerOutputModeInvalid;
    void* surface_view = nullptr;
    SbDecodeTargetGraphicsContextProvider*
        decode_target_graphics_context_provider = nullptr;
    bool is_tunnel_mode = false;
    bool guard_surface_reset_and_cleanup = false;
  };

  // Schedules a job on the owning decoder's JobQueue::JobOwner so pending
  // surface-destruction callbacks share the decoder's exact cancellation scope.
  using ScheduleCB = std::function<void(std::function<void()>)>;

  // Invoked on the decoder thread during OnSurfaceDestroyed() to cancel any
  // pending codec creation retry and tear down the active codec.
  using OnSurfaceDestroyedCB = std::function<void()>;

  VideoSurfaceController(JobQueue* job_queue,
                         ScheduleCB schedule_cb,
                         VideoSurface* video_surface,
                         const Config& config,
                         OnSurfaceDestroyedCB on_surface_destroyed_cb);
  ~VideoSurfaceController();

  VideoSurfaceController(const VideoSurfaceController&) = delete;
  VideoSurfaceController& operator=(const VideoSurfaceController&) = delete;

  bool apply_transaction_to_frame_on_surface_cleanup() const {
    return apply_transaction_to_frame_on_surface_cleanup_;
  }

  // Acquires or reuses the punch-out Android Surface for codec initialization.
  jni_zero::ScopedJavaLocalRef<jobject> AcquireOutputSurface();

  // Retains an acquired global VideoSurfaceView Surface across a scheduled
  // codec creation retry so the retry can reuse it.
  void RetainSurfaceForRetry(
      const jni_zero::JavaRef<jobject>& j_output_surface);

  // Drops the retained retry reference once the codec owns the Surface.
  void DropRetainedSurface();

  // Releases VideoSurfaceView ownership and clears any retained retry surface.
  void ReleaseOnCodecTeardown();

  // Shows the VideoSurfaceView together with the first rendered punch-out
  // frame when transaction-based surface cleanup is enabled.
  void OnVideoFrameRendered();

  // Shows the VideoSurfaceView immediately when tunnel mode renders its first
  // frame.
  void OnFirstTunnelFrameReady();

  // Hides the VideoSurfaceView on teardown instead of clearing via EGL when
  // transaction-based surface cleanup is enabled.
  void MaybeHideOnTeardown();

  // Resets (tunnel mode) or clears (punch-out mode) the surface during decoder
  // destruction after codec teardown completes.
  void CleanUpOnDestroy();

  // VideoSurfaceHolder implementation (also invoked directly by tests).
  void OnSurfaceDestroyed() override;

 private:
  // Forwards to the VideoSurfaceHolder base. Null if replaced in tests.
  class VideoSurfaceHolderAdapter;

  JobQueue* const job_queue_;
  const ScheduleCB schedule_cb_;
  const SbPlayerOutputMode output_mode_;
  SbDecodeTargetGraphicsContextProvider* const
      decode_target_graphics_context_provider_;
  const bool is_tunnel_mode_;
  const bool guard_surface_reset_and_cleanup_;

  // SurfaceView from AndroidOverlay passed from StarboardRenderer to SbPlayer.
  jni_zero::ScopedJavaGlobalRef<jobject> surface_view_;

  // True if the video surface of VideoSurfaceView is hidden on teardown, and
  // shown together with the first frame of the next playback, instead of being
  // cleared via EGL. It's false when rendering to an AndroidOverlay surface,
  // i.e. |surface_view_|. See |kApplyTransactionToFrameOnSurfaceCleanup|.
  const bool apply_transaction_to_frame_on_surface_cleanup_;

  const std::unique_ptr<VideoSurface> video_surface_holder_adapter_;
  // Not null. Points to |video_surface_holder_adapter_|, unless replaced in
  // tests.
  VideoSurface* const video_surface_;
  const OnSurfaceDestroyedCB on_surface_destroyed_cb_;

  // Set when the first frame is drawn, or when the surface is hidden on
  // teardown, so that the surface is shown at most once per decoder.
  std::atomic_bool has_drawn_first_frame_{false};

  // Accessed only on the decoder thread. |owns_video_surface_| tracks active
  // surface ownership, while |needs_surface_reset_or_cleanup_| remains true
  // across codec resets/teardowns unless the surface itself is destroyed.
  bool owns_video_surface_ = false;
  bool needs_surface_reset_or_cleanup_ = false;
  // Only used on the decoder thread.
  bool has_hidden_video_surface_on_teardown_ = false;
  // The acquired global video surface, kept only while a codec creation retry
  // is pending so that the retry can reuse it. Reset once a codec is created
  // and in ReleaseOnCodecTeardown().
  jni_zero::ScopedJavaGlobalRef<jobject> j_acquired_video_surface_;
  std::mutex surface_destroy_mutex_;
  std::condition_variable surface_condition_variable_;
  bool surface_destroyed_ = false;  // Guarded by |surface_destroy_mutex_|.
};

}  // namespace starboard

#endif  // STARBOARD_ANDROID_SHARED_VIDEO_SURFACE_CONTROLLER_H_
