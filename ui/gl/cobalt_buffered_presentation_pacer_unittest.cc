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

#include "base/memory/scoped_refptr.h"
#include "base/test/bind.h"
#include "base/test/test_mock_time_task_runner.h"
#include "base/time/time.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace gl {
namespace {

scoped_refptr<base::TestMockTimeTaskRunner> CreateMockRunner(
    base::TimeDelta initial_offset) {
  auto runner = base::MakeRefCounted<base::TestMockTimeTaskRunner>(
      base::TestMockTimeTaskRunner::Type::kStandalone);
  runner->AdvanceMockTickClock(initial_offset);
  return runner;
}

// Verifies the TV playback and UI animation journey on a multi-buffered EGL
// surface without hardware timestamps: fast pre-buffered frames defer to their
// monotonic FIFO VSync slots while preserving GPU writes_done timestamps, and
// genuine multi-VSync stalls report the real underrun timestamp.
TEST(CobaltBufferedPresentationPacerTest,
     SpacesFramesOntoFIFOVSyncSlotsAndPreservesWritesDone) {
  auto runner = CreateMockRunner(base::Seconds(1));
  const base::TimeTicks origin = runner->NowTicks();
  constexpr base::TimeDelta kVSync = base::Seconds(1) / 60;

  CobaltBufferedPresentationPacer pacer;
  pacer.SetClockAndTaskRunnerForTesting(runner->GetMockTickClock(), runner);

  base::TimeTicks ts;
  base::TimeDelta interval;
  base::TimeTicks writes_done;
  base::TimeTicks defer_until;

  // Frame 1 at t = 1000 ms presents immediately.
  EXPECT_FALSE(pacer.EvaluateOrDeferPresentation(origin, &ts, &interval,
                                                 &writes_done, &defer_until));
  EXPECT_EQ(origin, ts);
  EXPECT_EQ(origin, writes_done);
  EXPECT_EQ(kVSync, interval);

  // Frame 2 finishes 6 ms later, ahead of its FIFO slot at origin + kVSync.
  runner->AdvanceMockTickClock(base::Milliseconds(6));
  const base::TimeTicks frame2_gpu_done = runner->NowTicks();
  EXPECT_TRUE(pacer.EvaluateOrDeferPresentation(frame2_gpu_done, &ts, &interval,
                                                &writes_done, &defer_until));
  EXPECT_EQ(origin + kVSync, defer_until);

  // Once the clock reaches the FIFO slot, Frame 2 presents at next_slot while
  // preserving the earlier GPU writes_done timestamp.
  runner->AdvanceMockTickClock((origin + kVSync) - runner->NowTicks());
  EXPECT_FALSE(pacer.EvaluateOrDeferPresentation(
      frame2_gpu_done, &ts, &interval, &writes_done, &defer_until));
  EXPECT_EQ(origin + kVSync, ts);
  EXPECT_EQ(frame2_gpu_done, writes_done);
  EXPECT_EQ(kVSync, interval);

  // Frame 3 stalls by 50 ms (> 2 * kVSync cushion): must report the true
  // underrun timestamp rather than masking the drop.
  runner->AdvanceMockTickClock((origin + base::Milliseconds(80)) -
                               runner->NowTicks());
  const base::TimeTicks frame3_gpu_done = runner->NowTicks();
  EXPECT_FALSE(pacer.EvaluateOrDeferPresentation(
      frame3_gpu_done, &ts, &interval, &writes_done, &defer_until));
  EXPECT_EQ(frame3_gpu_done, ts);
  EXPECT_GT(ts - (origin + kVSync), base::Milliseconds(40));
}

// Verifies 50 Hz PAL TV calibration from blocking SwapBuffers ACK cadence and
// verifies that authoritative Android display refresh rates (24 Hz cinema mode
// and 120 Hz) override the 50/60 Hz estimator and survive MakeCurrent resets.
TEST(CobaltBufferedPresentationPacerTest,
     Calibrates50HzAndRespectsAuthoritative24HzAnd120HzIntervals) {
  auto runner = CreateMockRunner(base::Seconds(10));

  CobaltBufferedPresentationPacer pacer;
  pacer.SetClockAndTaskRunnerForTesting(runner->GetMockTickClock(), runner);

  // 17 swaps spaced by 20 ms produce 16 blocking intervals -> 50 Hz.
  for (int i = 0; i < 17; ++i) {
    pacer.ObserveSwapAck(runner->NowTicks());
    runner->AdvanceMockTickClock(base::Milliseconds(20));
  }
  EXPECT_EQ(base::Milliseconds(20), pacer.EffectiveNominalVSyncInterval());

  // Authoritative 24 Hz cinema refresh interval takes immediate precedence and
  // ignores subsequent 60 Hz swap ACKs.
  const base::TimeDelta k24Hz = base::Hertz(24);
  pacer.SetAuthoritativeVSyncInterval(k24Hz);
  EXPECT_EQ(k24Hz, pacer.EffectiveNominalVSyncInterval());
  for (int i = 0; i < 20; ++i) {
    pacer.ObserveSwapAck(runner->NowTicks());
    runner->AdvanceMockTickClock(base::Seconds(1) / 60);
  }
  EXPECT_EQ(k24Hz, pacer.EffectiveNominalVSyncInterval());

  // MakeCurrent reset clears dynamic tracking but preserves the authoritative
  // display refresh interval.
  pacer.ResetOnMakeCurrent();
  EXPECT_EQ(k24Hz, pacer.EffectiveNominalVSyncInterval());

  // Authoritative 120 Hz display spaces FIFO slots at 8.333 ms instead of
  // falling back to 60 Hz.
  const base::TimeDelta k120Hz = base::Hertz(120);
  pacer.SetAuthoritativeVSyncInterval(k120Hz);
  base::TimeTicks ts;
  base::TimeDelta interval;
  base::TimeTicks writes_done;
  base::TimeTicks defer_until;
  const base::TimeTicks t0 = runner->NowTicks();
  EXPECT_FALSE(pacer.EvaluateOrDeferPresentation(t0, &ts, &interval,
                                                 &writes_done, &defer_until));
  EXPECT_EQ(k120Hz, interval);

  runner->AdvanceMockTickClock(base::Milliseconds(2));
  EXPECT_TRUE(pacer.EvaluateOrDeferPresentation(
      runner->NowTicks(), &ts, &interval, &writes_done, &defer_until));
  EXPECT_EQ(t0 + k120Hz, defer_until);
}

// Verifies that destroying the pacer or calling ResetOnMakeCurrent cancels any
// pending base::DeadlineTimer deferred check cleanly without UAF.
TEST(CobaltBufferedPresentationPacerTest,
     CancelsDeferredCheckOnResetAndDestruction) {
  auto runner = CreateMockRunner(base::Seconds(1));

  bool callback_ran = false;
  {
    CobaltBufferedPresentationPacer pacer;
    pacer.SetClockAndTaskRunnerForTesting(runner->GetMockTickClock(), runner);

    pacer.ScheduleDeferredCheck(
        runner->NowTicks() + base::Milliseconds(1),
        base::BindLambdaForTesting([&]() { callback_ran = true; }));
    EXPECT_TRUE(pacer.IsDeferredCheckRunning());

    pacer.ResetOnMakeCurrent();
    EXPECT_FALSE(pacer.IsDeferredCheckRunning());

    pacer.ScheduleDeferredCheck(
        runner->NowTicks() + base::Milliseconds(1),
        base::BindLambdaForTesting([&]() { callback_ran = true; }));
    EXPECT_TRUE(pacer.IsDeferredCheckRunning());
  }

  runner->FastForwardBy(base::Milliseconds(5));
  EXPECT_FALSE(callback_ran);
}

// Verifies the user experience when a TV display switches from 60 Hz to 120 Hz
// mid-burst or from 24 Hz cinema mode back to 60 Hz/120 Hz UI navigation:
// queued frames never emit non-monotonic timestamps when the cushion shrinks,
// and an already-armed long 24 Hz DeadlineTimer is re-clamped promptly to the
// shorter interval instead of stalling UI presentation.
TEST(CobaltBufferedPresentationPacerTest,
     PreservesMonotonicityAndReclampsTimerOnRefreshRateIncrease) {
  auto runner = CreateMockRunner(base::Seconds(5));

  CobaltBufferedPresentationPacer pacer;
  pacer.SetClockAndTaskRunnerForTesting(runner->GetMockTickClock(), runner);

  const base::TimeDelta k60Hz = base::Seconds(1) / 60;
  const base::TimeDelta k120Hz = base::Hertz(120);
  const base::TimeDelta k24Hz = base::Hertz(24);
  const base::TimeTicks origin = runner->NowTicks();

  base::TimeTicks ts;
  base::TimeDelta interval;
  base::TimeTicks writes_done;
  base::TimeTicks defer_until;

  // Frame 1 presents at origin; Frames 2 and 3 finish GPU work early at +2 ms
  // and +4 ms.
  EXPECT_FALSE(pacer.EvaluateOrDeferPresentation(origin, &ts, &interval,
                                                 &writes_done, &defer_until));
  EXPECT_EQ(origin, ts);

  const base::TimeTicks frame2_gpu_done = origin + base::Milliseconds(2);
  const base::TimeTicks frame3_gpu_done = origin + base::Milliseconds(4);

  // Frame 2 presents at its 60 Hz FIFO slot (origin + k60Hz).
  runner->AdvanceMockTickClock((origin + k60Hz) - runner->NowTicks());
  EXPECT_FALSE(pacer.EvaluateOrDeferPresentation(
      frame2_gpu_done, &ts, &interval, &writes_done, &defer_until));
  const base::TimeTicks frame2_presented = ts;
  EXPECT_EQ(origin + k60Hz, frame2_presented);

  // Display switches 60 Hz -> 120 Hz, halving max_cushion to 16.67 ms while
  // Frame 3's gpu_done_ts (origin + 4 ms) is > 20 ms behind the 120 Hz slot.
  // Frame 3 must defer to the 120 Hz slot and never emit a non-monotonic ts.
  pacer.SetAuthoritativeVSyncInterval(k120Hz);
  EXPECT_TRUE(pacer.EvaluateOrDeferPresentation(frame3_gpu_done, &ts, &interval,
                                                &writes_done, &defer_until));
  EXPECT_EQ(frame2_presented + k120Hz, defer_until);

  runner->AdvanceMockTickClock(defer_until - runner->NowTicks());
  EXPECT_FALSE(pacer.EvaluateOrDeferPresentation(
      frame3_gpu_done, &ts, &interval, &writes_done, &defer_until));
  EXPECT_GE(ts, frame2_presented);
  EXPECT_EQ(frame2_presented + k120Hz, ts);
  EXPECT_EQ(frame3_gpu_done, writes_done);

  // Switch to 24 Hz cinema mode and arm a ~41.67 ms deferred presentation
  // check, then jump to 60 Hz and 120 Hz mid-deferral. The active timer must
  // re-clamp its deadline immediately rather than stalling for the full 24 Hz
  // interval.
  pacer.ResetOnMakeCurrent();
  pacer.SetAuthoritativeVSyncInterval(k24Hz);
  const base::TimeTicks t24 = runner->NowTicks();
  EXPECT_FALSE(pacer.EvaluateOrDeferPresentation(t24, &ts, &interval,
                                                 &writes_done, &defer_until));

  runner->AdvanceMockTickClock(base::Milliseconds(2));
  EXPECT_TRUE(pacer.EvaluateOrDeferPresentation(
      runner->NowTicks(), &ts, &interval, &writes_done, &defer_until));
  EXPECT_EQ(t24 + k24Hz, defer_until);

  bool deferred_fired = false;
  pacer.ScheduleDeferredCheck(defer_until, base::BindLambdaForTesting([&]() {
                                deferred_fired = true;
                              }));
  EXPECT_TRUE(pacer.IsDeferredCheckRunning());
  EXPECT_EQ(t24 + k24Hz, pacer.deferred_target_time_for_testing());
  runner->RunUntilIdle();
  EXPECT_FALSE(deferred_fired);

  // Switch 24 Hz -> 60 Hz at t24 + 10 ms: deadline must re-clamp to t24 + k60Hz
  // (~6.67 ms remaining instead of ~31.67 ms).
  runner->AdvanceMockTickClock((t24 + base::Milliseconds(10)) -
                               runner->NowTicks());
  pacer.SetAuthoritativeVSyncInterval(k60Hz);
  EXPECT_TRUE(pacer.IsDeferredCheckRunning());
  EXPECT_EQ(t24 + k60Hz, pacer.deferred_target_time_for_testing());
  runner->RunUntilIdle();
  EXPECT_FALSE(deferred_fired);

  // Switch 60 Hz -> 120 Hz at t24 + 10 ms: t24 + 8.33 ms <= now, so the timer
  // re-clamps to zero delay and fires immediately on RunUntilIdle().
  pacer.SetAuthoritativeVSyncInterval(k120Hz);
  EXPECT_TRUE(pacer.IsDeferredCheckRunning());
  EXPECT_EQ(t24 + k120Hz, pacer.deferred_target_time_for_testing());
  runner->RunUntilIdle();
  EXPECT_TRUE(deferred_fired);
  EXPECT_FALSE(pacer.IsDeferredCheckRunning());
}

// Covers Starboard/TV devices running at a 30 Hz (swap-interval-2) or 24 Hz
// output mode without an authoritative VSync interval: once blocking swaps
// settle on a steady non-50/60 Hz cadence, the pacer disables deferral and
// reports raw GPU completion timestamps instead of emitting 60 Hz slots, and
// resumes pacing once cadence returns to 60 Hz or an authoritative interval is
// supplied.
TEST(CobaltBufferedPresentationPacerTest,
     DisablesPacingOnSteadySwapIntervalTwoCadenceAndRecovers) {
  auto runner = CreateMockRunner(base::Seconds(2));
  CobaltBufferedPresentationPacer pacer;
  pacer.SetClockAndTaskRunnerForTesting(runner->GetMockTickClock(), runner);

  // Arm a deferred check first to ensure disabling cadence cancels it.
  base::TimeTicks ts;
  base::TimeDelta interval;
  base::TimeTicks writes_done;
  base::TimeTicks defer_until;
  EXPECT_FALSE(pacer.EvaluateOrDeferPresentation(
      runner->NowTicks(), &ts, &interval, &writes_done, &defer_until));
  bool callback_ran = false;
  pacer.ScheduleDeferredCheck(
      runner->NowTicks() + base::Milliseconds(10),
      base::BindLambdaForTesting([&]() { callback_ran = true; }));
  ASSERT_TRUE(pacer.IsDeferredCheckRunning());

  // 17 swaps spaced by 33.3 ms (30 Hz / swap-interval-2 on 60 Hz) trigger
  // unsupported-cadence detection.
  for (int i = 0; i < 17; ++i) {
    pacer.ObserveSwapAck(runner->NowTicks());
    runner->AdvanceMockTickClock(base::Microseconds(33333));
  }
  EXPECT_FALSE(pacer.IsDeferredCheckRunning());
  runner->RunUntilIdle();
  EXPECT_FALSE(callback_ran);

  // Subsequent rapid frames must pass through unpaced with zero interval.
  const base::TimeTicks f1 = runner->NowTicks();
  EXPECT_FALSE(pacer.EvaluateOrDeferPresentation(f1, &ts, &interval,
                                                 &writes_done, &defer_until));
  EXPECT_EQ(f1, ts);
  EXPECT_TRUE(interval.is_zero());

  runner->AdvanceMockTickClock(base::Milliseconds(4));
  const base::TimeTicks f2 = runner->NowTicks();
  EXPECT_FALSE(pacer.EvaluateOrDeferPresentation(f2, &ts, &interval,
                                                 &writes_done, &defer_until));
  EXPECT_EQ(f2, ts);
  EXPECT_EQ(f2, writes_done);
  EXPECT_TRUE(interval.is_zero());

  // Supplying 17 steady 60 Hz blocking swaps re-enables deferral.
  for (int i = 0; i < 17; ++i) {
    pacer.ObserveSwapAck(runner->NowTicks());
    runner->AdvanceMockTickClock(base::Seconds(1) / 60);
  }
  const base::TimeTicks f3 = runner->NowTicks();
  EXPECT_FALSE(pacer.EvaluateOrDeferPresentation(f3, &ts, &interval,
                                                 &writes_done, &defer_until));
  EXPECT_EQ(base::Seconds(1) / 60, interval);
  runner->AdvanceMockTickClock(base::Milliseconds(4));
  EXPECT_TRUE(pacer.EvaluateOrDeferPresentation(
      runner->NowTicks(), &ts, &interval, &writes_done, &defer_until));
  EXPECT_EQ(f3 + base::Seconds(1) / 60, defer_until);
}

}  // namespace
}  // namespace gl
