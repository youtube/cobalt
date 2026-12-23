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

constexpr size_t kCadenceWindowSize = 16;
constexpr base::TimeDelta kMinBlockingInterval = base::Microseconds(15200);
constexpr base::TimeDelta kMaxBlockingInterval = base::Microseconds(21500);
constexpr base::TimeDelta kMinSteadyCadenceInterval = base::Milliseconds(4);
constexpr base::TimeDelta kMaxSteadyCadenceInterval = base::Milliseconds(50);
constexpr base::TimeDelta kMaxAllowedSpread = base::Milliseconds(2);
constexpr base::TimeDelta k50HzThreshold = base::Microseconds(18350);

std::optional<base::TimeDelta> TryComputeSteadyMedian(
    const base::circular_deque<base::TimeDelta>& deltas) {
  if (deltas.size() != kCadenceWindowSize) {
    return std::nullopt;
  }
  std::array<base::TimeDelta, kCadenceWindowSize> sorted;
  std::copy(deltas.begin(), deltas.end(), sorted.begin());
  std::sort(sorted.begin(), sorted.end());
  if (sorted.back() - sorted.front() > kMaxAllowedSpread) {
    return std::nullopt;
  }
  return sorted[kCadenceWindowSize / 2];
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
    recent_swap_deltas_.clear();
    recent_unsupported_deltas_.clear();
    cadence_unsupported_ = false;
  }
  if (IsDeferredCheckRunning() && !last_presented_timestamp_.is_null() &&
      deferred_callback_) {
    const base::TimeTicks new_target =
        last_presented_timestamp_ + EffectiveNominalVSyncInterval();
    if (new_target < deferred_target_time_) {
      base::OnceClosure callback = std::move(deferred_callback_);
      CancelDeferredCheck();
      ScheduleDeferredCheck(new_target, std::move(callback));
    }
  }
}

void CobaltBufferedPresentationPacer::ObserveSwapAck(
    base::TimeTicks swap_ack_time) {
  if (!authoritative_vsync_interval_.is_zero()) {
    return;
  }

  if (!last_swap_ack_time_.is_null()) {
    const base::TimeDelta swap_delta = swap_ack_time - last_swap_ack_time_;
    if (swap_delta >= kMinBlockingInterval &&
        swap_delta <= kMaxBlockingInterval) {
      recent_unsupported_deltas_.clear();
      recent_swap_deltas_.push_back(swap_delta);
      if (recent_swap_deltas_.size() > kCadenceWindowSize) {
        recent_swap_deltas_.pop_front();
      }
      if (const std::optional<base::TimeDelta> median =
              TryComputeSteadyMedian(recent_swap_deltas_)) {
        cadence_unsupported_ = false;
        estimated_vsync_interval_ = (*median >= k50HzThreshold)
                                        ? base::Milliseconds(20)
                                        : (base::Seconds(1) / 60);
      }
    } else if (swap_delta >= kMinSteadyCadenceInterval &&
               swap_delta <= kMaxSteadyCadenceInterval) {
      // A steady blocking swap cadence outside [50, 60] Hz (for example 24/25/
      // 30 Hz output or swap-interval >= 2) would be mispaced at 60 Hz without
      // an authoritative display interval. Disable deferral until cadence
      // returns to 50/60 Hz or an authoritative interval is supplied.
      recent_swap_deltas_.clear();
      recent_unsupported_deltas_.push_back(swap_delta);
      if (recent_unsupported_deltas_.size() > kCadenceWindowSize) {
        recent_unsupported_deltas_.pop_front();
      }
      if (TryComputeSteadyMedian(recent_unsupported_deltas_).has_value()) {
        cadence_unsupported_ = true;
        estimated_vsync_interval_ = base::TimeDelta();
        last_presented_timestamp_ = base::TimeTicks();
        CancelDeferredCheck();
      }
    } else {
      recent_swap_deltas_.clear();
      recent_unsupported_deltas_.clear();
    }
  }
  last_swap_ack_time_ = swap_ack_time;
}

void CobaltBufferedPresentationPacer::ResetOnMakeCurrent() {
  CancelDeferredCheck();
  last_swap_ack_time_ = base::TimeTicks();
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
    return authoritative_vsync_interval_;
  }
  if (!estimated_vsync_interval_.is_zero()) {
    return estimated_vsync_interval_;
  }
  return base::Seconds(1) / 60;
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
