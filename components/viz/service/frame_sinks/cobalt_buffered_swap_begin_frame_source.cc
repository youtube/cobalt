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

#include "components/viz/service/frame_sinks/cobalt_buffered_swap_begin_frame_source.h"

#include <algorithm>
#include <utility>

#include "base/auto_reset.h"
#include "base/check.h"
#include "base/containers/contains.h"
#include "base/functional/bind.h"
#include "base/numerics/safe_conversions.h"

namespace viz {
namespace {

void FilterAndIssueBeginFrame(BeginFrameObserver* observer,
                              const BeginFrameArgs& args) {
  if (args.animate_only && !observer->WantsAnimateOnlyBeginFrames()) {
    return;
  }
  observer->OnBeginFrame(args);
}

bool CheckBeginFrameContinuity(BeginFrameObserver* observer,
                               const BeginFrameArgs& args) {
  const BeginFrameArgs& last_args = observer->LastUsedBeginFrameArgs();
  if (!last_args.IsValid() || (args.frame_time > last_args.frame_time)) {
    DCHECK(!last_args.frame_id.IsNextInSequenceTo(args.frame_id))
        << "current " << args.ToString() << ", last " << last_args.ToString();
    return true;
  }
  return false;
}

base::TimeTicks SnapIntoCushion(base::TimeTicks frame_time,
                                base::TimeTicks now,
                                base::TimeDelta interval,
                                base::TimeDelta max_cushion) {
  if (max_cushion.is_zero()) {
    // Under global throttling below display refresh rate, pre-fill cushion is
    // disabled so the first frame dispatches immediately at |now| (preserving
    // phase alignment for small jitter) without queuing an immediate burst.
    if (now - frame_time >= interval) {
      const int64_t missed_intervals = (now - frame_time) / interval;
      frame_time += missed_intervals * interval;
    }
    return frame_time;
  }
  if (now - frame_time > max_cushion) {
    // The EGL back-buffer cushion drained completely (either after an idle
    // period or a multi-frame stall). Advance by whole VSync intervals back
    // into the [now - max_cushion, now] window so animations reflect real
    // elapsed VSyncs while preserving pre-fill capacity.
    const int64_t missed_intervals =
        (now - max_cushion - frame_time) / interval + 1;
    frame_time += missed_intervals * interval;
  }
  return frame_time;
}

}  // namespace

CobaltBufferedSwapBeginFrameSource::CobaltBufferedSwapBeginFrameSource(
    scoped_refptr<base::SingleThreadTaskRunner> task_runner,
    uint32_t restart_id,
    const base::TickClock* tick_clock)
    : SyntheticBeginFrameSource(restart_id),
      task_runner_(std::move(task_runner)),
      tick_clock_(tick_clock ? tick_clock
                             : base::DefaultTickClock::GetInstance()),
      next_sequence_number_(BeginFrameArgs::kStartingFrameNumber) {
  DCHECK(task_runner_);
  tick_timer_.SetTaskRunner(task_runner_);
}

CobaltBufferedSwapBeginFrameSource::~CobaltBufferedSwapBeginFrameSource() =
    default;

// static
base::TimeDelta
CobaltBufferedSwapBeginFrameSource::SnapMinimumFrameIntervalToVsync(
    base::TimeDelta min_interval,
    base::TimeDelta vsync_interval) {
  if (!min_interval.is_positive() || !vsync_interval.is_positive()) {
    return base::TimeDelta();
  }
  const int refreshes_per_frame =
      base::ClampRound(min_interval / vsync_interval);
  return refreshes_per_frame > 1 ? vsync_interval * refreshes_per_frame
                                 : base::TimeDelta();
}

base::TimeTicks CobaltBufferedSwapBeginFrameSource::CurrentTimeTicks() const {
  return tick_clock_->NowTicks();
}

base::TimeDelta CobaltBufferedSwapBeginFrameSource::ActiveThrottledInterval()
    const {
  if (!global_throttle_interval_.has_value()) {
    return base::TimeDelta();
  }
  const base::TimeDelta raw_vsync =
      vsync_interval_.is_positive() ? vsync_interval_
                                    : BeginFrameArgs::DefaultInterval();
  return SnapMinimumFrameIntervalToVsync(*global_throttle_interval_, raw_vsync);
}

base::TimeDelta CobaltBufferedSwapBeginFrameSource::EffectiveInterval() const {
  const base::TimeDelta raw_interval =
      max_vrr_interval_.value_or(vsync_interval_);
  const base::TimeDelta base_interval =
      raw_interval.is_positive() ? raw_interval
                                 : BeginFrameArgs::DefaultInterval();
  const base::TimeDelta throttled = ActiveThrottledInterval();
  return throttled.is_positive() ? std::max(base_interval, throttled)
                                 : base_interval;
}

base::TimeDelta CobaltBufferedSwapBeginFrameSource::EffectiveMaxCushion()
    const {
  if (ActiveThrottledInterval().is_positive()) {
    return base::TimeDelta();
  }
  return EffectiveInterval() * kMaxBufferedSwapFrames;
}

base::TimeTicks CobaltBufferedSwapBeginFrameSource::ComputeNextFrameTime(
    base::TimeTicks now) const {
  const base::TimeDelta interval = EffectiveInterval();
  const base::TimeDelta max_cushion = EffectiveMaxCushion();
  const base::TimeTicks min_valid_ticks =
      base::TimeTicks() + base::Microseconds(1);

  if (last_frame_time_.is_null()) {
    const base::TimeTicks prefill_origin = now - max_cushion;
    return std::max(min_valid_ticks, prefill_origin);
  }

  const base::TimeTicks next_frame_time =
      SnapIntoCushion(last_frame_time_ + interval, now, interval, max_cushion);
  return std::max(min_valid_ticks, next_frame_time);
}

base::TimeTicks CobaltBufferedSwapBeginFrameSource::ComputeFallbackTickTime(
    base::TimeTicks now) const {
  const base::TimeDelta interval = EffectiveInterval();
  const base::TimeTicks fallback_time =
      last_dispatch_time_.is_null()
          ? now + interval
          : std::max(now, last_dispatch_time_ + interval);
  return std::max(fallback_time, ComputeNextFrameTime(now));
}

bool CobaltBufferedSwapBeginFrameSource::AllSyncObserversReady() const {
  for (BeginFrameObserver* obs : observers_) {
    if (!base::Contains(non_acking_observers_, obs) &&
        !base::Contains(pending_begin_frame_observers_, obs)) {
      return false;
    }
  }
  return true;
}

void CobaltBufferedSwapBeginFrameSource::ReclampArmedTimerIfNeeded() {
  // When the display switches dynamically to a higher refresh rate (for example
  // 24 Hz cinema mode back to 60 Hz), re-clamp an already-armed tick timer so
  // frame dispatch does not stall waiting out the stale lower-frequency slot.
  if (!tick_scheduled_) {
    return;
  }
  const base::TimeTicks now = CurrentTimeTicks();
  if (!waiting_for_all_observers_ && !scheduled_frame_time_.is_null()) {
    const base::TimeTicks recomputed = ComputeNextFrameTime(now);
    if (recomputed < scheduled_frame_time_) {
      scheduled_frame_time_ = recomputed;
      ScheduleTickAt(scheduled_frame_time_);
    }
  } else if (waiting_for_all_observers_ && !fallback_tick_time_.is_null()) {
    const base::TimeTicks recomputed = ComputeFallbackTickTime(now);
    if (recomputed < fallback_tick_time_) {
      fallback_tick_time_ = recomputed;
      ScheduleTickAt(fallback_tick_time_);
    }
  }
}

void CobaltBufferedSwapBeginFrameSource::ScheduleNextTick() {
  if (in_dispatch_) {
    return;
  }
  if (observers_.empty() ||
      (pending_begin_frame_observers_.empty() && !acking_observers_.empty())) {
    waiting_for_all_observers_ = false;
    scheduled_frame_time_ = base::TimeTicks();
    fallback_tick_time_ = base::TimeTicks();
    StopTick();
    return;
  }

  const base::TimeTicks now = CurrentTimeTicks();
  if (!pending_begin_frame_observers_.empty() && AllSyncObserversReady()) {
    if (tick_scheduled_ && !waiting_for_all_observers_ &&
        !scheduled_frame_time_.is_null()) {
      return;
    }
    waiting_for_all_observers_ = false;
    fallback_tick_time_ = base::TimeTicks();
    scheduled_frame_time_ = ComputeNextFrameTime(now);
    ScheduleTickAt(scheduled_frame_time_);
    return;
  }

  // Either at least one observer finished while another has not yet called
  // DidFinishFrame() (for example a newly attached fire-and-forget observer
  // such as viz::FlingSchedulerAndroid or
  // RootCompositorFrameSinkImpl::StandaloneBeginFrameObserver, or a slow acking
  // observer), or only unacked/non-acking observers are registered. Arm a
  // bounded fallback deadline so observers keep advancing at refresh cadence
  // without deadlocking, while giving sibling acking observers up to one
  // interval to synchronize.
  if (tick_scheduled_ && waiting_for_all_observers_) {
    return;
  }
  waiting_for_all_observers_ = true;
  scheduled_frame_time_ = base::TimeTicks();
  fallback_tick_time_ = ComputeFallbackTickTime(now);
  ScheduleTickAt(fallback_tick_time_);
}

void CobaltBufferedSwapBeginFrameSource::ScheduleTickAt(
    base::TimeTicks target_tick_time) {
  const base::TimeTicks now = CurrentTimeTicks();
  tick_scheduled_ = true;
  tick_timer_.Start(
      FROM_HERE, target_tick_time <= now ? base::TimeTicks() : target_tick_time,
      base::BindOnce(&CobaltBufferedSwapBeginFrameSource::OnTimerTick,
                     base::Unretained(this)),
      base::subtle::DelayPolicy::kPrecise);
}

void CobaltBufferedSwapBeginFrameSource::StopTick() {
  tick_timer_.Stop();
  tick_scheduled_ = false;
}

void CobaltBufferedSwapBeginFrameSource::ScheduleTickAtForTesting(
    base::TimeTicks target_tick_time) {
  ScheduleTickAt(target_tick_time);
}

void CobaltBufferedSwapBeginFrameSource::AddObserver(BeginFrameObserver* obs) {
  DCHECK(obs);
  DCHECK(!base::Contains(observers_, obs));

  const bool frame_in_flight = !observers_.empty() && !AllSyncObserversReady();
  observers_.insert(obs);
  obs->OnBeginFrameSourcePausedChanged(false);

  if (frame_in_flight && last_begin_frame_args_.IsValid()) {
    if (CheckBeginFrameContinuity(obs, last_begin_frame_args_)) {
      BeginFrameArgs missed_args = last_begin_frame_args_;
      missed_args.type = BeginFrameArgs::MISSED;
      missed_args.deadline = std::max(missed_args.deadline,
                                      CurrentTimeTicks() + EffectiveInterval());
      FilterAndIssueBeginFrame(obs, missed_args);
      ScheduleNextTick();
      return;
    }
    pending_begin_frame_observers_.insert(obs);
    ScheduleNextTick();
    return;
  }

  pending_begin_frame_observers_.insert(obs);
  ScheduleNextTick();
}

void CobaltBufferedSwapBeginFrameSource::RemoveObserver(
    BeginFrameObserver* obs) {
  DCHECK(obs);
  DCHECK(base::Contains(observers_, obs));
  observers_.erase(obs);
  pending_begin_frame_observers_.erase(obs);
  acking_observers_.erase(obs);
  non_acking_observers_.erase(obs);
  if (observers_.empty()) {
    waiting_for_all_observers_ = false;
    scheduled_frame_time_ = base::TimeTicks();
    fallback_tick_time_ = base::TimeTicks();
    StopTick();
    return;
  }
  ScheduleNextTick();
}

void CobaltBufferedSwapBeginFrameSource::DidFinishFrame(
    BeginFrameObserver* obs) {
  if (!base::Contains(observers_, obs)) {
    return;
  }
  non_acking_observers_.erase(obs);
  acking_observers_.insert(obs);
  pending_begin_frame_observers_.insert(obs);
  ScheduleNextTick();
}

void CobaltBufferedSwapBeginFrameSource::OnGpuNoLongerBusy() {
  ScheduleNextTick();
}

void CobaltBufferedSwapBeginFrameSource::OnUpdateVSyncParameters(
    base::TimeTicks timebase,
    base::TimeDelta interval) {
  if (interval.is_zero()) {
    interval = BeginFrameArgs::DefaultInterval();
  }
  vsync_interval_ = interval;
  ReclampArmedTimerIfNeeded();
}

void CobaltBufferedSwapBeginFrameSource::SetMaxVrrInterval(
    const std::optional<base::TimeDelta>& max_vrr_interval) {
  DCHECK(!max_vrr_interval.has_value() || max_vrr_interval->is_positive());
  max_vrr_interval_ = max_vrr_interval;
  ReclampArmedTimerIfNeeded();
}

void CobaltBufferedSwapBeginFrameSource::SetGlobalThrottleInterval(
    const std::optional<base::TimeDelta>& global_throttle_interval) {
  DCHECK(!global_throttle_interval.has_value() ||
         !global_throttle_interval->is_negative());
  global_throttle_interval_ =
      global_throttle_interval && global_throttle_interval->is_positive()
          ? global_throttle_interval
          : std::nullopt;
  if (!tick_scheduled_) {
    return;
  }
  const base::TimeTicks now = CurrentTimeTicks();
  if (!waiting_for_all_observers_ && !scheduled_frame_time_.is_null()) {
    scheduled_frame_time_ = ComputeNextFrameTime(now);
    ScheduleTickAt(scheduled_frame_time_);
  } else if (waiting_for_all_observers_ && !fallback_tick_time_.is_null()) {
    fallback_tick_time_ = ComputeFallbackTickTime(now);
    ScheduleTickAt(fallback_tick_time_);
  }
}

void CobaltBufferedSwapBeginFrameSource::OnTimerTick() {
  if (!tick_scheduled_) {
    return;
  }
  tick_scheduled_ = false;
  const bool was_waiting_for_all_observers = waiting_for_all_observers_;
  waiting_for_all_observers_ = false;
  fallback_tick_time_ = base::TimeTicks();

  if (observers_.empty()) {
    scheduled_frame_time_ = base::TimeTicks();
    return;
  }
  if (pending_begin_frame_observers_.empty() &&
      (!was_waiting_for_all_observers || !acking_observers_.empty())) {
    scheduled_frame_time_ = base::TimeTicks();
    if (acking_observers_.empty()) {
      ScheduleNextTick();
    }
    return;
  }
  if (!was_waiting_for_all_observers && !AllSyncObserversReady()) {
    scheduled_frame_time_ = base::TimeTicks();
    ScheduleNextTick();
    return;
  }
  if (RequestCallbackOnGpuAvailable()) {
    scheduled_frame_time_ = base::TimeTicks();
    return;
  }

  const base::TimeTicks now = CurrentTimeTicks();
  base::TimeTicks frame_time = scheduled_frame_time_.is_null()
                                   ? ComputeNextFrameTime(now)
                                   : scheduled_frame_time_;
  // Re-check against |now| in case the task woke up late after a long stall or
  // slightly early before |scheduled_frame_time_|.
  if (frame_time > now) {
    scheduled_frame_time_ = frame_time;
    ScheduleTickAt(frame_time);
    return;
  }
  const base::TimeDelta interval = EffectiveInterval();
  frame_time =
      SnapIntoCushion(frame_time, now, interval, EffectiveMaxCushion());

  scheduled_frame_time_ = base::TimeTicks();
  last_frame_time_ = frame_time;
  last_dispatch_time_ = now;
  const base::TimeTicks deadline = std::max(now, frame_time) + interval;
  BeginFrameArgs args = BeginFrameArgs::Create(
      BEGINFRAME_FROM_HERE, source_id(), next_sequence_number_++, frame_time,
      deadline, interval, BeginFrameArgs::NORMAL);
  last_begin_frame_args_ = args;

  base::flat_set<raw_ptr<BeginFrameObserver, CtnExperimental>>
      dispatch_observers;
  dispatch_observers.swap(pending_begin_frame_observers_);
  if (was_waiting_for_all_observers) {
    for (BeginFrameObserver* obs : observers_) {
      if (!base::Contains(dispatch_observers, obs) &&
          !base::Contains(acking_observers_, obs)) {
        // A newly attached acking observer that stalls past one fallback tick
        // is classified here temporarily and self-heals on its first ack.
        non_acking_observers_.insert(obs);
      }
    }
  }
  for (BeginFrameObserver* obs : non_acking_observers_) {
    if (base::Contains(observers_, obs) &&
        CheckBeginFrameContinuity(obs, args)) {
      dispatch_observers.insert(obs);
    }
  }
  {
    base::AutoReset<bool> in_dispatch(&in_dispatch_, true);
    for (BeginFrameObserver* obs : dispatch_observers) {
      if (base::Contains(observers_, obs)) {
        FilterAndIssueBeginFrame(obs, args);
      }
    }
  }
  ScheduleNextTick();
}

}  // namespace viz
