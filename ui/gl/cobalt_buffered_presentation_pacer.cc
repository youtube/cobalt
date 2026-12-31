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

#include "ui/gl/cobalt_buffered_presentation_pacer.h"

#include <algorithm>
#include <array>
#include <optional>
#include <utility>

#include "base/functional/bind.h"
#include "base/task/single_thread_task_runner.h"

namespace gl {
namespace {

constexpr size_t kCadenceWindowSize = 8;
constexpr base::TimeDelta kMinBlockingInterval = base::Microseconds(15200);
constexpr base::TimeDelta kMaxBlockingInterval = base::Microseconds(48000);
constexpr base::TimeDelta kMinSteadyCadenceInterval = base::Milliseconds(4);
constexpr base::TimeDelta kMaxSteadyCadenceInterval = base::Milliseconds(100);
constexpr base::TimeDelta kMaxAllowedSpread = base::Milliseconds(2);
constexpr int64_t kMinBackpressureBusyPercent = 55;

std::optional<base::TimeDelta> TryComputeSteadyCadence(
    const base::circular_deque<base::TimeDelta>& deltas) {
  if (deltas.size() != kCadenceWindowSize) {
    return std::nullopt;
  }
  std::array<base::TimeDelta, kCadenceWindowSize> sorted;
  std::copy(deltas.begin(), deltas.end(), sorted.begin());
  std::sort(sorted.begin(), sorted.end());
  // Average the middle 6 of 8 samples (dropping the single lowest and highest
  // outliers) so transient scheduling or driver wakeup jitter cancels across the
  // burst while separating 60/50/48 Hz (< 25 ms, tight 2 ms spread) from
  // 30/25/24 Hz (>= 25 ms, proportional 25% spread on Mali/Westeros).
  base::TimeDelta trimmed_sum;
  for (size_t i = 1; i < kCadenceWindowSize - 1; ++i) {
    trimmed_sum += sorted[i];
  }
  const base::TimeDelta trimmed_mean = trimmed_sum / (kCadenceWindowSize - 2);
  const base::TimeDelta max_spread =
      trimmed_mean < base::Milliseconds(25) ? kMaxAllowedSpread
                                            : trimmed_mean / 4;
  if (sorted[kCadenceWindowSize - 2] - sorted[1] > max_spread) {
    return std::nullopt;
  }
  return trimmed_mean;
}

base::TimeDelta SnapToStandardVSyncInterval(base::TimeDelta per_vsync_median) {
  constexpr base::TimeDelta k60vs50Midpoint = base::Microseconds(18350);
  constexpr base::TimeDelta k50vs48Midpoint = base::Microseconds(20417);
  constexpr base::TimeDelta k48vs30Midpoint = base::Microseconds(27083);
  constexpr base::TimeDelta k30vs25Midpoint = base::Microseconds(36683);
  constexpr base::TimeDelta k25vs24Midpoint = base::Microseconds(40833);

  if (per_vsync_median < k60vs50Midpoint) {
    return base::Seconds(1) / 60;
  }
  if (per_vsync_median <= k50vs48Midpoint) {
    return base::Milliseconds(20);
  }
  if (per_vsync_median <= k48vs30Midpoint) {
    return base::Seconds(1) / 48;
  }
  if (per_vsync_median <= k30vs25Midpoint) {
    return base::Seconds(1) / 30;
  }
  if (per_vsync_median <= k25vs24Midpoint) {
    return base::Milliseconds(40);
  }
  return base::Seconds(1) / 24;
}

}  // namespace

CobaltBufferedPresentationPacer::CobaltBufferedPresentationPacer() = default;

CobaltBufferedPresentationPacer::~CobaltBufferedPresentationPacer() {
  CancelDeferredCheck();
}

void CobaltBufferedPresentationPacer::SetAuthoritativeVSyncInterval(
    base::TimeDelta interval) {
  authoritative_vsync_interval_ =
      interval.is_positive() ? interval : base::TimeDelta();
  if (!authoritative_vsync_interval_.is_zero()) {
    last_blocking_swap_ack_time_ = base::TimeTicks();
    consecutive_fast_swaps_ = 0;
    recent_swap_deltas_.clear();
    recent_unsupported_deltas_.clear();
    cadence_unsupported_ = false;
  }
  ReclampDeferredCheckIfNeeded();
}

void CobaltBufferedPresentationPacer::SetSwapInterval(int swap_interval) {
  const int clamped = std::max(1, swap_interval);
  if (swap_interval_ == clamped) {
    return;
  }
  swap_interval_ = clamped;
  last_blocking_swap_ack_time_ = base::TimeTicks();
  consecutive_fast_swaps_ = 0;
  recent_swap_deltas_.clear();
  recent_unsupported_deltas_.clear();
  estimated_vsync_interval_ = base::TimeDelta();
  cadence_unsupported_ = false;
  ReclampDeferredCheckIfNeeded();
}

void CobaltBufferedPresentationPacer::ObserveSwapAck(
    base::TimeTicks swap_ack_time,
    base::TimeDelta gpu_busy_time) {
  if (!authoritative_vsync_interval_.is_zero()) {
    return;
  }

  if (!last_swap_ack_time_.is_null()) {
    const base::TimeDelta inter_swap_delta =
        swap_ack_time - last_swap_ack_time_;
    const base::TimeDelta per_vsync_inter_swap =
        inter_swap_delta / swap_interval_;
    // Only sample intervals where the GPU thread spent most of the inter-swap
    // period blocked in draw/dequeueBuffer or eglSwapBuffers. That separates
    // true hardware VSync back-pressure (24-60 Hz) from source-limited overlays
    // (such as 30 fps video+UI on a 60 Hz TV) and idle gaps without discarding
    // valid samples already collected during brief navigation bursts.
    const bool in_cadence_range =
        inter_swap_delta >= kMinSteadyCadenceInterval &&
        inter_swap_delta <= kMaxSteadyCadenceInterval * swap_interval_;
    const bool is_backpressured =
        in_cadence_range && gpu_busy_time.is_positive() &&
        gpu_busy_time.InMicroseconds() * 100 >=
            inter_swap_delta.InMicroseconds() * kMinBackpressureBusyPercent;

    if (per_vsync_inter_swap < kMinBlockingInterval) {
      // On 24/25/30 Hz multi-buffered Wayland-EGL surfaces, two swaps can finish
      // ~8-14 ms apart after a VSync release. Preserve the preceding VSync
      // anchor across a single fast swap so the next stalled swap measures the
      // full hardware VSync period, while clearing on >= 2 consecutive fast
      // swaps so high-refresh displays (90/120 Hz) still record unsupported
      // fast cadences accurately.
      ++consecutive_fast_swaps_;
      if (consecutive_fast_swaps_ >= 2) {
        last_blocking_swap_ack_time_ = base::TimeTicks();
      }
      if (is_backpressured) {
        recent_unsupported_deltas_.push_back(per_vsync_inter_swap);
        if (recent_unsupported_deltas_.size() > kCadenceWindowSize) {
          recent_unsupported_deltas_.pop_front();
        }
        if (TryComputeSteadyCadence(recent_unsupported_deltas_).has_value()) {
          recent_swap_deltas_.clear();
          cadence_unsupported_ = true;
          estimated_vsync_interval_ = base::TimeDelta();
          last_presented_timestamp_ = base::TimeTicks();
          CancelDeferredCheck();
        }
      }
    } else if (is_backpressured) {
      const base::TimeDelta blocking_delta =
          last_blocking_swap_ack_time_.is_null()
              ? inter_swap_delta
              : (swap_ack_time - last_blocking_swap_ack_time_);
      const base::TimeDelta per_vsync_delta = blocking_delta / swap_interval_;
      consecutive_fast_swaps_ = 0;
      last_blocking_swap_ack_time_ = swap_ack_time;
      if (per_vsync_delta >= kMinBlockingInterval &&
          per_vsync_delta <= kMaxBlockingInterval) {
        recent_unsupported_deltas_.clear();
        recent_swap_deltas_.push_back(per_vsync_delta);
        if (recent_swap_deltas_.size() > kCadenceWindowSize) {
          recent_swap_deltas_.pop_front();
        }
        if (const std::optional<base::TimeDelta> cadence =
                TryComputeSteadyCadence(recent_swap_deltas_)) {
          cadence_unsupported_ = false;
          estimated_vsync_interval_ =
              SnapToStandardVSyncInterval(*cadence) * swap_interval_;
          ReclampDeferredCheckIfNeeded();
        }
      } else if (per_vsync_delta > kMaxBlockingInterval &&
                 per_vsync_delta <= kMaxSteadyCadenceInterval) {
        recent_unsupported_deltas_.push_back(per_vsync_delta);
        if (recent_unsupported_deltas_.size() > kCadenceWindowSize) {
          recent_unsupported_deltas_.pop_front();
        }
        if (TryComputeSteadyCadence(recent_unsupported_deltas_).has_value()) {
          recent_swap_deltas_.clear();
          cadence_unsupported_ = true;
          estimated_vsync_interval_ = base::TimeDelta();
          last_presented_timestamp_ = base::TimeTicks();
          CancelDeferredCheck();
        }
      }
    } else {
      consecutive_fast_swaps_ = 0;
      // If the very first post-idle frame blocked directly on VSync for a full
      // blocking period despite a preceding idle gap, anchor it for the next
      // VSync without pushing the idle gap as a delta. Otherwise reset.
      if (gpu_busy_time >= kMinBlockingInterval * swap_interval_ &&
          inter_swap_delta <= kMaxSteadyCadenceInterval * swap_interval_) {
        last_blocking_swap_ack_time_ = swap_ack_time;
      } else {
        last_blocking_swap_ack_time_ = base::TimeTicks();
      }
    }
  }
  last_swap_ack_time_ = swap_ack_time;
}

void CobaltBufferedPresentationPacer::ResetOnMakeCurrent() {
  CancelDeferredCheck();
  last_swap_ack_time_ = base::TimeTicks();
  last_blocking_swap_ack_time_ = base::TimeTicks();
  consecutive_fast_swaps_ = 0;
  recent_swap_deltas_.clear();
  recent_unsupported_deltas_.clear();
  estimated_vsync_interval_ = base::TimeDelta();
  cadence_unsupported_ = false;
  last_presented_timestamp_ = base::TimeTicks();
}

bool CobaltBufferedPresentationPacer::EvaluateOrDeferPresentation(
    base::TimeTicks gpu_done_ts,
    base::TimeTicks* out_timestamp,
    base::TimeDelta* out_interval,
    base::TimeTicks* out_writes_done,
    base::TimeTicks* out_defer_until) {
  *out_writes_done = gpu_done_ts;
  if (cadence_unsupported_) {
    *out_timestamp = gpu_done_ts;
    *out_interval = base::TimeDelta();
    last_presented_timestamp_ = base::TimeTicks();
    return false;
  }

  const base::TimeDelta nominal_interval = EffectiveNominalVSyncInterval();
  const base::TimeDelta max_cushion = nominal_interval * kMaxBufferedSwapFrames;
  base::TimeTicks presented_ts = gpu_done_ts;

  if (!last_presented_timestamp_.is_null()) {
    const base::TimeTicks next_slot =
        last_presented_timestamp_ + nominal_interval;
    if (gpu_done_ts < next_slot) {
      const base::TimeTicks now = CurrentTimeTicks();
      if (next_slot > now && next_slot - now <= max_cushion) {
        *out_defer_until = next_slot;
        return true;
      }
      if (next_slot <= now) {
        presented_ts = next_slot;
      } else {
        presented_ts = std::max(gpu_done_ts, last_presented_timestamp_);
      }
    }
  }

  *out_timestamp = presented_ts;
  *out_interval = nominal_interval;
  last_presented_timestamp_ = presented_ts;
  return false;
}

void CobaltBufferedPresentationPacer::ScheduleDeferredCheck(
    base::TimeTicks target_time,
    base::OnceClosure callback) {
  if (IsDeferredCheckRunning()) {
    return;
  }
  deferred_target_time_ = target_time;
  deferred_callback_ = std::move(callback);
  const base::TimeTicks now = CurrentTimeTicks();
  deferred_presentation_timer_.SetTaskRunner(
      task_runner_ ? task_runner_
                   : base::SingleThreadTaskRunner::GetCurrentDefault());
  deferred_presentation_timer_.Start(
      FROM_HERE, target_time <= now ? base::TimeTicks() : target_time,
      base::BindOnce(&CobaltBufferedPresentationPacer::OnDeferredCheckFired,
                     base::Unretained(this)),
      base::subtle::DelayPolicy::kPrecise);
}

void CobaltBufferedPresentationPacer::CancelDeferredCheck() {
  deferred_presentation_timer_.Stop();
  deferred_target_time_ = base::TimeTicks();
  deferred_callback_.Reset();
}

bool CobaltBufferedPresentationPacer::IsDeferredCheckRunning() const {
  return deferred_presentation_timer_.IsRunning();
}

base::TimeTicks CobaltBufferedPresentationPacer::CurrentTimeTicks() const {
  return tick_clock_->NowTicks();
}

base::TimeDelta CobaltBufferedPresentationPacer::EffectiveNominalVSyncInterval()
    const {
  if (!authoritative_vsync_interval_.is_zero()) {
    return authoritative_vsync_interval_ * swap_interval_;
  }
  if (!estimated_vsync_interval_.is_zero()) {
    return estimated_vsync_interval_;
  }
  return (base::Seconds(1) / 60) * swap_interval_;
}

void CobaltBufferedPresentationPacer::ReclampDeferredCheckIfNeeded() {
  if (!IsDeferredCheckRunning() || last_presented_timestamp_.is_null() ||
      !deferred_callback_) {
    return;
  }
  const base::TimeTicks new_target =
      last_presented_timestamp_ + EffectiveNominalVSyncInterval();
  if (new_target < deferred_target_time_) {
    base::OnceClosure callback = std::move(deferred_callback_);
    CancelDeferredCheck();
    ScheduleDeferredCheck(new_target, std::move(callback));
  }
}

void CobaltBufferedPresentationPacer::SetClockAndTaskRunnerForTesting(
    const base::TickClock* tick_clock,
    scoped_refptr<base::SingleThreadTaskRunner> task_runner) {
  CancelDeferredCheck();
  tick_clock_ = tick_clock ? tick_clock : base::DefaultTickClock::GetInstance();
  task_runner_ = std::move(task_runner);
}

void CobaltBufferedPresentationPacer::OnDeferredCheckFired() {
  deferred_target_time_ = base::TimeTicks();
  base::OnceClosure callback = std::move(deferred_callback_);
  if (callback) {
    std::move(callback).Run();
  }
}

}  // namespace gl
