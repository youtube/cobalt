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

#include "starboard/android/shared/video_surface_controller.h"

#include <chrono>
#include <utility>

#include "build/build_config.h"
#include "build/buildflag.h"
#include "starboard/android/shared/device_quirks.h"
#include "starboard/common/check_op.h"
#include "starboard/shared/starboard/features.h"

namespace starboard {
namespace {

using jni_zero::AttachCurrentThread;

bool ShouldApplyTransactionToFrameOnSurfaceCleanup() {
#if !BUILDFLAG(IS_STARBOARD)
  // ExoPlayer renders to the same video surface, but doesn't show it again
  // after a decoder hid it on teardown.
  return DeviceQuirks::ForCurrentDevice()
             .supports_surface_cleanup_transaction &&
         features::FeatureList::IsEnabled(
             features::kApplyTransactionToFrameOnSurfaceCleanup) &&
         !features::FeatureList::IsEnabled(features::kEnableExoPlayer);
#else
  return false;
#endif
}

}  // namespace

class VideoSurfaceController::VideoSurfaceHolderAdapter : public VideoSurface {
 public:
  explicit VideoSurfaceHolderAdapter(VideoSurfaceController* controller)
      : controller_(controller) {
    SB_DCHECK(controller_);
  }

  jni_zero::ScopedJavaLocalRef<jobject> Acquire() override {
    return controller_->AcquireVideoSurface();
  }
  void Release() override { controller_->ReleaseVideoSurface(); }
  bool IsHeldByAnotherHolder() const override {
    return controller_->IsVideoSurfaceHeldByAnotherHolder();
  }
  void CleanUp(SbDecodeTargetGraphicsContextProvider* gpu_provider) override {
    controller_->CleanUpVideoSurface(gpu_provider);
  }
  void Reset() override { controller_->ResetVideoSurface(); }
  void SetVisible(bool visible) override {
    controller_->SetVideoSurfaceVisible(visible);
  }
  void ShowWithNextFrame() override {
    controller_->ShowVideoSurfaceWithNextFrame();
  }

