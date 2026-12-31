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

#ifndef UI_GL_COBALT_BUFFERED_PRESENTATION_PACER_H_
#define UI_GL_COBALT_BUFFERED_PRESENTATION_PACER_H_

#include <cstdint>

#include "base/containers/circular_deque.h"
#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/scoped_refptr.h"
#include "base/task/single_thread_task_runner.h"
#include "base/time/default_tick_clock.h"
#include "base/time/tick_clock.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "ui/gl/gl_export.h"

namespace gl {

// Paces PresentationFeedback timestamps onto monotonic FIFO VSync slots for
// multi-buffered EGL window surfaces that lack hardware presentation
// timestamps (EGL_ANDROID_get_frame_timestamps) and a gfx::VSyncProvider.
//
// Lifetime and ownership:
// Owned via std::unique_ptr by GLSurfacePresentationHelper on the GPU thread
// when features::kCobaltBufferedSwapPacing is enabled; null when disabled or
// when hardware EGL timestamps are supported.
//
// Threading model:
// Single-threaded; all methods must be called on the GPU sequence owning
// GLSurfacePresentationHelper.
class GL_EXPORT CobaltBufferedPresentationPacer {
 public:
  // Maximum number of pre-buffered frames held ahead of scanout. Must match
  // viz::CobaltBufferedSwapBeginFrameSource::kMaxBufferedSwapFrames and the
  // pending-swap limit reported by NativeViewGLSurfaceEGL.
  static constexpr int64_t kMaxBufferedSwapFrames = 2;

  CobaltBufferedPresentationPacer();
  CobaltBufferedPresentationPacer(const CobaltBufferedPresentationPacer&) =
      delete;
  CobaltBufferedPresentationPacer& operator=(
      const CobaltBufferedPresentationPacer&) = delete;
  ~CobaltBufferedPresentationPacer();

  // Sets an authoritative display VSync interval reported by the platform
  // (e.g., Android Display refresh rate). When positive, takes precedence over
  // the blocking-swap cadence estimator.
  void SetAuthoritativeVSyncInterval(base::TimeDelta interval);

  // Sets the EGL swap interval (refreshes per swap) used while VSync is
  // enabled so initial nominal pacing and estimated hardware VSync intervals
  // scale proportionally when swap interval >= 2.
  void SetSwapInterval(int swap_interval);

  // Records a successful SwapBuffers ACK timestamp and GPU thread busy time
  // (from begin paint / pre-swap to swap completion) to estimate display
  // cadence when no authoritative display VSync interval has been supplied.
  void ObserveSwapAck(base::TimeTicks swap_ack_time,
                      base::TimeDelta gpu_busy_time);

  // Resets dynamic swap/presentation tracking when the GL context changes.
  // Preserves any authoritative display VSync interval.
  void ResetOnMakeCurrent();

  // Evaluates whether a frame that completed GPU work at |gpu_done_ts| should
  // be presented now or deferred until its next FIFO VSync slot.
  // Returns true if the frame must be deferred (setting |*out_defer_until| to
  // the target slot time). Returns false if ready to present immediately
  // (populating |*out_timestamp|, |*out_interval|, and |*out_writes_done|).
  bool EvaluateOrDeferPresentation(base::TimeTicks gpu_done_ts,
                                   base::TimeTicks* out_timestamp,
                                   base::TimeDelta* out_interval,
                                   base::TimeTicks* out_writes_done,
                                   base::TimeTicks* out_defer_until);

  // Schedules |callback| to run at |target_time| if no deferred check is
  // currently pending.
  void ScheduleDeferredCheck(base::TimeTicks target_time,
                             base::OnceClosure callback);

  // Cancels any pending deferred check callback or timer.
  void CancelDeferredCheck();

  bool IsDeferredCheckRunning() const;

  base::TimeTicks CurrentTimeTicks() const;
  base::TimeDelta EffectiveNominalVSyncInterval() const;

  // Injects a matching tick clock and task runner for unit tests (e.g.,
  // TestMockTimeTaskRunner) so tests exercise |deferred_presentation_timer_|
  // directly without colliding with GlTestSuite's global TaskEnvironment.
  void SetClockAndTaskRunnerForTesting(
      const base::TickClock* tick_clock,
      scoped_refptr<base::SingleThreadTaskRunner> task_runner);
  base::TimeTicks deferred_target_time_for_testing() const {
    return deferred_target_time_;
  }

 private:
  void OnDeferredCheckFired();
  void ReclampDeferredCheckIfNeeded();

  raw_ptr<const base::TickClock> tick_clock_ =
      base::DefaultTickClock::GetInstance();
  scoped_refptr<base::SingleThreadTaskRunner> task_runner_;
  base::TimeDelta authoritative_vsync_interval_;
  int swap_interval_ = 1;
  base::TimeTicks last_swap_ack_time_;
  base::TimeTicks last_blocking_swap_ack_time_;
  int consecutive_fast_swaps_ = 0;
  base::circular_deque<base::TimeDelta> recent_swap_deltas_;
  base::circular_deque<base::TimeDelta> recent_unsupported_deltas_;
  base::TimeDelta estimated_vsync_interval_;
  bool cadence_unsupported_ = false;
  base::TimeTicks last_presented_timestamp_;
  base::TimeTicks deferred_target_time_;
  base::OnceClosure deferred_callback_;
  base::DeadlineTimer deferred_presentation_timer_;
};

}  // namespace gl

#endif  // UI_GL_COBALT_BUFFERED_PRESENTATION_PACER_H_
