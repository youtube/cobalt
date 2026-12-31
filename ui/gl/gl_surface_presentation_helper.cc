// Copyright 2018 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "ui/gl/gl_surface_presentation_helper.h"

#include <utility>

#include "base/functional/bind.h"
#include "base/logging.h"
#include "base/task/single_thread_task_runner.h"
#include "build/build_config.h"
#include "ui/gfx/vsync_provider.h"
#include "ui/gl/egl_timestamps.h"
#include "ui/gl/gl_context.h"
#include "ui/gl/gl_fence.h"
#include "ui/gl/gpu_timing.h"

#if BUILDFLAG(IS_COBALT)
#include <algorithm>
#include <atomic>

#include "base/feature_list.h"
#include "base/memory/ref_counted.h"
#include "base/synchronization/lock.h"
#include "base/task/thread_pool.h"
#include "base/thread_annotations.h"
#include "ui/gl/cobalt_buffered_presentation_pacer.h"
#include "ui/gl/gl_bindings.h"
#include "ui/gl/gl_display.h"
#include "ui/gl/gl_features.h"
#include "ui/gl/gl_fence_egl.h"
#endif  // BUILDFLAG(IS_COBALT)

namespace gl {

#if BUILDFLAG(IS_COBALT)
// Performs asynchronous off-thread waiting on an EGLSyncKHR fence so
// platforms without a VSyncProvider can stamp presentation feedback with
// sub-millisecond GPU completion timestamps instead of 16.7ms CPU poll ticks.
//
// Lifetime and ownership:
// Ref-counted across threads; co-owned by the pending Frame on the GPU thread
// and by the WaitOnWorker() task posted to |fence_wait_task_runner_|. The
// underlying GLFenceEGL is destroyed under |fence_lock_| via ResetFence() or
// CancelAndResetFence() before surface/display teardown returns.
//
// Threading model:
// Thread-safe; usable across the GPU task runner and the sequenced background
// worker TaskRunner. |fence_| access and eglClientWaitSyncKHR slices are
// serialized by |fence_lock_|, while |cancelled_|, |completed_|, and
// |completion_ticks_us_| synchronize lock-free status polling and cancellation
// via acquire/release atomics.
class GLSurfacePresentationHelper::FenceWaitState
    : public base::RefCountedThreadSafe<
          GLSurfacePresentationHelper::FenceWaitState> {
 public:
  explicit FenceWaitState(std::unique_ptr<GLFenceEGL> fence)
      : fence_(std::move(fence)) {}

  FenceWaitState(const FenceWaitState&) = delete;
  FenceWaitState& operator=(const FenceWaitState&) = delete;

  void WaitOnWorker() {
    // Poll cancellation every 5ms so surface teardown never blocks long, with
    // a 500ms cap so a wedged fence cannot stall presentation callbacks.
    constexpr EGLTimeKHR kWaitSliceNs = 5'000'000;
    constexpr int kMaxWaitSlices = 100;

    base::AutoLock auto_lock(fence_lock_);
    int slices = 0;
    while (!cancelled_.load(std::memory_order_acquire)) {
      if (!fence_) {
        return;
      }
      const EGLint status = fence_->ClientWaitWithTimeoutNanos(kWaitSliceNs);
      if (status == EGL_CONDITION_SATISFIED_KHR ||
          status != EGL_TIMEOUT_EXPIRED_KHR || ++slices >= kMaxWaitSlices) {
        if (status != EGL_CONDITION_SATISFIED_KHR) {
          LOG(WARNING) << "EGLSync wait ended with status=" << status
                       << " after " << slices << " slices.";
        }
        const int64_t now_us =
            (base::TimeTicks::Now() - base::TimeTicks()).InMicroseconds();
        completion_ticks_us_.store(now_us, std::memory_order_release);
        completed_.store(true, std::memory_order_release);
        return;
      }
    }
  }

  bool IsCompleted() const {
    return completed_.load(std::memory_order_acquire);
  }

  int64_t completion_ticks_us() const {
    return completion_ticks_us_.load(std::memory_order_acquire);
  }

  void Cancel() { cancelled_.store(true, std::memory_order_release); }

  void ResetFence() {
    base::AutoLock auto_lock(fence_lock_);
    fence_.reset();
  }

  void CancelAndResetFence() {
    Cancel();
    ResetFence();
  }

 private:
  friend class base::RefCountedThreadSafe<FenceWaitState>;
  ~FenceWaitState() = default;

  std::atomic<bool> cancelled_{false};
  std::atomic<bool> completed_{false};
  std::atomic<int64_t> completion_ticks_us_{0};
  base::Lock fence_lock_;
  std::unique_ptr<GLFenceEGL> fence_ GUARDED_BY(fence_lock_);
};
#endif  // BUILDFLAG(IS_COBALT)

GLSurfacePresentationHelper::ScopedSwapBuffers::ScopedSwapBuffers(
    GLSurfacePresentationHelper* helper,
    GLSurface::PresentationCallback callback)
    : ScopedSwapBuffers(helper, std::move(callback), -1) {}

GLSurfacePresentationHelper::ScopedSwapBuffers::ScopedSwapBuffers(
    GLSurfacePresentationHelper* helper,
    GLSurface::PresentationCallback callback,
    int frame_id)
    : helper_(helper) {
  if (helper_)
    helper_->PreSwapBuffers(std::move(callback), frame_id);
}

GLSurfacePresentationHelper::ScopedSwapBuffers::~ScopedSwapBuffers() {
  if (helper_)
    helper_->PostSwapBuffers(result_);
}

GLSurfacePresentationHelper::Frame::Frame(Frame&& other) = default;

GLSurfacePresentationHelper::Frame::Frame(
    int frame_id,
    GLSurface::PresentationCallback callback)
    : frame_id(frame_id), callback(std::move(callback)) {}

GLSurfacePresentationHelper::Frame::Frame(
    std::unique_ptr<GPUTimer>&& timer,
    GLSurface::PresentationCallback callback)
    : timer(std::move(timer)), callback(std::move(callback)) {}

GLSurfacePresentationHelper::Frame::Frame(
    std::unique_ptr<GLFence>&& fence,
    GLSurface::PresentationCallback callback)
    : fence(std::move(fence)), callback(std::move(callback)) {}

#if BUILDFLAG(IS_COBALT)
GLSurfacePresentationHelper::Frame::Frame(
    scoped_refptr<FenceWaitState> fence_wait_state,
    GLSurface::PresentationCallback callback)
    : fence_wait_state(std::move(fence_wait_state)),
      callback(std::move(callback)) {}
#endif  // BUILDFLAG(IS_COBALT)

GLSurfacePresentationHelper::Frame::Frame(
    GLSurface::PresentationCallback callback)
    : callback(std::move(callback)) {}

GLSurfacePresentationHelper::Frame::~Frame() = default;

GLSurfacePresentationHelper::Frame& GLSurfacePresentationHelper::Frame::
operator=(Frame&& other) = default;

bool GLSurfacePresentationHelper::GetFrameTimestampInfoIfAvailable(
    const Frame& frame,
    base::TimeTicks* timestamp,
    base::TimeDelta* interval,
    base::TimeTicks* writes_done,
    uint32_t* flags) {
#if BUILDFLAG(IS_COBALT)
  if (buffered_pacer_ && !frame.cached_gpu_done_timestamp.is_null()) {
    *timestamp = frame.cached_gpu_done_timestamp;
    *interval = vsync_interval_;
    *flags = 0;
    return true;
  }
  DCHECK(frame.timer || frame.fence || frame.fence_wait_state ||
         egl_timestamp_client_);
#else
  DCHECK(frame.timer || frame.fence || egl_timestamp_client_);
#endif  // BUILDFLAG(IS_COBALT)

  if (egl_timestamp_client_) {
    bool result = egl_timestamp_client_->GetFrameTimestampInfoIfAvailable(
        timestamp, interval, writes_done, flags, frame.frame_id);

    // Workaround null timestamp by setting it to TimeTicks::Now() snapped to
    // the next vsync interval. See
    // https://bugs.chromium.org/p/chromium/issues/detail?id=966638 for more
    // details.
    if (result && timestamp->is_null()) {
      *timestamp = base::TimeTicks::Now();
      *interval = vsync_interval_;
      *flags = 0;
      if (!vsync_interval_.is_zero()) {
        *timestamp =
            timestamp->SnappedToNextTick(vsync_timebase_, vsync_interval_);
        *flags = gfx::PresentationFeedback::kVSync;
      }
    }
    return result;
  } else if (frame.timer) {
    if (!frame.timer->IsAvailable())
      return false;
    int64_t start = 0;
    int64_t end = 0;
    frame.timer->GetStartEndTimestamps(&start, &end);
    *timestamp = base::TimeTicks() + base::Microseconds(start);
#if BUILDFLAG(IS_COBALT)
  } else if (frame.fence_wait_state) {
    if (!frame.fence_wait_state->IsCompleted()) {
      return false;
    }
    *timestamp =
        base::TimeTicks() +
        base::Microseconds(frame.fence_wait_state->completion_ticks_us());
#endif  // BUILDFLAG(IS_COBALT)
  } else {
    if (!frame.fence->HasCompleted())
      return false;
    *timestamp = base::TimeTicks::Now();
  }
  // Below logic is used to calculate final values of timestamp, interval and
  // flags when using timer/fence to report the timestamps.
  const bool fixed_vsync = !vsync_provider_;
  const bool hw_clock = vsync_provider_ && vsync_provider_->IsHWClock();
  *interval = vsync_interval_;
  *flags = 0;
  if (vsync_interval_.is_zero() || fixed_vsync) {
    // If VSync parameters are fixed or not available, we just run
    // presentation callbacks with timestamp from GPUTimers.
    return true;
  } else if (*timestamp < vsync_timebase_) {
    // We got a VSync whose timestamp is after GPU finished rendering this
    // back buffer.
    *flags = gfx::PresentationFeedback::kVSync |
             gfx::PresentationFeedback::kHWCompletion;
    auto delta = vsync_timebase_ - *timestamp;
    if (delta < vsync_interval_) {
      // The |vsync_timebase_| is the closest VSync's timestamp after the GPU
      // finished rendering.
      *timestamp = vsync_timebase_;
      if (hw_clock)
        *flags |= gfx::PresentationFeedback::kHWClock;
    } else {
      // The |vsync_timebase_| isn't the closest VSync's timestamp after the
      // GPU finished rendering. We have to compute the closest VSync's
      // timestmp.
      *timestamp =
          timestamp->SnappedToNextTick(vsync_timebase_, vsync_interval_);
    }
  } else {
    // The |vsync_timebase_| is earlier than |timestamp|, we will compute the
    // next vSync's timestamp and use it to run callback.
    if (!vsync_interval_.is_zero()) {
      *timestamp =
          timestamp->SnappedToNextTick(vsync_timebase_, vsync_interval_);
      *flags = gfx::PresentationFeedback::kVSync;
    }
  }
  return true;
}

void GLSurfacePresentationHelper::Frame::Destroy(bool has_context) {
  if (timer) {
    timer->Destroy(has_context);
#if BUILDFLAG(IS_COBALT)
  } else if (fence_wait_state) {
    fence_wait_state->CancelAndResetFence();
    fence_wait_state.reset();
#endif  // BUILDFLAG(IS_COBALT)
  } else if (fence) {
    if (has_context)
      fence = nullptr;
    else
      fence->Invalidate();
  }
  std::move(callback).Run(gfx::PresentationFeedback::Failure());
}

GLSurfacePresentationHelper::GLSurfacePresentationHelper(
    gfx::VSyncProvider* vsync_provider)
    : vsync_provider_(vsync_provider) {
#if BUILDFLAG(IS_COBALT)
  if (!vsync_provider_ &&
      base::FeatureList::IsEnabled(features::kCobaltBufferedSwapPacing) &&
      features::kCobaltBufferedSwapPresentationPacer.Get()) {
    buffered_pacer_ = std::make_unique<CobaltBufferedPresentationPacer>();
  }
#endif  // BUILDFLAG(IS_COBALT)
}

GLSurfacePresentationHelper::GLSurfacePresentationHelper(
    base::TimeTicks timebase,
    base::TimeDelta interval)
    : vsync_provider_(nullptr),
      vsync_timebase_(timebase),
      vsync_interval_(interval) {
#if BUILDFLAG(IS_COBALT)
  if (vsync_interval_.is_zero() &&
      base::FeatureList::IsEnabled(features::kCobaltBufferedSwapPacing) &&
      features::kCobaltBufferedSwapPresentationPacer.Get()) {
    buffered_pacer_ = std::make_unique<CobaltBufferedPresentationPacer>();
  }
#endif  // BUILDFLAG(IS_COBALT)
}

GLSurfacePresentationHelper::~GLSurfacePresentationHelper() {
#if BUILDFLAG(IS_COBALT)
  if (buffered_pacer_) {
    buffered_pacer_->CancelDeferredCheck();
  }
#endif  // BUILDFLAG(IS_COBALT)
  // Discard pending frames and run presentation callback with empty
  // PresentationFeedback.
  bool has_context = gl_context_ && gl_context_->IsCurrent(surface_);
#if BUILDFLAG(IS_COBALT)
  // Cancel all queued async waits first so the sequenced worker blocks teardown
  // for at most one 5ms slice regardless of queue depth.
  for (auto& frame : pending_frames_) {
    if (frame.fence_wait_state) {
      frame.fence_wait_state->Cancel();
    }
  }
#endif  // BUILDFLAG(IS_COBALT)
  for (auto& frame : pending_frames_) {
    frame.Destroy(has_context);
  }
  pending_frames_.clear();
}

void GLSurfacePresentationHelper::OnMakeCurrent(GLContext* context,
                                                GLSurface* surface) {
  DCHECK(context);
  DCHECK(surface);
  DCHECK(surface == surface_ || !surface_);
  if (context == gl_context_)
    return;

  surface_ = surface;
#if BUILDFLAG(IS_COBALT)
  paint_start_time_ = base::TimeTicks();
  if (buffered_pacer_) {
    buffered_pacer_->ResetOnMakeCurrent();
  }
#endif  // BUILDFLAG(IS_COBALT)
  // If context is changed, we assume SwapBuffers issued for previous context
  // will be discarded.
  if (gpu_timing_client_)
    gpu_timing_client_ = nullptr;
#if BUILDFLAG(IS_COBALT)
  for (auto& frame : pending_frames_) {
    if (frame.fence_wait_state) {
      frame.fence_wait_state->Cancel();
    }
  }
#endif  // BUILDFLAG(IS_COBALT)
  for (auto& frame : pending_frames_) {
    frame.Destroy();
  }
  pending_frames_.clear();

  gl_context_ = context;

  // Get an egl timestamp client.
  egl_timestamp_client_ = surface_->GetEGLTimestampClient();

  // If there is an egl timestamp client, check if egl timestamps are supported
  // or not. If supported, then return as there is no need to use gpu timestamp
  // client or fence.
  if (egl_timestamp_client_) {
#if BUILDFLAG(IS_COBALT)
    if (egl_timestamp_client_->IsEGLTimestampSupported()) {
      buffered_pacer_.reset();
      return;
    }
    egl_timestamp_client_ = nullptr;
#else
    if (egl_timestamp_client_->IsEGLTimestampSupported())
      return;
    else
      egl_timestamp_client_ = nullptr;
#endif  // BUILDFLAG(IS_COBALT)
  }

#if BUILDFLAG(IS_COBALT)
// https://crbug.com/854298 : disable GLFence on Android as they seem to cause
// issues on some devices.
#if !BUILDFLAG(IS_ANDROID)
  gl_fence_supported_ = GLFence::IsSupported();
  GLDisplayEGL* display_egl = context->GetGLDisplayEGL();
  // On EGL surfaces without a VSyncProvider (such as Starboard/RDK), polling
  // GLFence::HasCompleted() on a 16.7ms CPU timer quantizes presentation
  // timestamps to CPU wakeup boundaries. When EGL_KHR_fence_sync is available,
  // wait on an off-thread task runner to stamp TimeTicks::Now() immediately
  // upon GPU completion.
  async_egl_fence_supported_ = gl_fence_supported_ && !vsync_provider_ &&
                               vsync_interval_.is_zero() && display_egl &&
                               display_egl->GetDisplay() != EGL_NO_DISPLAY &&
                               display_egl->ext->b_EGL_KHR_fence_sync;
#endif

  gpu_timing_client_ = context->CreateGPUTimingClient();
  if (!gpu_timing_client_ || !gpu_timing_client_->IsAvailable() ||
      (gl_fence_supported_ &&
       !gpu_timing_client_->AreTimestampQueriesPrecise())) {
    gpu_timing_client_ = nullptr;
  }
#else
  gpu_timing_client_ = context->CreateGPUTimingClient();
  if (!gpu_timing_client_->IsAvailable())
    gpu_timing_client_ = nullptr;

// https://crbug.com/854298 : disable GLFence on Android as they seem to cause
// issues on some devices.
#if !BUILDFLAG(IS_ANDROID)
  gl_fence_supported_ = GLFence::IsSupported();
#endif
#endif  // BUILDFLAG(IS_COBALT)
}

void GLSurfacePresentationHelper::PreSwapBuffers(
    GLSurface::PresentationCallback callback,
    int frame_id) {
#if BUILDFLAG(IS_COBALT)
  if (buffered_pacer_ && paint_start_time_.is_null()) {
    paint_start_time_ = buffered_pacer_->CurrentTimeTicks();
  }
#endif  // BUILDFLAG(IS_COBALT)
  if (egl_timestamp_client_) {
    pending_frames_.emplace_back(frame_id, std::move(callback));
#if BUILDFLAG(IS_COBALT)
  } else if (gpu_timing_client_ &&
             (!gl_fence_supported_ ||
              gpu_timing_client_->AreTimestampQueriesPrecise())) {
#else
  } else if (gpu_timing_client_) {
#endif  // BUILDFLAG(IS_COBALT)
    std::unique_ptr<GPUTimer> timer;
    timer = gpu_timing_client_->CreateGPUTimer(false /* prefer_elapsed_time */);
    timer->QueryTimeStamp();
    pending_frames_.push_back(Frame(std::move(timer), std::move(callback)));
  } else if (gl_fence_supported_) {
#if BUILDFLAG(IS_COBALT)
    if (async_egl_fence_supported_) {
      if (auto egl_fence = GLFenceEGL::Create()) {
        auto wait_state =
            base::MakeRefCounted<FenceWaitState>(std::move(egl_fence));
        pending_frames_.push_back(Frame(wait_state, std::move(callback)));
        return;
      }
    }
#endif  // BUILDFLAG(IS_COBALT)
    auto fence = GLFence::Create();
    pending_frames_.push_back(Frame(std::move(fence), std::move(callback)));
  } else {
    pending_frames_.push_back(Frame(std::move(callback)));
  }
}

void GLSurfacePresentationHelper::PostSwapBuffers(gfx::SwapResult result) {
  DCHECK(!pending_frames_.empty());
  auto& frame = pending_frames_.back();
  frame.result = result;
#if BUILDFLAG(IS_COBALT)
  if (result == gfx::SwapResult::SWAP_ACK && buffered_pacer_) {
    const base::TimeTicks now = buffered_pacer_->CurrentTimeTicks();
    const base::TimeDelta gpu_busy_time =
        paint_start_time_.is_null() ? base::TimeDelta()
                                    : (now - paint_start_time_);
    paint_start_time_ = base::TimeTicks();
    buffered_pacer_->ObserveSwapAck(now, gpu_busy_time);
  } else {
    paint_start_time_ = base::TimeTicks();
  }
  if (frame.fence_wait_state) {
    if (result != gfx::SwapResult::SWAP_ACK) {
      frame.fence_wait_state->CancelAndResetFence();
      ScheduleCheckPendingFrames(false /* align_with_next_vsync */);
      return;
    }
    if (!fence_wait_task_runner_) {
      fence_wait_task_runner_ = base::ThreadPool::CreateSequencedTaskRunner(
          {base::MayBlock(), base::TaskPriority::USER_BLOCKING,
           base::TaskShutdownBehavior::SKIP_ON_SHUTDOWN});
    }
    fence_wait_task_runner_->PostTaskAndReply(
        FROM_HERE,
        base::BindOnce(&FenceWaitState::WaitOnWorker, frame.fence_wait_state),
        base::BindOnce(&GLSurfacePresentationHelper::OnFenceWaitCompleted,
                       weak_ptr_factory_.GetWeakPtr(), frame.fence_wait_state));
    return;
  }
#endif  // BUILDFLAG(IS_COBALT)
  ScheduleCheckPendingFrames(false /* align_with_next_vsync */);
}

void GLSurfacePresentationHelper::CheckPendingFrames() {
  DCHECK(gl_context_ || pending_frames_.empty());

  if (vsync_provider_ &&
      vsync_provider_->SupportGetVSyncParametersIfAvailable()) {
    if (!vsync_provider_->GetVSyncParametersIfAvailable(&vsync_timebase_,
                                                        &vsync_interval_)) {
      vsync_timebase_ = base::TimeTicks();
      vsync_interval_ = base::TimeDelta();
      static unsigned int count = 0;
      // GetVSyncParametersIfAvailable() could be called and failed frequently,
      // so we have to limit the LOG to avoid flooding the log.
      LOG_IF(ERROR, ++count < 4 || !(count & 0xffff))
          << "GetVSyncParametersIfAvailable() failed for " << count
          << " times!";
    }
  }

  if (pending_frames_.empty())
    return;

#if BUILDFLAG(IS_COBALT)
  bool need_gl_context =
      egl_timestamp_client_ || (!buffered_pacer_ && gpu_timing_client_);
  if (!need_gl_context) {
    for (const auto& frame : pending_frames_) {
      if (buffered_pacer_) {
        if (frame.cached_gpu_done_timestamp.is_null() &&
            (gpu_timing_client_ || !frame.fence_wait_state)) {
          need_gl_context = true;
          break;
        }
      } else if (!frame.fence_wait_state) {
        need_gl_context = true;
        break;
      }
    }
  }
  if (need_gl_context && !gl_context_->MakeCurrent(surface_)) {
#else
  if (!gl_context_->MakeCurrent(surface_)) {
#endif  // BUILDFLAG(IS_COBALT)
    gl_context_ = nullptr;
    egl_timestamp_client_ = nullptr;
    gpu_timing_client_ = nullptr;
#if BUILDFLAG(IS_COBALT)
    async_egl_fence_supported_ = false;
    if (buffered_pacer_) {
      buffered_pacer_->CancelDeferredCheck();
    }
    for (auto& frame : pending_frames_) {
      if (frame.fence_wait_state) {
        frame.fence_wait_state->Cancel();
      }
    }
#endif  // BUILDFLAG(IS_COBALT)
    for (auto& frame : pending_frames_)
      frame.Destroy();
    pending_frames_.clear();
    return;
  }

#if BUILDFLAG(IS_COBALT)
  bool disjoint_occurred = (!buffered_pacer_ || need_gl_context) &&
                           gpu_timing_client_ &&
                           gpu_timing_client_->CheckAndResetTimerErrors();
  const bool should_fallback =
      disjoint_occurred ||
      (!egl_timestamp_client_ && !gpu_timing_client_ && !gl_fence_supported_);
  if (should_fallback && buffered_pacer_) {
    HandleBufferedPacerDisjointOrNoFence();
  }
  if (should_fallback && !buffered_pacer_) {
#else
  bool disjoint_occurred =
      gpu_timing_client_ && gpu_timing_client_->CheckAndResetTimerErrors();
  if (disjoint_occurred ||
      (!egl_timestamp_client_ && !gpu_timing_client_ && !gl_fence_supported_)) {
#endif  // BUILDFLAG(IS_COBALT)
    // If EGLTimestamps, GPUTimer and GLFence are not available or disjoint
    // occurred, we will compute the next VSync's timestamp and use it to run
    // presentation callback.
    uint32_t flags = 0;
    auto timestamp = base::TimeTicks::Now();
    if (!vsync_interval_.is_zero()) {
      timestamp = timestamp.SnappedToNextTick(vsync_timebase_, vsync_interval_);
      flags = gfx::PresentationFeedback::kVSync;
    }
    gfx::PresentationFeedback feedback(timestamp, vsync_interval_, flags);
#if BUILDFLAG(IS_COBALT)
    for (auto& frame : pending_frames_) {
      if (frame.fence_wait_state) {
        frame.fence_wait_state->Cancel();
      }
    }
#endif  // BUILDFLAG(IS_COBALT)
    for (auto& frame : pending_frames_) {
      if (frame.timer) {
        frame.timer->Destroy(true /* has_context */);
#if BUILDFLAG(IS_COBALT)
      } else if (frame.fence_wait_state) {
        frame.fence_wait_state->CancelAndResetFence();
        frame.fence_wait_state.reset();
#endif  // BUILDFLAG(IS_COBALT)
      }
      if (frame.result == gfx::SwapResult::SWAP_ACK)
        std::move(frame.callback).Run(feedback);
      else
        std::move(frame.callback).Run(gfx::PresentationFeedback::Failure());
    }
    pending_frames_.clear();
  }

  while (!pending_frames_.empty()) {
    auto& frame = pending_frames_.front();
    // Helper lambda for running the presentation callback and releasing the
    // frame.
    auto frame_presentation_callback =
        [this, &frame](const gfx::PresentationFeedback& feedback) {
          if (frame.timer) {
            frame.timer->Destroy(true /* has_context */);
#if BUILDFLAG(IS_COBALT)
          } else if (frame.fence_wait_state) {
            frame.fence_wait_state->CancelAndResetFence();
            frame.fence_wait_state.reset();
#endif  // BUILDFLAG(IS_COBALT)
          }
          std::move(frame.callback).Run(feedback);
          pending_frames_.pop_front();
        };

    if (frame.result != gfx::SwapResult::SWAP_ACK) {
      frame_presentation_callback(gfx::PresentationFeedback::Failure());
      continue;
    }

    base::TimeTicks timestamp;
    base::TimeDelta interval;
    base::TimeTicks writes_done;
    uint32_t flags = 0;
    // Get timestamp info for a frame if available. If timestamp is not
    // available, it means this frame is not yet done.
    if (!GetFrameTimestampInfoIfAvailable(frame, &timestamp, &interval,
                                          &writes_done, &flags))
      break;

#if BUILDFLAG(IS_COBALT)
    if (frame.timer && gpu_timing_client_ &&
        gpu_timing_client_->CheckAndResetTimerErrors()) {
      if (buffered_pacer_) {
        const base::TimeTicks now = buffered_pacer_->CurrentTimeTicks();
        for (auto& pending : pending_frames_) {
          if (pending.timer) {
            pending.timer->Destroy(true /* has_context */);
            pending.timer.reset();
            if (pending.cached_gpu_done_timestamp.is_null()) {
              pending.cached_gpu_done_timestamp = now;
            }
          }
        }
        continue;
      }
      uint32_t fallback_flags = 0;
      auto fallback_ts = base::TimeTicks::Now();
      if (!vsync_interval_.is_zero()) {
        fallback_ts =
            fallback_ts.SnappedToNextTick(vsync_timebase_, vsync_interval_);
        fallback_flags = gfx::PresentationFeedback::kVSync;
      }
      gfx::PresentationFeedback fallback(fallback_ts, vsync_interval_,
                                         fallback_flags);
      while (!pending_frames_.empty() && pending_frames_.front().timer) {
        Frame pending = std::move(pending_frames_.front());
        pending_frames_.pop_front();
        pending.timer->Destroy(true /* has_context */);
        std::move(pending.callback)
            .Run(pending.result == gfx::SwapResult::SWAP_ACK
                     ? fallback
                     : gfx::PresentationFeedback::Failure());
      }
      continue;
    }

    if (buffered_pacer_) {
      const base::TimeTicks gpu_done_ts = timestamp;
      base::TimeTicks defer_until;
      if (buffered_pacer_->EvaluateOrDeferPresentation(
              gpu_done_ts, &timestamp, &interval, &writes_done, &defer_until)) {
        frame.cached_gpu_done_timestamp = gpu_done_ts;
        if (frame.timer) {
          frame.timer->Destroy(true /* has_context */);
          frame.timer.reset();
        } else if (frame.fence) {
          frame.fence.reset();
        }
        buffered_pacer_->ScheduleDeferredCheck(
            defer_until,
            base::BindOnce(
                &GLSurfacePresentationHelper::OnDeferredPresentationTimerFired,
                weak_ptr_factory_.GetWeakPtr()));
        break;
      }
    }
#endif  // BUILDFLAG(IS_COBALT)

    gfx::PresentationFeedback feedback(timestamp, interval, flags);
    feedback.writes_done_timestamp = writes_done;
    frame_presentation_callback(feedback);
  }

#if BUILDFLAG(IS_COBALT)
  if (gpu_timing_client_ && gl_fence_supported_ &&
      !gpu_timing_client_->AreTimestampQueriesPrecise() &&
      std::none_of(pending_frames_.begin(), pending_frames_.end(),
                   [](const Frame& frame) { return frame.timer != nullptr; })) {
    gpu_timing_client_ = nullptr;
  }

  if (!pending_frames_.empty() && !pending_frames_.front().fence_wait_state &&
      (!buffered_pacer_ || !buffered_pacer_->IsDeferredCheckRunning())) {
    ScheduleCheckPendingFrames(true /* align_with_next_vsync */);
  }
#else
  if (!pending_frames_.empty())
    ScheduleCheckPendingFrames(true /* align_with_next_vsync */);
#endif  // BUILDFLAG(IS_COBALT)
}

#if BUILDFLAG(IS_COBALT)
void GLSurfacePresentationHelper::DisableBufferedPacing() {
  paint_start_time_ = base::TimeTicks();
  buffered_pacer_.reset();
}

void GLSurfacePresentationHelper::OnBeginPaint() {
  if (buffered_pacer_) {
    paint_start_time_ = buffered_pacer_->CurrentTimeTicks();
  }
}

void GLSurfacePresentationHelper::SetSwapInterval(int swap_interval) {
  if (buffered_pacer_) {
    buffered_pacer_->SetSwapInterval(swap_interval);
  }
}

#if BUILDFLAG(IS_ANDROID)
void GLSurfacePresentationHelper::SetNominalVSyncInterval(
    base::TimeDelta interval) {
  if (buffered_pacer_) {
    buffered_pacer_->SetAuthoritativeVSyncInterval(interval);
  }
}
#endif  // BUILDFLAG(IS_ANDROID)

void GLSurfacePresentationHelper::SetClockAndTaskRunnerForTesting(
    const base::TickClock* tick_clock,
    scoped_refptr<base::SingleThreadTaskRunner> task_runner) {
  if (buffered_pacer_) {
    buffered_pacer_->SetClockAndTaskRunnerForTesting(tick_clock,
                                                     std::move(task_runner));
  }
}

void GLSurfacePresentationHelper::SetNominalVSyncIntervalForTesting(
    base::TimeDelta interval) {
  if (buffered_pacer_) {
    buffered_pacer_->SetAuthoritativeVSyncInterval(interval);
  }
}

void GLSurfacePresentationHelper::HandleBufferedPacerDisjointOrNoFence() {
  const base::TimeTicks now = buffered_pacer_->CurrentTimeTicks();
  for (auto& frame : pending_frames_) {
    if (frame.fence_wait_state) {
      frame.fence_wait_state->Cancel();
    }
  }
  for (auto& frame : pending_frames_) {
    if (frame.timer) {
      frame.timer->Destroy(true /* has_context */);
      frame.timer.reset();
    } else if (frame.fence_wait_state) {
      frame.fence_wait_state->CancelAndResetFence();
      frame.fence_wait_state.reset();
    } else if (frame.fence) {
      frame.fence.reset();
    }
    if (frame.cached_gpu_done_timestamp.is_null()) {
      frame.cached_gpu_done_timestamp = now;
    }
  }
}

void GLSurfacePresentationHelper::OnDeferredPresentationTimerFired() {
  if (!pending_frames_.empty()) {
    CheckPendingFrames();
  }
}

void GLSurfacePresentationHelper::OnFenceWaitCompleted(
    scoped_refptr<FenceWaitState> fence_wait_state) {
  fence_wait_state->ResetFence();
  if (!pending_frames_.empty()) {
    CheckPendingFrames();
  }
}
#endif  // BUILDFLAG(IS_COBALT)

void GLSurfacePresentationHelper::CheckPendingFramesCallback() {
  DCHECK(check_pending_frame_scheduled_);
  check_pending_frame_scheduled_ = false;
  CheckPendingFrames();
}

void GLSurfacePresentationHelper::UpdateVSyncCallback(
    bool should_check_pending_frames,
    const base::TimeTicks timebase,
    const base::TimeDelta interval) {
  DCHECK(update_vsync_pending_);
  update_vsync_pending_ = false;
  vsync_timebase_ = timebase;
  vsync_interval_ = interval;
  if (should_check_pending_frames) {
    DCHECK(check_pending_frame_scheduled_);
    check_pending_frame_scheduled_ = false;
    CheckPendingFrames();
  }
}

void GLSurfacePresentationHelper::ScheduleCheckPendingFrames(
    bool align_with_next_vsync) {
  // Always GetVSyncParameters to minimize clock-skew in vsync_timebase_.
  bool vsync_provider_schedules_check = false;
  if (vsync_provider_ &&
      !vsync_provider_->SupportGetVSyncParametersIfAvailable() &&
      !update_vsync_pending_) {
    update_vsync_pending_ = true;
    vsync_provider_schedules_check =
        !check_pending_frame_scheduled_ && !align_with_next_vsync;
    vsync_provider_->GetVSyncParameters(base::BindOnce(
        &GLSurfacePresentationHelper::UpdateVSyncCallback,
        weak_ptr_factory_.GetWeakPtr(), vsync_provider_schedules_check));
  }

  if (check_pending_frame_scheduled_)
    return;
  check_pending_frame_scheduled_ = true;

  if (vsync_provider_schedules_check)
    return;

  if (!align_with_next_vsync) {
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE,
        base::BindOnce(&GLSurfacePresentationHelper::CheckPendingFramesCallback,
                       weak_ptr_factory_.GetWeakPtr()));
    return;
  }

  // If the |vsync_provider_| can not notify us for the next VSync
  // asynchronically, we have to compute the next VSync time and post a delayed
  // task so we can check the VSync later.
#if BUILDFLAG(IS_COBALT)
  base::TimeDelta interval =
      vsync_interval_.is_zero()
          ? (buffered_pacer_ ? buffered_pacer_->EffectiveNominalVSyncInterval()
                             : base::Seconds(1) / 60)
          : vsync_interval_;
  auto now = buffered_pacer_ ? buffered_pacer_->CurrentTimeTicks()
                             : base::TimeTicks::Now();
#else
  base::TimeDelta interval =
      vsync_interval_.is_zero() ? base::Seconds(1) / 60 : vsync_interval_;
  auto now = base::TimeTicks::Now();
#endif  // BUILDFLAG(IS_COBALT)
  auto next_vsync = now.SnappedToNextTick(vsync_timebase_, interval);
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE,
      base::BindOnce(&GLSurfacePresentationHelper::CheckPendingFramesCallback,
                     weak_ptr_factory_.GetWeakPtr()),
      next_vsync - now);
}

}  // namespace gl