 private:
  VideoSurfaceController* const controller_;
};

VideoSurfaceController::VideoSurfaceController(
    JobQueue* job_queue,
    ScheduleCB schedule_cb,
    VideoSurface* video_surface,
    const Config& config,
    OnSurfaceDestroyedCB on_surface_destroyed_cb)
    : job_queue_(job_queue),
      schedule_cb_(std::move(schedule_cb)),
      output_mode_(config.output_mode),
      decode_target_graphics_context_provider_(
          config.decode_target_graphics_context_provider),
      is_tunnel_mode_(config.is_tunnel_mode),
      guard_surface_reset_and_cleanup_(config.guard_surface_reset_and_cleanup),
      surface_view_(config.surface_view
                        ? jni_zero::ScopedJavaGlobalRef<jobject>(
                              AttachCurrentThread(),
                              static_cast<jobject>(config.surface_view))
                        : nullptr),
      apply_transaction_to_frame_on_surface_cleanup_(
          output_mode_ == kSbPlayerOutputModePunchOut && !surface_view_ &&
          ShouldApplyTransactionToFrameOnSurfaceCleanup()),
      video_surface_holder_adapter_(
          video_surface ? nullptr
                        : std::make_unique<VideoSurfaceHolderAdapter>(this)),
      video_surface_(video_surface ? video_surface
                                   : video_surface_holder_adapter_.get()),
      on_surface_destroyed_cb_(std::move(on_surface_destroyed_cb)) {
  SB_CHECK(job_queue_);
  SB_CHECK(schedule_cb_);
  SB_CHECK(video_surface_);
  SB_CHECK(on_surface_destroyed_cb_);
}

VideoSurfaceController::~VideoSurfaceController() = default;

jni_zero::ScopedJavaLocalRef<jobject>
VideoSurfaceController::AcquireOutputSurface() {
  JNIEnv* env = AttachCurrentThread();
  jni_zero::ScopedJavaLocalRef<jobject> j_output_surface;
  if (surface_view_) {
    j_output_surface = surface_view_.AsLocalRef(env);
  } else if (j_acquired_video_surface_) {
    j_output_surface = j_acquired_video_surface_.AsLocalRef(env);
  } else {
    j_output_surface = video_surface_->Acquire();
    if (j_output_surface) {
      // The acquired surface is alive, even if a previous one was destroyed.
      // Note that |surface_destroy_mutex_| must not be held while acquiring
      // the video surface mutex, see
      // JNI_VideoSurfaceView_OnVideoSurfaceChanged().
      std::lock_guard lock(surface_destroy_mutex_);
      surface_destroyed_ = false;
    }
  }
  if (j_output_surface) {
    owns_video_surface_ = true;
    needs_surface_reset_or_cleanup_ = true;
  }
  return j_output_surface;
}

void VideoSurfaceController::RetainSurfaceForRetry(
    const jni_zero::JavaRef<jobject>& j_output_surface) {
  if (output_mode_ == kSbPlayerOutputModePunchOut && !surface_view_ &&
      !j_acquired_video_surface_) {
    j_acquired_video_surface_.Reset(j_output_surface);
  }
}

void VideoSurfaceController::DropRetainedSurface() {
  j_acquired_video_surface_.Reset();
}

void VideoSurfaceController::ReleaseOnCodecTeardown() {
  SB_CHECK(job_queue_->BelongsToCurrentThread());
  if (owns_video_surface_) {
    video_surface_->Release();
    owns_video_surface_ = false;
  }
  // Reset even when the surface is no longer owned, e.g. after
  // OnSurfaceDestroyed().
  j_acquired_video_surface_.Reset();
}

void VideoSurfaceController::OnVideoFrameRendered() {
  // Check the const flag first to avoid an atomic exchange on every frame when
  // the feature is disabled. This is called before the first frame is queued
  // to the surface, so the surface is shown together with it.
  if (apply_transaction_to_frame_on_surface_cleanup_ &&
      !has_drawn_first_frame_.exchange(true)) {
    video_surface_->ShowWithNextFrame();
  }
}

void VideoSurfaceController::OnFirstTunnelFrameReady() {
  if (apply_transaction_to_frame_on_surface_cleanup_) {
    // A previous non-tunnel playback may have hidden the surface. The codec
    // renders tunnel mode frames itself, so show the surface right away.
    video_surface_->SetVisible(true);
  }
}

void VideoSurfaceController::MaybeHideOnTeardown() {
  SB_CHECK(job_queue_->BelongsToCurrentThread());
  if (!apply_transaction_to_frame_on_surface_cleanup_ || is_tunnel_mode_ ||
      has_hidden_video_surface_on_teardown_) {
    return;
  }

  // |owns_video_surface_| is cleared in OnSurfaceDestroyed(), so the surface is
  // alive while it is set, even if it was acquired after a previous surface was
  // destroyed.
  bool should_hide_surface = owns_video_surface_;
  if (!should_hide_surface && has_drawn_first_frame_.load()) {
    // The decoder released the surface after rendering to it, e.g. on a seek
    // with |enable_flush_during_seek_| disabled, so its last frame may still be
    // displayed. Hide it, unless the surface has been destroyed since, or has
    // been acquired by another decoder that may be rendering to it already.
    // Note that |surface_destroy_mutex_| must not be held while acquiring the
    // video surface mutex, see JNI_VideoSurfaceView_OnVideoSurfaceChanged().
    {
      std::lock_guard lock(surface_destroy_mutex_);
      should_hide_surface = !surface_destroyed_;
    }
    should_hide_surface =
        should_hide_surface && !video_surface_->IsHeldByAnotherHolder();
  }
  if (!should_hide_surface) {
    return;
  }

  has_hidden_video_surface_on_teardown_ = true;
  // Don't show the surface again if a frame is drawn after this.
  has_drawn_first_frame_.store(true);
  // Note that if the first frame is being drawn on the output thread right
  // now, i.e. OnVideoFrameRendered() has just attached showing the surface to
  // it, the surface is shown again when that frame is displayed, as
  // SurfaceFlinger applies the change together with the frame, possibly after
  // the change below. The surface then keeps displaying that frame until the
  // next playback shows the surface together with its own first frame.
  video_surface_->SetVisible(false);
}

void VideoSurfaceController::CleanUpOnDestroy() {
  const bool should_reset_or_clean_up_surface =
      !guard_surface_reset_and_cleanup_ ||
      (needs_surface_reset_or_cleanup_ &&
       (surface_view_ || IsVideoSurfaceAvailable()));
  if (should_reset_or_clean_up_surface) {
    // The video surface must be reset after tunnel mode playbacks. This
    // prevents video distortion on some platforms. For details, see
    // http://b/182610842.
    if (is_tunnel_mode_) {
      video_surface_->Reset();
    } else if (output_mode_ == kSbPlayerOutputModePunchOut &&
               !apply_transaction_to_frame_on_surface_cleanup_) {
      video_surface_->CleanUp(decode_target_graphics_context_provider_);
    }
  }
}

void VideoSurfaceController::OnSurfaceDestroyed() {
  if (!job_queue_->BelongsToCurrentThread()) {
    // Wait until codec is stopped.
    std::unique_lock lock(surface_destroy_mutex_);
    surface_destroyed_ = false;
    schedule_cb_(std::bind(&VideoSurfaceController::OnSurfaceDestroyed, this));
    surface_condition_variable_.wait_for(lock,
                                         std::chrono::microseconds(1'000'000),
                                         [this] { return surface_destroyed_; });
    return;
  }
  // When this function is called, the decoder no longer owns the surface.
  owns_video_surface_ = false;
  needs_surface_reset_or_cleanup_ = false;
  // A retry would fail without a surface; cancel it silently to keep the
  // suspend behavior unchanged (no error is reported). TeardownCodec() inside
  // the callback handles the case without a pending retry.
  on_surface_destroyed_cb_();
  {
    std::lock_guard lock(surface_destroy_mutex_);
    surface_destroyed_ = true;
  }
  surface_condition_variable_.notify_one();
}

}  // namespace starboard
