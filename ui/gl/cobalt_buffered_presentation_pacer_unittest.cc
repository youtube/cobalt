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

  // 9 swaps spaced by 20 ms with 18 ms GPU busy time produce 8 back-pressured
  // intervals -> 50 Hz.
  for (int i = 0; i < 9; ++i) {
    pacer.ObserveSwapAck(runner->NowTicks(), base::Milliseconds(18));
    runner->AdvanceMockTickClock(base::Milliseconds(20));
  }
  EXPECT_EQ(base::Milliseconds(20), pacer.EffectiveNominalVSyncInterval());

  // Authoritative 24 Hz cinema refresh interval takes immediate precedence and
  // ignores subsequent 60 Hz swap ACKs.
  const base::TimeDelta k24Hz = base::Hertz(24);
  pacer.SetAuthoritativeVSyncInterval(k24Hz);
  EXPECT_EQ(k24Hz, pacer.EffectiveNominalVSyncInterval());
  for (int i = 0; i < 12; ++i) {
    pacer.ObserveSwapAck(runner->NowTicks(), base::Milliseconds(15));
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

// Covers Starboard/TV devices running at an unsupported high/low cadence
// (such as 120 Hz or 15 Hz) without an authoritative VSync interval: once
// back-pressured swaps settle on a steady non-TV cadence outside [24, 60] Hz,
// the pacer disables deferral and reports raw GPU completion timestamps, then
// recovers cleanly once cadence returns to 60 Hz.
TEST(CobaltBufferedPresentationPacerTest,
     DisablesPacingOnSteadyUnsupportedCadenceAndRecovers) {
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

  // 9 swaps spaced by 66.7 ms (~15 Hz, outside [24, 60] Hz) trigger
  // unsupported-cadence detection.
  for (int i = 0; i < 9; ++i) {
    pacer.ObserveSwapAck(runner->NowTicks(), base::Milliseconds(60));
    runner->AdvanceMockTickClock(base::Microseconds(66667));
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

  // Supplying 9 steady 60 Hz back-pressured swaps re-enables deferral.
  for (int i = 0; i < 9; ++i) {
    pacer.ObserveSwapAck(runner->NowTicks(), base::Milliseconds(15));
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

// Covers Starboard/RDK TVs running at 50 Hz, 48 Hz, 30/29.97 Hz, 25 Hz, or
// 24/23.976 Hz across short 200-300 ms D-pad navigation bursts separated by idle
// gaps: back-pressured deltas accumulate across idle periods without clearing,
// lock within 8 intervals (tolerating a single transient outlier), and emit the
// snapped TV refresh interval instead of disabling pacing.
TEST(CobaltBufferedPresentationPacerTest,
     LocksMultiVsyncRatesAcrossShortBurstsAndIdleGaps) {
  auto runner = CreateMockRunner(base::Seconds(5));
  CobaltBufferedPresentationPacer pacer;
  pacer.SetClockAndTaskRunnerForTesting(runner->GetMockTickClock(), runner);

  struct RateCase {
    base::TimeDelta observed_delta;
    base::TimeDelta expected_snapped;
  };
  const RateCase kCases[] = {
      {base::Milliseconds(20), base::Milliseconds(20)},
      {base::Hertz(48), base::Seconds(1) / 48},
      {base::Microseconds(33367), base::Seconds(1) / 30},  // 29.97 Hz NTSC
      {base::Milliseconds(40), base::Milliseconds(40)},
      {base::Microseconds(41708), base::Seconds(1) / 24},  // 23.976 Hz cinema
      {base::Microseconds(16683), base::Seconds(1) / 60},  // 59.94 Hz NTSC
  };

  for (const auto& test_case : kCases) {
    pacer.ResetOnMakeCurrent();
    // Burst 1: first swap anchors last_swap_ack_time_, next 4 swaps collect
    // 4 back-pressured samples (plus 1 transient fast outlier mid-burst).
    pacer.ObserveSwapAck(runner->NowTicks(), base::Milliseconds(2));
    for (int i = 0; i < 4; ++i) {
      const base::TimeDelta delta =
          (i == 2) ? (test_case.observed_delta - base::Milliseconds(3))
                   : test_case.observed_delta;
      runner->AdvanceMockTickClock(delta);
      pacer.ObserveSwapAck(runner->NowTicks(), delta - base::Milliseconds(1));
    }

    // Idle gap (500 ms) followed by resume swap must not wipe Burst 1 samples.
    runner->AdvanceMockTickClock(base::Milliseconds(500));
    pacer.ObserveSwapAck(runner->NowTicks(), base::Milliseconds(3));

    // Burst 2: 4 more back-pressured swaps complete the 8-sample window.
    for (int i = 0; i < 4; ++i) {
      runner->AdvanceMockTickClock(test_case.observed_delta);
      pacer.ObserveSwapAck(
          runner->NowTicks(),
          test_case.observed_delta - base::Milliseconds(1));
    }

    EXPECT_EQ(test_case.expected_snapped,
              pacer.EffectiveNominalVSyncInterval());
    base::TimeTicks ts;
    base::TimeDelta interval;
    base::TimeTicks writes_done;
    base::TimeTicks defer_until;
    EXPECT_FALSE(pacer.EvaluateOrDeferPresentation(
        runner->NowTicks(), &ts, &interval, &writes_done, &defer_until));
    EXPECT_EQ(test_case.expected_snapped, interval);
  }
}

// Covers the YouTube TV 30 fps / 25 fps video+UI overlay journey on a 60 Hz or
// 50 Hz TV: non-back-pressured swaps (short GPU busy time relative to swap
// delta) are ignored instead of tripping cadence_unsupported_ or resetting the
// active VSync lock, so immediate post-video UI scrolling stays smoothly paced.
TEST(CobaltBufferedPresentationPacerTest,
     IgnoresSourceLimitedVideoOverlaysWithoutDroppingActiveVsyncLock) {
  auto runner = CreateMockRunner(base::Seconds(10));
  CobaltBufferedPresentationPacer pacer;
  pacer.SetClockAndTaskRunnerForTesting(runner->GetMockTickClock(), runner);

  // First lock to 50 Hz via 9 back-pressured swaps.
  for (int i = 0; i < 9; ++i) {
    runner->AdvanceMockTickClock(base::Milliseconds(20));
    pacer.ObserveSwapAck(runner->NowTicks(), base::Milliseconds(18));
  }
  ASSERT_EQ(base::Milliseconds(20), pacer.EffectiveNominalVSyncInterval());

  // Simulate 20 frames of 25 fps (40 ms) / 30 fps (33.33 ms) video+UI overlay
  // where GPU draw+swap takes only 4 ms (< 55% back-pressure threshold).
  for (int i = 0; i < 20; ++i) {
    runner->AdvanceMockTickClock(base::Microseconds(i % 2 == 0 ? 33333 : 40000));
    pacer.ObserveSwapAck(runner->NowTicks(), base::Milliseconds(4));
  }
  EXPECT_EQ(base::Milliseconds(20), pacer.EffectiveNominalVSyncInterval());

  base::TimeTicks ts;
  base::TimeDelta interval;
  base::TimeTicks writes_done;
  base::TimeTicks defer_until;
  const base::TimeTicks origin = runner->NowTicks();
  EXPECT_FALSE(pacer.EvaluateOrDeferPresentation(origin, &ts, &interval,
                                                 &writes_done, &defer_until));
  EXPECT_EQ(base::Milliseconds(20), interval);

  runner->AdvanceMockTickClock(base::Milliseconds(3));
  EXPECT_TRUE(pacer.EvaluateOrDeferPresentation(
      runner->NowTicks(), &ts, &interval, &writes_done, &defer_until));
  EXPECT_EQ(origin + base::Milliseconds(20), defer_until);
}

// Covers platforms configuring eglSwapInterval >= 2 (e.g., 30 Hz via swap
// interval 2 on 60 Hz, or 25 Hz via swap interval 2 on 50 Hz): nominal
// pacing intervals scale proportionally, back-pressured deltas normalize by
// swap interval, and dynamic increases back to 60 Hz re-clamp armed timers.
TEST(CobaltBufferedPresentationPacerTest,
     SupportsSwapIntervalAboveOneAndReclampsEstimatedModeUpshift) {
  auto runner = CreateMockRunner(base::Seconds(5));
  CobaltBufferedPresentationPacer pacer;
  pacer.SetClockAndTaskRunnerForTesting(runner->GetMockTickClock(), runner);

  // Swap interval 2 defaults to 33.33 ms (2 * 60 Hz slot) before samples,
  // scales authoritative intervals, and locks cleanly to 40 ms on 50 Hz TVs.
  pacer.SetSwapInterval(2);
  EXPECT_EQ((base::Seconds(1) / 60) * 2, pacer.EffectiveNominalVSyncInterval());

  for (int i = 0; i < 9; ++i) {
    runner->AdvanceMockTickClock(base::Milliseconds(40));
    pacer.ObserveSwapAck(runner->NowTicks(), base::Milliseconds(36));
  }
  EXPECT_EQ(base::Milliseconds(40), pacer.EffectiveNominalVSyncInterval());

  pacer.SetAuthoritativeVSyncInterval(base::Hertz(24));
  EXPECT_EQ(base::Hertz(24) * 2, pacer.EffectiveNominalVSyncInterval());

  // Reset and verify dynamic estimated 24 Hz -> 60 Hz upshift re-clamps an
  // already-armed deferred timer.
  pacer.SetAuthoritativeVSyncInterval(base::TimeDelta());
  pacer.SetSwapInterval(1);
  pacer.ResetOnMakeCurrent();
  for (int i = 0; i < 9; ++i) {
    runner->AdvanceMockTickClock(base::Seconds(1) / 24);
    pacer.ObserveSwapAck(runner->NowTicks(), base::Milliseconds(38));
  }
  ASSERT_EQ(base::Seconds(1) / 24, pacer.EffectiveNominalVSyncInterval());

  base::TimeTicks ts;
  base::TimeDelta interval;
  base::TimeTicks writes_done;
  base::TimeTicks defer_until;
  const base::TimeTicks t0 = runner->NowTicks();
  EXPECT_FALSE(pacer.EvaluateOrDeferPresentation(t0, &ts, &interval,
                                                 &writes_done, &defer_until));
  runner->AdvanceMockTickClock(base::Milliseconds(2));
  EXPECT_TRUE(pacer.EvaluateOrDeferPresentation(
      runner->NowTicks(), &ts, &interval, &writes_done, &defer_until));
  bool deferred_fired = false;
  pacer.ScheduleDeferredCheck(defer_until, base::BindLambdaForTesting([&]() {
                                deferred_fired = true;
                              }));
  ASSERT_EQ(t0 + base::Seconds(1) / 24, pacer.deferred_target_time_for_testing());

  // 8 back-pressured 60 Hz swaps lock to 60 Hz and re-clamp the armed timer.
  for (int i = 0; i < 8; ++i) {
    runner->AdvanceMockTickClock(base::Seconds(1) / 60);
    pacer.ObserveSwapAck(runner->NowTicks(), base::Milliseconds(15));
  }
  EXPECT_EQ(base::Seconds(1) / 60, pacer.EffectiveNominalVSyncInterval());
  EXPECT_LE(pacer.deferred_target_time_for_testing(),
            t0 + base::Seconds(1) / 60);
  EXPECT_FALSE(deferred_fired);
}

// Covers Starboard/Mali multi-buffered Wayland-EGL displays at 24/25/30 Hz
// where pre-lock 60 Hz submissions produce [blocking, ~8-11 ms fast] swap
// pairs with +-3 ms wakeup jitter, plus verifies 120 Hz consecutive fast swaps
// still disable pacing cleanly.
TEST(CobaltBufferedPresentationPacerTest,
     LocksDoubleSwapLowHzPairsWithoutFalse60HzOr120HzConfusion) {
  auto runner = CreateMockRunner(base::Seconds(20));
  CobaltBufferedPresentationPacer pacer;
  pacer.SetClockAndTaskRunnerForTesting(runner->GetMockTickClock(), runner);

  // 24 Hz (41.67 ms) with [~32 ms stalled, ~9.5 ms fast] Mali double-swaps
  // and +-3 ms wakeup jitter must span full VSync cycles and lock to 24 Hz
  // rather than mis-snapping the ~32 ms half-gaps to 30 Hz.
  pacer.ObserveSwapAck(runner->NowTicks(), base::Milliseconds(28));
  const int jitter_us[] = {2400, 2600, -1800, 1200, -2200, 2700, -1500, -800};
  for (int i = 0; i < 8; ++i) {
    const base::TimeDelta fast_swap = base::Microseconds(9500);
    runner->AdvanceMockTickClock(fast_swap);
    pacer.ObserveSwapAck(runner->NowTicks(), base::Milliseconds(8));

    const base::TimeDelta stalled_swap =
        (base::Seconds(1) / 24) - fast_swap + base::Microseconds(jitter_us[i]);
    runner->AdvanceMockTickClock(stalled_swap);
    pacer.ObserveSwapAck(runner->NowTicks(),
                         stalled_swap - base::Milliseconds(1));
  }
  EXPECT_EQ(base::Seconds(1) / 24, pacer.EffectiveNominalVSyncInterval());

  // Same double-swap behavior on 25 Hz (40 ms) locks to 25 Hz, not 30 Hz.
  pacer.ResetOnMakeCurrent();
  pacer.ObserveSwapAck(runner->NowTicks(), base::Milliseconds(28));
  for (int i = 0; i < 8; ++i) {
    const base::TimeDelta fast_swap = base::Milliseconds(9);
    runner->AdvanceMockTickClock(fast_swap);
    pacer.ObserveSwapAck(runner->NowTicks(), base::Milliseconds(7));

    const base::TimeDelta stalled_swap =
        base::Milliseconds(40) - fast_swap + base::Microseconds(jitter_us[i]);
    runner->AdvanceMockTickClock(stalled_swap);
    pacer.ObserveSwapAck(runner->NowTicks(),
                         stalled_swap - base::Milliseconds(1));
  }
  EXPECT_EQ(base::Milliseconds(40), pacer.EffectiveNominalVSyncInterval());

  // 120 Hz (8.33 ms) consecutive fast swaps must still trip unsupported
  // cadence instead of coalescing pairs into 16.67 ms (60 Hz).
  pacer.ResetOnMakeCurrent();
  for (int i = 0; i < 10; ++i) {
    runner->AdvanceMockTickClock(base::Hertz(120));
    pacer.ObserveSwapAck(runner->NowTicks(), base::Milliseconds(7));
  }
  base::TimeTicks ts;
  base::TimeDelta interval;
  base::TimeTicks writes_done;
  base::TimeTicks defer_until;
  const base::TimeTicks raw = runner->NowTicks();
  EXPECT_FALSE(pacer.EvaluateOrDeferPresentation(raw, &ts, &interval,
                                                 &writes_done, &defer_until));
  EXPECT_EQ(raw, ts);
  EXPECT_TRUE(interval.is_zero());
}

}  // namespace
}  // namespace gl
