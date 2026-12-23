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

#ifndef COMPONENTS_VIZ_SERVICE_FRAME_SINKS_COBALT_BUFFERED_SWAP_BEGIN_FRAME_SOURCE_H_
#define COMPONENTS_VIZ_SERVICE_FRAME_SINKS_COBALT_BUFFERED_SWAP_BEGIN_FRAME_SOURCE_H_

#include <cstdint>
#include <optional>

#include "base/containers/flat_set.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/scoped_refptr.h"
#include "base/task/single_thread_task_runner.h"
#include "base/time/default_tick_clock.h"
#include "base/time/tick_clock.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "components/viz/common/frame_sinks/begin_frame_args.h"
#include "components/viz/common/frame_sinks/begin_frame_source.h"
#include "components/viz/service/viz_service_export.h"

namespace viz {

// Paces BeginFrame dispatches off prior-frame completion to keep up to
// |kMaxBufferedSwapFrames| back buffers pre-filled in a multi-buffered EGL
// window surface while advancing |BeginFrameArgs::frame_time| in uniform VSync
// steps within the past-anchored window [Now() - N * interval, Now()].
//
// Lifetime and ownership:
// Owned by RootCompositorFrameSinkImpl on the Viz compositor thread for the
// lifetime of the root frame sink (or instantiated directly on a single test
// runner in unit tests).
//
// Threading model:
// Single-threaded; all methods must be called on the sequence bound to
// |task_runner_|.
class VIZ_SERVICE_EXPORT CobaltBufferedSwapBeginFrameSource
    : public SyntheticBeginFrameSource {
 public:
  static constexpr int64_t kMaxBufferedSwapFrames = 2;

  // |tick_clock| must match the clock used by |task_runner| (e.g.,
  // TestMockTimeTaskRunner::GetMockTickClock() in unit tests).
  CobaltBufferedSwapBeginFrameSource(
      scoped_refptr<base::SingleThreadTaskRunner> task_runner,
      uint32_t restart_id,
      const base::TickClock* tick_clock =
          base::DefaultTickClock::GetInstance());

  CobaltBufferedSwapBeginFrameSource(
      const CobaltBufferedSwapBeginFrameSource&) = delete;
  CobaltBufferedSwapBeginFrameSource& operator=(
      const CobaltBufferedSwapBeginFrameSource&) = delete;

  ~CobaltBufferedSwapBeginFrameSource() override;

  // BeginFrameSource implementation.
  void AddObserver(BeginFrameObserver* obs) override;
  void RemoveObserver(BeginFrameObserver* obs) override;
  void DidFinishFrame(BeginFrameObserver* obs) override;
  void OnGpuNoLongerBusy() override;

  // SyntheticBeginFrameSource implementation.
  void OnUpdateVSyncParameters(base::TimeTicks timebase,
                               base::TimeDelta interval) override;
  void SetMaxVrrInterval(
      const std::optional<base::TimeDelta>& max_vrr_interval) override;

  // Snaps a platform minimum frame interval to whole display VSync multiples,
  // returning zero if one frame per refresh is already at or below the cap.
  static base::TimeDelta SnapMinimumFrameIntervalToVsync(
      base::TimeDelta min_interval,
      base::TimeDelta vsync_interval);

  // Applies or clears the global frame-sink throttling interval so buffered
  // swaps snap to the active display VSync and do not pre-fill bursts after
  // idle when throttled below display refresh rate.
  void SetGlobalThrottleInterval(
      const std::optional<base::TimeDelta>& global_throttle_interval);

  void ScheduleTickAtForTesting(base::TimeTicks target_tick_time);

 private:
  base::TimeTicks CurrentTimeTicks() const;
  base::TimeDelta ActiveThrottledInterval() const;
  base::TimeDelta EffectiveInterval() const;
  base::TimeDelta EffectiveMaxCushion() const;
  base::TimeTicks ComputeNextFrameTime(base::TimeTicks now) const;
  base::TimeTicks ComputeFallbackTickTime(base::TimeTicks now) const;
  bool AllSyncObserversReady() const;
  void ReclampArmedTimerIfNeeded();
  void ScheduleNextTick();
  void ScheduleTickAt(base::TimeTicks target_tick_time);
  void StopTick();
  void OnTimerTick();

  scoped_refptr<base::SingleThreadTaskRunner> task_runner_;
  raw_ptr<const base::TickClock> tick_clock_;
  base::DeadlineTimer tick_timer_;
  bool tick_scheduled_ = false;
  bool in_dispatch_ = false;
  base::flat_set<raw_ptr<BeginFrameObserver, CtnExperimental>> observers_;
  base::flat_set<raw_ptr<BeginFrameObserver, CtnExperimental>>
      pending_begin_frame_observers_;
  base::flat_set<raw_ptr<BeginFrameObserver, CtnExperimental>>
      acking_observers_;
  base::flat_set<raw_ptr<BeginFrameObserver, CtnExperimental>>
      non_acking_observers_;
  uint64_t next_sequence_number_;
  base::TimeDelta vsync_interval_ = BeginFrameArgs::DefaultInterval();
  std::optional<base::TimeDelta> max_vrr_interval_ = std::nullopt;
  std::optional<base::TimeDelta> global_throttle_interval_ = std::nullopt;
  base::TimeTicks last_frame_time_;
  base::TimeTicks last_dispatch_time_;
  base::TimeTicks scheduled_frame_time_;
  base::TimeTicks fallback_tick_time_;
  bool waiting_for_all_observers_ = false;
  BeginFrameArgs last_begin_frame_args_;
};

}  // namespace viz

#endif  // COMPONENTS_VIZ_SERVICE_FRAME_SINKS_COBALT_BUFFERED_SWAP_BEGIN_FRAME_SOURCE_H_
