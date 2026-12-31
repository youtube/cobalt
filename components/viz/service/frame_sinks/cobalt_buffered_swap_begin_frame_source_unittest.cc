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

#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include "base/test/scoped_feature_list.h"
#include "base/test/test_mock_time_task_runner.h"
#include "build/build_config.h"
#include "components/viz/common/surfaces/frame_sink_id.h"
#include "components/viz/service/display/software_output_device.h"
#include "components/viz/service/display_embedder/output_surface_provider.h"
#include "components/viz/service/frame_sinks/frame_sink_manager_impl.h"
#include "components/viz/service/frame_sinks/root_compositor_frame_sink_impl.h"
#include "components/viz/service/gl/mock_gpu_service_impl.h"
#include "components/viz/test/begin_frame_source_test.h"
#include "components/viz/test/fake_output_surface.h"
#include "components/viz/test/mock_compositor_frame_sink_client.h"
#include "components/viz/test/mock_display_client.h"
#include "mojo/public/cpp/bindings/associated_remote.h"
#include "testing/gmock/include/gmock/gmock.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "ui/gl/gl_features.h"

namespace viz {
namespace {

using ::testing::_;
using ::testing::NiceMock;

class StandaloneMockTimeTaskRunner : public base::TestMockTimeTaskRunner {
 public:
  StandaloneMockTimeTaskRunner()
      : base::TestMockTimeTaskRunner(
            base::TestMockTimeTaskRunner::Type::kStandalone) {
    AdvanceMockTickClock(base::Microseconds(1000));
  }

  StandaloneMockTimeTaskRunner(const StandaloneMockTimeTaskRunner&) = delete;
  StandaloneMockTimeTaskRunner& operator=(const StandaloneMockTimeTaskRunner&) =
      delete;

  void FastForwardTo(base::TimeTicks end_time) {
    base::TimeDelta offset = end_time - NowTicks();
    DCHECK_GE(offset, base::TimeDelta());
    FastForwardBy(offset);
  }

 private:
  ~StandaloneMockTimeTaskRunner() override = default;
};

// Test fixture exercising CobaltBufferedSwapBeginFrameSource with a standalone
// mock-time task runner compatible with VizTestSuite's global TaskEnvironment.
class CobaltBufferedSwapBeginFrameSourceTest : public ::testing::Test {
 protected:
  static constexpr int64_t kIntervalUs = 16666;

  void SetUp() override {
    task_runner_ = base::MakeRefCounted<StandaloneMockTimeTaskRunner>();
    // Advance past 2 * kIntervalUs so [Now() - 2*interval, Now()] starts at a
    // clean positive timestamp (100000 us).
    task_runner_->AdvanceMockTickClock(base::Microseconds(99000));
    source_ = std::make_unique<CobaltBufferedSwapBeginFrameSource>(
        task_runner_, BeginFrameSource::kNotRestartableId,
        task_runner_->GetMockTickClock());
    source_->OnUpdateVSyncParameters(base::TimeTicks(),
                                     base::Microseconds(kIntervalUs));
    obs_ = std::make_unique<NiceMock<MockBeginFrameObserver>>();
  }

  void TearDown() override { obs_.reset(); }

  scoped_refptr<StandaloneMockTimeTaskRunner> task_runner_;
  std::unique_ptr<CobaltBufferedSwapBeginFrameSource> source_;
  std::unique_ptr<MockBeginFrameObserver> obs_;
};

// Covers the TV UI scrolling journey where fast initial frames (6 ms) pre-fill
// the N=2 EGL back-buffer cushion with frame_time <= Now(), and a subsequent
// 24 ms frame spike is absorbed without skipping a BeginFrame or jumping
// requestAnimationFrame step distances.
TEST_F(CobaltBufferedSwapBeginFrameSourceTest,
       PreFillsBackBufferQueueAndAbsorbsTransientSlowFrameWithUniformSteps) {
  std::vector<BeginFrameArgs> received;
  ON_CALL(*obs_, OnBeginFrame(_))
      .WillByDefault(::testing::Invoke([&](const BeginFrameArgs& args) {
        obs_->last_begin_frame_args = args;
        received.push_back(args);
      }));

  // At t = 100000 us, waking from idle starts at Now() - 2 * 16666 = 66668 us.
  source_->AddObserver(obs_.get());
  task_runner_->RunUntilIdle();
  ASSERT_EQ(1u, received.size());
  EXPECT_EQ(base::TimeTicks() + base::Microseconds(66668),
            received[0].frame_time);
  EXPECT_LE(received[0].frame_time, task_runner_->NowTicks());
  EXPECT_EQ(task_runner_->NowTicks() + base::Microseconds(kIntervalUs),
            received[0].deadline);

  // Fast 6 ms frames pre-fill the 2 EGL back buffers until steady state locks
  // onto Now().
  for (int i = 0; i < 3; ++i) {
    task_runner_->AdvanceMockTickClock(base::Microseconds(6000));
    source_->DidFinishFrame(obs_.get());
    task_runner_->RunUntilIdle();
  }
  ASSERT_EQ(4u, received.size());
  EXPECT_EQ(base::TimeTicks() + base::Microseconds(116666),
            received[3].frame_time);

  // Simulate blocking eglSwapBuffers aligning Frame 3 completion to 133332 us.
  task_runner_->AdvanceMockTickClock(base::Microseconds(15332));
  source_->DidFinishFrame(obs_.get());
  task_runner_->RunUntilIdle();
  ASSERT_EQ(5u, received.size());
  EXPECT_EQ(base::TimeTicks() + base::Microseconds(133332),
            received[4].frame_time);

  // Inject a 24 ms slow frame (133332 -> 157332 us): Frame 5 dispatches
  // immediately with an exact +kIntervalUs step (149998 us).
  task_runner_->AdvanceMockTickClock(base::Microseconds(24000));
  source_->DidFinishFrame(obs_.get());
  task_runner_->RunUntilIdle();
  ASSERT_EQ(6u, received.size());

  for (size_t i = 1; i < received.size(); ++i) {
    EXPECT_EQ(base::Microseconds(kIntervalUs),
              received[i].frame_time - received[i - 1].frame_time);
    EXPECT_LE(received[i].frame_time, task_runner_->NowTicks());
  }
}

// Covers platforms or headless drivers where eglSwapBuffers returns in 1 ms
// without blocking even when the EGL surface buffer queue is full, verifying
// that steady-state frame production never exceeds the target refresh rate.
TEST_F(CobaltBufferedSwapBeginFrameSourceTest,
       ThrottlesSteadyStateRateWhenSwapBuffersNeverBlocks) {
  std::vector<BeginFrameArgs> received;
  ON_CALL(*obs_, OnBeginFrame(_))
      .WillByDefault(::testing::Invoke([&](const BeginFrameArgs& args) {
        obs_->last_begin_frame_args = args;
        received.push_back(args);
      }));

  source_->AddObserver(obs_.get());
  task_runner_->RunUntilIdle();
  ASSERT_EQ(1u, received.size());

  for (int i = 0; i < 2; ++i) {
    task_runner_->AdvanceMockTickClock(base::Microseconds(1000));
    source_->DidFinishFrame(obs_.get());
    task_runner_->RunUntilIdle();
  }
  ASSERT_EQ(3u, received.size());
  EXPECT_EQ(base::TimeTicks() + base::Microseconds(100000),
            received[2].frame_time);

  // A 4th frame wants frame_time = 116666 us while Now() is only 103000 us.
  task_runner_->AdvanceMockTickClock(base::Microseconds(1000));
  source_->DidFinishFrame(obs_.get());
  task_runner_->RunUntilIdle();
  EXPECT_EQ(3u, received.size());
  EXPECT_TRUE(task_runner_->HasPendingTask());

  task_runner_->FastForwardTo(base::TimeTicks() + base::Microseconds(116666));
  ASSERT_EQ(4u, received.size());
  EXPECT_EQ(base::TimeTicks() + base::Microseconds(116666),
            received[3].frame_time);
}

// Covers genuine UI freezes (> 2 VSyncs) and short idle pauses, verifying that
// frame_time advances by missed VSync multiples when the buffer queue drains
// while remaining strictly monotonic across rapid RemoveObserver/AddObserver.
TEST_F(CobaltBufferedSwapBeginFrameSourceTest,
       AdvancesByMissedIntervalsAfterGenuineBufferQueueUnderrunOrIdlePause) {
  std::vector<BeginFrameArgs> received;
  ON_CALL(*obs_, OnBeginFrame(_))
      .WillByDefault(::testing::Invoke([&](const BeginFrameArgs& args) {
        obs_->last_begin_frame_args = args;
        received.push_back(args);
      }));

  source_->AddObserver(obs_.get());
  task_runner_->RunUntilIdle();
  for (int i = 0; i < 2; ++i) {
    task_runner_->AdvanceMockTickClock(base::Microseconds(1000));
    source_->DidFinishFrame(obs_.get());
    task_runner_->RunUntilIdle();
  }
  ASSERT_EQ(3u, received.size());

  // 60 ms freeze (102000 -> 162000 us) drains the 2-buffer cushion by 1 VSync.
  task_runner_->AdvanceMockTickClock(base::Microseconds(60000));
  source_->DidFinishFrame(obs_.get());
  task_runner_->RunUntilIdle();
  ASSERT_EQ(4u, received.size());
  EXPECT_EQ(base::TimeTicks() + base::Microseconds(133332),
            received[3].frame_time);

  // Rapidly toggling RemoveObserver / AddObserver 2 ms later preserves
  // monotonicity rather than rewinding by 2 * kIntervalUs.
  source_->RemoveObserver(obs_.get());
  task_runner_->AdvanceMockTickClock(base::Microseconds(2000));
  source_->AddObserver(obs_.get());
  task_runner_->RunUntilIdle();
  ASSERT_EQ(5u, received.size());
  EXPECT_GT(received[4].frame_time, received[3].frame_time);
}

// Covers multi-observer coordination where DisplayScheduler subscribes
// mid-frame while the renderer is still preparing a 14 ms frame (within one
// VSync), verifying MISSED join delivery with an unexpired deadline and
// barrier synchronization.
TEST_F(CobaltBufferedSwapBeginFrameSourceTest,
       SynchronizesMultipleObserversAndDeliversMissedArgsToLateJoiner) {
  NiceMock<MockBeginFrameObserver> renderer_obs;
  NiceMock<MockBeginFrameObserver> display_obs;
  std::vector<BeginFrameArgs> renderer_args;
  std::vector<BeginFrameArgs> display_args;
  ON_CALL(renderer_obs, OnBeginFrame(_))
      .WillByDefault(::testing::Invoke([&](const BeginFrameArgs& args) {
        renderer_obs.last_begin_frame_args = args;
        renderer_args.push_back(args);
      }));
  ON_CALL(display_obs, OnBeginFrame(_))
      .WillByDefault(::testing::Invoke([&](const BeginFrameArgs& args) {
        display_obs.last_begin_frame_args = args;
        display_args.push_back(args);
      }));

  source_->AddObserver(&renderer_obs);
  task_runner_->RunUntilIdle();
  ASSERT_EQ(1u, renderer_args.size());

  task_runner_->AdvanceMockTickClock(base::Microseconds(10000));
  source_->AddObserver(&display_obs);
  ASSERT_EQ(1u, display_args.size());
  EXPECT_EQ(BeginFrameArgs::MISSED, display_args[0].type);
  EXPECT_EQ(renderer_args[0].frame_time, display_args[0].frame_time);
  EXPECT_GT(display_args[0].deadline, task_runner_->NowTicks());

  source_->DidFinishFrame(&display_obs);
  task_runner_->RunUntilIdle();
  EXPECT_EQ(1u, renderer_args.size());
  EXPECT_EQ(1u, display_args.size());

  task_runner_->AdvanceMockTickClock(base::Microseconds(4000));
  source_->DidFinishFrame(&renderer_obs);
  task_runner_->RunUntilIdle();
  EXPECT_EQ(2u, renderer_args.size());
  EXPECT_EQ(2u, display_args.size());

  source_->RemoveObserver(&display_obs);
  source_->RemoveObserver(&renderer_obs);
}

// Covers 50 Hz TV displays (20 ms VSync interval), verifying that once
// OnUpdateVSyncParameters delivers a 20 ms interval, animation frame_time steps
// switch cleanly to 20 ms increments.
TEST_F(CobaltBufferedSwapBeginFrameSourceTest,
       AdaptsStepIntervalWhenDisplayRefreshRateUpdatesTo50Hz) {
  std::vector<BeginFrameArgs> received;
  ON_CALL(*obs_, OnBeginFrame(_))
      .WillByDefault(::testing::Invoke([&](const BeginFrameArgs& args) {
        obs_->last_begin_frame_args = args;
        received.push_back(args);
      }));

  source_->OnUpdateVSyncParameters(base::TimeTicks(), base::Milliseconds(20));
  source_->AddObserver(obs_.get());
  task_runner_->RunUntilIdle();
  task_runner_->AdvanceMockTickClock(base::Milliseconds(8));
  source_->DidFinishFrame(obs_.get());
  task_runner_->RunUntilIdle();

  ASSERT_EQ(2u, received.size());
  EXPECT_EQ(base::Milliseconds(20),
            received[1].frame_time - received[0].frame_time);
  EXPECT_EQ(base::Milliseconds(20), received[1].interval);
}

// Covers browser startup where multiple CompositorFrameSinkSupport / Display
// observers subscribe while a BeginFrame tick timer is already armed, and one
// observer unsubscribes synchronously inside OnBeginFrame() after delivering
// presentation timing.
TEST_F(CobaltBufferedSwapBeginFrameSourceTest,
       HandlesConcurrentObserverRegistrationWhileTimerActiveAndSyncRemoval) {
  NiceMock<MockBeginFrameObserver> transient_obs;
  NiceMock<MockBeginFrameObserver> renderer_obs;
  std::vector<BeginFrameArgs> renderer_args;

  ON_CALL(transient_obs, OnBeginFrame(_))
      .WillByDefault(::testing::Invoke([&](const BeginFrameArgs& args) {
        transient_obs.last_begin_frame_args = args;
        source_->RemoveObserver(&transient_obs);
      }));
  ON_CALL(renderer_obs, OnBeginFrame(_))
      .WillByDefault(::testing::Invoke([&](const BeginFrameArgs& args) {
        renderer_obs.last_begin_frame_args = args;
        renderer_args.push_back(args);
      }));

  source_->AddObserver(&transient_obs);
  source_->AddObserver(&renderer_obs);
  source_->ScheduleTickAtForTesting(task_runner_->NowTicks() +
                                    base::Milliseconds(1));
  task_runner_->FastForwardBy(base::Milliseconds(1));

  ASSERT_EQ(1u, renderer_args.size());
  task_runner_->AdvanceMockTickClock(base::Milliseconds(6));
  source_->DidFinishFrame(&renderer_obs);
  task_runner_->RunUntilIdle();
  EXPECT_EQ(2u, renderer_args.size());

  source_->RemoveObserver(&renderer_obs);
}

// Covers Android TV match-content-frame-rate transitions from 24 Hz cinema
// playback back to 60 Hz browsing UI: when an armed tick timer is waiting on a
// 41.67 ms (24 Hz) deadline and OnUpdateVSyncParameters switches to 60 Hz, the
// timer must re-clamp immediately to the shorter 16.67 ms interval rather than
// stalling until the stale 24 Hz deadline.
TEST_F(CobaltBufferedSwapBeginFrameSourceTest,
       ReclampsArmedTimerWhenRefreshRateIncreasesFrom24HzTo60Hz) {
  std::vector<BeginFrameArgs> received;
  ON_CALL(*obs_, OnBeginFrame(_))
      .WillByDefault(::testing::Invoke([&](const BeginFrameArgs& args) {
        obs_->last_begin_frame_args = args;
        received.push_back(args);
      }));

  const base::TimeDelta k24Hz = base::Hertz(24);
  const base::TimeDelta k60Hz = base::Hertz(60);
  source_->OnUpdateVSyncParameters(base::TimeTicks(), k24Hz);

  // Pre-fill steady state at 24 Hz so the next BeginFrame arms a future timer
  // 41.67 ms ahead of last_frame_time_.
  source_->AddObserver(obs_.get());
  task_runner_->RunUntilIdle();
  for (int i = 0; i < 2; ++i) {
    task_runner_->AdvanceMockTickClock(base::Milliseconds(1));
    source_->DidFinishFrame(obs_.get());
    task_runner_->RunUntilIdle();
  }
  ASSERT_EQ(3u, received.size());
  const base::TimeTicks steady_frame_time = received.back().frame_time;

  // Complete frame 3 at t = steady_frame_time + 2 ms: timer arms at +41.67 ms.
  task_runner_->AdvanceMockTickClock(base::Milliseconds(1));
  source_->DidFinishFrame(obs_.get());
  task_runner_->RunUntilIdle();
  ASSERT_EQ(3u, received.size());
  EXPECT_TRUE(task_runner_->HasPendingTask());

  // Switch display back to 60 Hz: timer must re-clamp to steady_frame_time +
  // 16.67 ms instead of waiting 41.67 ms.
  source_->OnUpdateVSyncParameters(base::TimeTicks(), k60Hz);
  task_runner_->FastForwardTo(steady_frame_time + k60Hz);
  ASSERT_EQ(4u, received.size());
  EXPECT_EQ(steady_frame_time + k60Hz, received[3].frame_time);
  EXPECT_EQ(k60Hz, received[3].interval);
}

// Covers playback and fling sessions where a non-acking BeginFrameObserver
// (such as viz::FlingSchedulerAndroid or
// RootCompositorFrameSinkImpl::StandaloneBeginFrameObserver) is attached
// alongside acking Display and Renderer observers: the first frame uses the
// bounded fallback deadline to detect the non-acking observer, after which
// acking observers resume completion-driven pre-fill without waiting a full
// interval, the non-acking observer continues receiving every frame instead of
// starving, and a lone non-acking observer keeps ticking at refresh cadence.
TEST_F(CobaltBufferedSwapBeginFrameSourceTest,
       NonAckingObserverDoesNotDeadlockAckingObserversAndMaintainsCadence) {
  NiceMock<MockBeginFrameObserver> non_acking_obs;
  NiceMock<MockBeginFrameObserver> display_obs;
  NiceMock<MockBeginFrameObserver> renderer_obs;
  std::vector<BeginFrameArgs> non_acking_args;
  std::vector<BeginFrameArgs> display_args;
  std::vector<BeginFrameArgs> renderer_args;

  ON_CALL(non_acking_obs, OnBeginFrame(_))
      .WillByDefault(::testing::Invoke([&](const BeginFrameArgs& args) {
        non_acking_obs.last_begin_frame_args = args;
        non_acking_args.push_back(args);
      }));
  ON_CALL(display_obs, OnBeginFrame(_))
      .WillByDefault(::testing::Invoke([&](const BeginFrameArgs& args) {
        display_obs.last_begin_frame_args = args;
        display_args.push_back(args);
      }));
  ON_CALL(renderer_obs, OnBeginFrame(_))
      .WillByDefault(::testing::Invoke([&](const BeginFrameArgs& args) {
        renderer_obs.last_begin_frame_args = args;
        renderer_args.push_back(args);
      }));

  source_->AddObserver(&non_acking_obs);
  source_->AddObserver(&display_obs);
  source_->AddObserver(&renderer_obs);
  task_runner_->RunUntilIdle();

  ASSERT_EQ(1u, non_acking_args.size());
  ASSERT_EQ(1u, display_args.size());
  ASSERT_EQ(1u, renderer_args.size());

  const base::TimeDelta interval = BeginFrameArgs::DefaultInterval();
  const base::TimeDelta work_time = base::Milliseconds(4);

  // Frame 1 waits for the bounded 1-interval fallback because non_acking_obs
  // has not yet been classified as fire-and-forget.
  task_runner_->FastForwardBy(work_time);
  source_->DidFinishFrame(&display_obs);
  source_->DidFinishFrame(&renderer_obs);
  task_runner_->RunUntilIdle();
  EXPECT_EQ(1u, display_args.size());
  EXPECT_EQ(1u, renderer_args.size());

  task_runner_->FastForwardBy(interval - work_time);
  ASSERT_EQ(2u, display_args.size());
  ASSERT_EQ(2u, renderer_args.size());
  ASSERT_EQ(2u, non_acking_args.size());
  EXPECT_EQ(interval, display_args[1].frame_time - display_args[0].frame_time);

  // Once non_acking_obs is classified as fire-and-forget, subsequent fast
  // completions pre-fill immediately while still delivering every frame to
  // non_acking_obs (no starvation).
  task_runner_->FastForwardBy(work_time);
  source_->DidFinishFrame(&display_obs);
  source_->DidFinishFrame(&renderer_obs);
  task_runner_->RunUntilIdle();
  ASSERT_EQ(3u, display_args.size());
  ASSERT_EQ(3u, renderer_args.size());
  ASSERT_EQ(3u, non_acking_args.size());
  EXPECT_EQ(display_args[2].frame_time, renderer_args[2].frame_time);
  EXPECT_EQ(display_args[2].frame_time, non_acking_args[2].frame_time);

  // Removing both acking observers leaves non_acking_obs alone; it must keep
  // ticking at refresh cadence via the bounded fallback timer.
  source_->RemoveObserver(&display_obs);
  source_->RemoveObserver(&renderer_obs);
  task_runner_->FastForwardBy(interval);
  EXPECT_EQ(4u, non_acking_args.size());
  EXPECT_EQ(interval,
            non_acking_args[3].frame_time - non_acking_args[2].frame_time);

  source_->RemoveObserver(&non_acking_obs);
  EXPECT_FALSE(task_runner_->HasPendingTask());
}

// Covers the journey where a previously acking renderer stalls beyond one
// VSync while DisplayScheduler finishes quickly: the bounded fallback fires so
// DisplayScheduler keeps advancing, without demoting the slow acking renderer
// into the fire-and-forget set.
TEST_F(CobaltBufferedSwapBeginFrameSourceTest,
       SlowAckingObserverTriggersFallbackWithoutBecomingNonAcking) {
  NiceMock<MockBeginFrameObserver> display_obs;
  NiceMock<MockBeginFrameObserver> renderer_obs;
  std::vector<BeginFrameArgs> display_args;
  std::vector<BeginFrameArgs> renderer_args;
  ON_CALL(display_obs, OnBeginFrame(_))
      .WillByDefault(::testing::Invoke([&](const BeginFrameArgs& args) {
        display_obs.last_begin_frame_args = args;
        display_args.push_back(args);
      }));
  ON_CALL(renderer_obs, OnBeginFrame(_))
      .WillByDefault(::testing::Invoke([&](const BeginFrameArgs& args) {
        renderer_obs.last_begin_frame_args = args;
        renderer_args.push_back(args);
      }));

  const base::TimeDelta interval = BeginFrameArgs::DefaultInterval();
  source_->AddObserver(&display_obs);
  source_->AddObserver(&renderer_obs);
  task_runner_->RunUntilIdle();
  ASSERT_EQ(1u, display_args.size());
  ASSERT_EQ(1u, renderer_args.size());

  // Both ack Frame 0 so both are registered as acking observers.
  task_runner_->FastForwardBy(base::Milliseconds(2));
  source_->DidFinishFrame(&display_obs);
  source_->DidFinishFrame(&renderer_obs);
  task_runner_->RunUntilIdle();
  ASSERT_EQ(2u, display_args.size());
  ASSERT_EQ(2u, renderer_args.size());

  // On Frame 1, display finishes quickly while renderer stalls > 1 interval.
  task_runner_->FastForwardBy(base::Milliseconds(2));
  source_->DidFinishFrame(&display_obs);
  task_runner_->RunUntilIdle();
  EXPECT_EQ(2u, display_args.size());

  task_runner_->FastForwardBy(interval - base::Milliseconds(2));
  ASSERT_EQ(3u, display_args.size());
  EXPECT_EQ(2u, renderer_args.size());

  // On the next fast display ack, renderer must still not be treated as
  // non-acking (it still waits for the 1-interval fallback).
  task_runner_->FastForwardBy(base::Milliseconds(2));
  source_->DidFinishFrame(&display_obs);
  task_runner_->RunUntilIdle();
  EXPECT_EQ(3u, display_args.size());
  EXPECT_EQ(2u, renderer_args.size());

  source_->RemoveObserver(&display_obs);
  source_->RemoveObserver(&renderer_obs);
}

// Covers observers that invoke DidFinishFrame() synchronously inside
// OnBeginFrame(): ScheduleNextTick() must be deferred until all observers
// receive the current frame rather than re-entering mid-dispatch.
TEST_F(CobaltBufferedSwapBeginFrameSourceTest,
       SynchronousDidFinishFrameInsideOnBeginFrameDoesNotReenterMidDispatch) {
  NiceMock<MockBeginFrameObserver> sync_obs;
  NiceMock<MockBeginFrameObserver> sibling_obs;
  bool sibling_saw_pending_task_during_dispatch = false;
  std::vector<BeginFrameArgs> sync_args;
  std::vector<BeginFrameArgs> sibling_args;

  ON_CALL(sync_obs, OnBeginFrame(_))
      .WillByDefault(::testing::Invoke([&](const BeginFrameArgs& args) {
        sync_obs.last_begin_frame_args = args;
        sync_args.push_back(args);
        source_->DidFinishFrame(&sync_obs);
      }));
  ON_CALL(sibling_obs, OnBeginFrame(_))
      .WillByDefault(::testing::Invoke([&](const BeginFrameArgs& args) {
        sibling_obs.last_begin_frame_args = args;
        sibling_args.push_back(args);
        sibling_saw_pending_task_during_dispatch =
            task_runner_->HasPendingTask();
      }));

  source_->AddObserver(&sync_obs);
  source_->AddObserver(&sibling_obs);
  task_runner_->RunUntilIdle();
  ASSERT_EQ(1u, sync_args.size());
  ASSERT_EQ(1u, sibling_args.size());
  EXPECT_FALSE(sibling_saw_pending_task_during_dispatch);

  source_->RemoveObserver(&sync_obs);
  source_->RemoveObserver(&sibling_obs);
}

// Covers all three elapsed-fallback-deadline triggers when a sibling acking
// observer has not yet finished: (1) GPU-busy throttle clearing after the
// fallback deadline elapsed, (2) an acking observer finishing more than one
// interval late, and (3) a 24 Hz -> 60 Hz refresh-rate switch occurring after
// >= 16.67 ms (at 20 ms and 30 ms). All three must dispatch immediately rather
// than adding an extra full interval stall.
TEST_F(CobaltBufferedSwapBeginFrameSourceTest,
       ElapsedFallbackDispatchesImmediatelyOnGpuAvailableLateAckAndRefresh) {
  NiceMock<MockBeginFrameObserver> display_obs;
  NiceMock<MockBeginFrameObserver> slow_obs;
  std::vector<BeginFrameArgs> display_args;
  ON_CALL(display_obs, OnBeginFrame(_))
      .WillByDefault(::testing::Invoke([&](const BeginFrameArgs& args) {
        display_obs.last_begin_frame_args = args;
        display_args.push_back(args);
      }));
  ON_CALL(slow_obs, OnBeginFrame(_))
      .WillByDefault(::testing::Invoke([&](const BeginFrameArgs& args) {
        slow_obs.last_begin_frame_args = args;
      }));

  const base::TimeDelta k60Hz = BeginFrameArgs::DefaultInterval();
  const base::TimeDelta k24Hz = base::Hertz(24);
  source_->AddObserver(&display_obs);
  source_->AddObserver(&slow_obs);
  task_runner_->RunUntilIdle();
  source_->DidFinishFrame(&display_obs);
  source_->DidFinishFrame(&slow_obs);
  task_runner_->RunUntilIdle();
  ASSERT_EQ(2u, display_args.size());

  // 1. GPU-busy clears after the fallback tick is throttled (BeginFrameSource
  // permits one frame in kOneBeginFrameAfterBusySent before throttling on the
  // second tick).
  source_->SetIsGpuBusy(true);
  task_runner_->FastForwardBy(base::Milliseconds(2));
  source_->DidFinishFrame(&display_obs);
  task_runner_->FastForwardBy(k60Hz);
  ASSERT_EQ(3u, display_args.size());
  task_runner_->FastForwardBy(base::Milliseconds(2));
  source_->DidFinishFrame(&display_obs);
  task_runner_->FastForwardBy(k60Hz);
  ASSERT_EQ(3u, display_args.size());
  source_->SetIsGpuBusy(false);
  task_runner_->RunUntilIdle();
  ASSERT_EQ(4u, display_args.size());

  // 2. Late-finishing acking observer (20 ms > 16.67 ms) dispatches now.
  task_runner_->AdvanceMockTickClock(base::Milliseconds(20));
  source_->DidFinishFrame(&display_obs);
  task_runner_->RunUntilIdle();
  ASSERT_EQ(5u, display_args.size());

  // 3a. 24 Hz -> 60 Hz switch after 20 ms elapsed (> 16.67 ms, < 41.67 ms).
  source_->OnUpdateVSyncParameters(base::TimeTicks(), k24Hz);
  task_runner_->FastForwardBy(base::Milliseconds(4));
  source_->DidFinishFrame(&display_obs);
  task_runner_->FastForwardBy(base::Milliseconds(16));
  ASSERT_EQ(5u, display_args.size());
  source_->OnUpdateVSyncParameters(base::TimeTicks(), k60Hz);
  task_runner_->RunUntilIdle();
  ASSERT_EQ(6u, display_args.size());

  // 3b. 24 Hz -> 60 Hz switch after 30 ms elapsed (> 25 ms, < 41.67 ms).
  source_->OnUpdateVSyncParameters(base::TimeTicks(), k24Hz);
  task_runner_->FastForwardBy(base::Milliseconds(4));
  source_->DidFinishFrame(&display_obs);
  task_runner_->FastForwardBy(base::Milliseconds(26));
  ASSERT_EQ(6u, display_args.size());
  source_->OnUpdateVSyncParameters(base::TimeTicks(), k60Hz);
  task_runner_->RunUntilIdle();
  ASSERT_EQ(7u, display_args.size());

  source_->RemoveObserver(&display_obs);
  source_->RemoveObserver(&slow_obs);
}

// Covers variable-refresh-rate transitions where SetMaxVrrInterval() shrinks
// the effective interval while a tick timer is armed: the armed timer must
// re-clamp symmetrically with OnUpdateVSyncParameters().
TEST_F(CobaltBufferedSwapBeginFrameSourceTest,
       SetMaxVrrIntervalReclampsArmedTimer) {
  std::vector<BeginFrameArgs> received;
  ON_CALL(*obs_, OnBeginFrame(_))
      .WillByDefault(::testing::Invoke([&](const BeginFrameArgs& args) {
        obs_->last_begin_frame_args = args;
        received.push_back(args);
      }));

  const base::TimeDelta k24Hz = base::Hertz(24);
  const base::TimeDelta k60Hz = base::Hertz(60);
  source_->OnUpdateVSyncParameters(base::TimeTicks(), k24Hz);
  source_->SetMaxVrrInterval(k24Hz);

  source_->AddObserver(obs_.get());
  task_runner_->RunUntilIdle();
  for (int i = 0; i < 2; ++i) {
    task_runner_->AdvanceMockTickClock(base::Milliseconds(1));
    source_->DidFinishFrame(obs_.get());
    task_runner_->RunUntilIdle();
  }
  ASSERT_EQ(3u, received.size());
  const base::TimeTicks steady_frame_time = received.back().frame_time;

  task_runner_->AdvanceMockTickClock(base::Milliseconds(1));
  source_->DidFinishFrame(obs_.get());
  task_runner_->RunUntilIdle();
  ASSERT_EQ(3u, received.size());

  source_->SetMaxVrrInterval(k60Hz);
  task_runner_->FastForwardTo(steady_frame_time + k60Hz);
  ASSERT_EQ(4u, received.size());
  EXPECT_EQ(k60Hz, received[3].interval);
}

// Covers Android TV 24 Hz cinema -> 60 Hz UI refresh-rate switches while a
// non-acking observer has armed the bounded partial-observer fallback timer:
// OnUpdateVSyncParameters must re-clamp the armed fallback deadline to the
// shorter 60 Hz interval instead of waiting out the stale 24 Hz slot.
TEST_F(CobaltBufferedSwapBeginFrameSourceTest,
       ReclampsFallbackTimerWhenRefreshRateIncreasesWithNonAckingObserver) {
  NiceMock<MockBeginFrameObserver> non_acking_obs;
  NiceMock<MockBeginFrameObserver> display_obs;
  std::vector<BeginFrameArgs> display_args;

  ON_CALL(non_acking_obs, OnBeginFrame(_))
      .WillByDefault(::testing::Invoke([&](const BeginFrameArgs& args) {
        non_acking_obs.last_begin_frame_args = args;
      }));
  ON_CALL(display_obs, OnBeginFrame(_))
      .WillByDefault(::testing::Invoke([&](const BeginFrameArgs& args) {
        display_obs.last_begin_frame_args = args;
        display_args.push_back(args);
      }));

  const base::TimeDelta k24Hz = base::Hertz(24);
  const base::TimeDelta k60Hz = base::Hertz(60);
  source_->OnUpdateVSyncParameters(base::TimeTicks(), k24Hz);

  source_->AddObserver(&non_acking_obs);
  source_->AddObserver(&display_obs);
  task_runner_->RunUntilIdle();
  ASSERT_EQ(1u, display_args.size());

  // Display finishes after 4 ms at 24 Hz, arming a 41.67 ms fallback timer.
  task_runner_->FastForwardBy(base::Milliseconds(4));
  source_->DidFinishFrame(&display_obs);
  task_runner_->RunUntilIdle();
  ASSERT_EQ(1u, display_args.size());

  // Switch display to 60 Hz: the armed fallback timer must re-clamp to 16.67 ms
  // from frame 0 dispatch (12.67 ms remaining).
  source_->OnUpdateVSyncParameters(base::TimeTicks(), k60Hz);
  task_runner_->FastForwardBy(k60Hz - base::Milliseconds(4));
  ASSERT_EQ(2u, display_args.size());
  EXPECT_EQ(k60Hz, display_args[1].interval);

  source_->RemoveObserver(&display_obs);
  source_->RemoveObserver(&non_acking_obs);
}

class RecordingOutputSurface : public FakeSoftwareOutputSurface {
 public:
  RecordingOutputSurface(int max_pending_swaps, bool surface_control_enabled)
      : FakeSoftwareOutputSurface(std::make_unique<SoftwareOutputDevice>()) {
    capabilities_.pending_swap_params.max_pending_swaps = max_pending_swaps;
#if BUILDFLAG(IS_ANDROID)
    capabilities_.android_surface_control_feature_enabled =
        surface_control_enabled;
#endif  // BUILDFLAG(IS_ANDROID)
  }

  void SetUpdateVSyncParametersCallback(
      UpdateVSyncParametersCallback callback) override {
    vsync_callback_bound_ = true;
    FakeSoftwareOutputSurface::SetUpdateVSyncParametersCallback(
        std::move(callback));
  }

#if BUILDFLAG(IS_ANDROID)
  void SetNominalVSyncInterval(base::TimeDelta interval) override {
    recorded_nominal_intervals_.push_back(interval);
  }

  const std::vector<base::TimeDelta>& recorded_nominal_intervals() const {
    return recorded_nominal_intervals_;
  }
#endif  // BUILDFLAG(IS_ANDROID)

  bool vsync_callback_bound() const { return vsync_callback_bound_; }

 private:
  bool vsync_callback_bound_ = false;
#if BUILDFLAG(IS_ANDROID)
  std::vector<base::TimeDelta> recorded_nominal_intervals_;
#endif  // BUILDFLAG(IS_ANDROID)
};

class RecordingOutputSurfaceProvider : public OutputSurfaceProvider {
 public:
  RecordingOutputSurfaceProvider(int max_pending_swaps,
                                 bool surface_control_enabled)
      : max_pending_swaps_(max_pending_swaps),
        surface_control_enabled_(surface_control_enabled) {}

  std::unique_ptr<DisplayCompositorMemoryAndTaskController> CreateGpuDependency(
      bool gpu_compositing,
      gpu::SurfaceHandle surface_handle) override {
    return nullptr;
  }

  std::unique_ptr<OutputSurface> CreateOutputSurface(
      gpu::SurfaceHandle surface_handle,
      bool gpu_compositing,
      mojom::DisplayClient* display_client,
      DisplayCompositorMemoryAndTaskController* gpu_dependency,
      const RendererSettings& renderer_settings,
      const DebugRendererSettings* debug_settings) override {
    auto surface = std::make_unique<RecordingOutputSurface>(
        max_pending_swaps_, surface_control_enabled_);
    last_surface_ = surface.get();
    return surface;
  }

  gpu::SharedImageManager* GetSharedImageManager() override { return nullptr; }
  gpu::SyncPointManager* GetSyncPointManager() override { return nullptr; }
  gpu::Scheduler* GetGpuScheduler() override { return nullptr; }

  RecordingOutputSurface* last_surface() const { return last_surface_; }

 private:
  int max_pending_swaps_;
  bool surface_control_enabled_;
  raw_ptr<RecordingOutputSurface, DanglingUntriaged> last_surface_ = nullptr;
};

struct TestRootSinkBindings {
  mojom::RootCompositorFrameSinkParamsPtr BuildParams(
      const FrameSinkId& frame_sink_id,
      bool disable_frame_rate_limit = false,
      float refresh_rate = 60.f) {
    auto params = mojom::RootCompositorFrameSinkParams::New();
    params->frame_sink_id = frame_sink_id;
    params->widget = gpu::kNullSurfaceHandle;
    params->gpu_compositing = false;
    params->disable_frame_rate_limit = disable_frame_rate_limit;
#if BUILDFLAG(IS_ANDROID)
    params->refresh_rate = refresh_rate;
#endif  // BUILDFLAG(IS_ANDROID)
    params->compositor_frame_sink =
        compositor_frame_sink.BindNewEndpointAndPassReceiver();
    params->compositor_frame_sink_client =
        compositor_frame_sink_client.BindInterfaceRemote();
    params->display_private = display_private.BindNewEndpointAndPassReceiver();
    params->display_client = display_client.BindRemote();
    return params;
  }

  mojo::AssociatedRemote<mojom::CompositorFrameSink> compositor_frame_sink;
  MockCompositorFrameSinkClient compositor_frame_sink_client;
  mojo::AssociatedRemote<mojom::DisplayPrivate> display_private;
  MockDisplayClient display_client;
};

// Covers the default-OFF startup path on a 3-buffer surface: when
// features::kCobaltBufferedSwapPacing is disabled, RootCompositorFrameSinkImpl
// must not instantiate CobaltBufferedSwapBeginFrameSource.
TEST(CobaltBufferedSwapRootSinkTest,
     DefaultOffDoesNotActivateBufferedSwapBeginFrameSource) {
  RecordingOutputSurfaceProvider provider(/*max_pending_swaps=*/2,
                                          /*surface_control_enabled=*/false);
  MockGpuServiceImpl gpu_service;
  FrameSinkManagerImpl::InitParams init_params(&provider);
  init_params.gpu_service = &gpu_service;
  FrameSinkManagerImpl manager(std::move(init_params));

  constexpr FrameSinkId kRootId(1, 1);
  manager.RegisterFrameSinkId(kRootId, /*report_activation=*/true);
  TestRootSinkBindings bindings;
  DebugRendererSettings debug_settings;
  auto root_sink = RootCompositorFrameSinkImpl::Create(
      bindings.BuildParams(kRootId), &manager, &provider,
      BeginFrameSource::kNotRestartableId,
      /*run_all_compositor_stages_before_draw=*/false, &debug_settings,
      /*hint_session_factory=*/nullptr);
  ASSERT_NE(nullptr, root_sink);
  EXPECT_FALSE(root_sink->using_buffered_swap_begin_frame_source_for_testing());
  root_sink.reset();
  manager.InvalidateFrameSinkId(kRootId);
}

#if !BUILDFLAG(IS_ANDROID)
// Covers non-Android Cobalt startup with kCobaltBufferedSwapPacing enabled:
// normal paced mode activates CobaltBufferedSwapBeginFrameSource on surfaces
// with max_pending_swaps >= 2, while --disable-frame-rate-limit stays on
// BackToBackBeginFrameSource.
TEST(CobaltBufferedSwapRootSinkTest,
     EnablesBufferedSwapSourceOnNonAndroidUnlessFrameRateLimitDisabled) {
  base::test::ScopedFeatureList feature_list;
  feature_list.InitAndEnableFeature(features::kCobaltBufferedSwapPacing);

  RecordingOutputSurfaceProvider provider(/*max_pending_swaps=*/2,
                                          /*surface_control_enabled=*/false);
  MockGpuServiceImpl gpu_service;
  FrameSinkManagerImpl::InitParams init_params(&provider);
  init_params.gpu_service = &gpu_service;
  FrameSinkManagerImpl manager(std::move(init_params));
  DebugRendererSettings debug_settings;

  constexpr FrameSinkId kRootId1(1, 1);
  manager.RegisterFrameSinkId(kRootId1, /*report_activation=*/true);
  TestRootSinkBindings bindings1;
  auto paced_sink = RootCompositorFrameSinkImpl::Create(
      bindings1.BuildParams(kRootId1, /*disable_frame_rate_limit=*/false),
      &manager, &provider, BeginFrameSource::kNotRestartableId,
      /*run_all_compositor_stages_before_draw=*/false, &debug_settings,
      /*hint_session_factory=*/nullptr);
  ASSERT_NE(nullptr, paced_sink);
  EXPECT_TRUE(paced_sink->using_buffered_swap_begin_frame_source_for_testing());
  paced_sink.reset();
  manager.InvalidateFrameSinkId(kRootId1);

  constexpr FrameSinkId kRootId2(1, 2);
  manager.RegisterFrameSinkId(kRootId2, /*report_activation=*/true);
  TestRootSinkBindings bindings2;
  auto back_to_back_sink = RootCompositorFrameSinkImpl::Create(
      bindings2.BuildParams(kRootId2, /*disable_frame_rate_limit=*/true),
      &manager, &provider, BeginFrameSource::kNotRestartableId,
      /*run_all_compositor_stages_before_draw=*/false, &debug_settings,
      /*hint_session_factory=*/nullptr);
  ASSERT_NE(nullptr, back_to_back_sink);
  EXPECT_FALSE(
      back_to_back_sink->using_buffered_swap_begin_frame_source_for_testing());
  back_to_back_sink.reset();
  manager.InvalidateFrameSinkId(kRootId2);
}
#else
// Covers Android TV safety boundaries: SurfaceControl must never replace
// ExternalBeginFrameSourceAndroid, whereas enabling
// kCobaltBufferedSwapReplaceChoreographer on non-SurfaceControl surfaces
// activates CobaltBufferedSwapBeginFrameSource without binding
// SetUpdateVSyncParametersCallback and forwards authoritative refresh rates to
// OutputSurface on Create() and UpdateRefreshRate().
TEST(CobaltBufferedSwapRootSinkTest,
     AndroidRespectsSurfaceControlAndPropagatesRefreshRates) {
  base::test::ScopedFeatureList feature_list;
  feature_list.InitWithFeatures(
      {features::kCobaltBufferedSwapPacing,
       features::kCobaltBufferedSwapReplaceChoreographer},
      {});

  MockGpuServiceImpl gpu_service;
  DebugRendererSettings debug_settings;

  // 1. SurfaceControl enabled: must stay on ExternalBeginFrameSourceAndroid.
  {
    RecordingOutputSurfaceProvider sc_provider(
        /*max_pending_swaps=*/2, /*surface_control_enabled=*/true);
    FrameSinkManagerImpl::InitParams init_params(&sc_provider);
    init_params.gpu_service = &gpu_service;
    FrameSinkManagerImpl manager(std::move(init_params));

    constexpr FrameSinkId kScRootId(2, 1);
    manager.RegisterFrameSinkId(kScRootId, /*report_activation=*/true);
    TestRootSinkBindings bindings;
    auto root_sink = RootCompositorFrameSinkImpl::Create(
        bindings.BuildParams(kScRootId, /*disable_frame_rate_limit=*/false,
                             /*refresh_rate=*/60.f),
        &manager, &sc_provider, BeginFrameSource::kNotRestartableId,
        /*run_all_compositor_stages_before_draw=*/false, &debug_settings,
        /*hint_session_factory=*/nullptr);
    ASSERT_NE(nullptr, root_sink);
    EXPECT_FALSE(
        root_sink->using_buffered_swap_begin_frame_source_for_testing());
    root_sink.reset();
    manager.InvalidateFrameSinkId(kScRootId);
  }

  // 2. Non-SurfaceControl Android TV with 24 Hz cinema -> 60 Hz switch.
  {
    RecordingOutputSurfaceProvider gl_provider(
        /*max_pending_swaps=*/2, /*surface_control_enabled=*/false);
    FrameSinkManagerImpl::InitParams init_params(&gl_provider);
    init_params.gpu_service = &gpu_service;
    FrameSinkManagerImpl manager(std::move(init_params));

    constexpr FrameSinkId kGlRootId(2, 2);
    manager.RegisterFrameSinkId(kGlRootId, /*report_activation=*/true);
    TestRootSinkBindings bindings;
    auto root_sink = RootCompositorFrameSinkImpl::Create(
        bindings.BuildParams(kGlRootId, /*disable_frame_rate_limit=*/false,
                             /*refresh_rate=*/24.f),
        &manager, &gl_provider, BeginFrameSource::kNotRestartableId,
        /*run_all_compositor_stages_before_draw=*/false, &debug_settings,
        /*hint_session_factory=*/nullptr);
    ASSERT_NE(nullptr, root_sink);
    EXPECT_TRUE(
        root_sink->using_buffered_swap_begin_frame_source_for_testing());
    ASSERT_NE(nullptr, gl_provider.last_surface());
    EXPECT_FALSE(gl_provider.last_surface()->vsync_callback_bound());
    ASSERT_EQ(1u,
              gl_provider.last_surface()->recorded_nominal_intervals().size());
    EXPECT_EQ(base::Hertz(24),
              gl_provider.last_surface()->recorded_nominal_intervals()[0]);

    root_sink->UpdateRefreshRate(60.f);
    ASSERT_EQ(2u,
              gl_provider.last_surface()->recorded_nominal_intervals().size());
    EXPECT_EQ(base::Hertz(60),
              gl_provider.last_surface()->recorded_nominal_intervals()[1]);

    root_sink.reset();
    manager.InvalidateFrameSinkId(kGlRootId);
  }
}
#endif  // !BUILDFLAG(IS_ANDROID)

// Covers Starboard platforms enforcing GetMinimumFrameIntervalInMilliseconds()
// (for example 33 ms -> 30 fps on 60 Hz or 40 ms -> 25 fps on 50 Hz) while
// CobaltBufferedSwapPacing is active: after idle, Frame 0 must anchor at Now()
// with zero pre-fill burst, Frame 1 must wait one full throttled interval, and
// updating VSync to 50 Hz must snap to 40 ms (two 20 ms refreshes) instead of
// dropping the throttle.
TEST_F(CobaltBufferedSwapBeginFrameSourceTest,
       GlobalThrottleAvoidsPrefillBurstAndAdaptsAcross60HzAnd50Hz) {
  std::vector<BeginFrameArgs> received;
  ON_CALL(*obs_, OnBeginFrame(_))
      .WillByDefault([&](const BeginFrameArgs& args) {
        received.push_back(args);
        obs_->last_begin_frame_args = args;
      });

  source_->SetGlobalThrottleInterval(base::Milliseconds(33));
  source_->AddObserver(obs_.get());

  // Tick 0 after idle must fire at Now() (zero past-anchored pre-fill burst).
  const base::TimeTicks t0 = task_runner_->NowTicks();
  task_runner_->RunUntilIdle();
  ASSERT_EQ(1u, received.size());
  EXPECT_EQ(t0, received[0].frame_time);
  const base::TimeDelta expected_60hz_throttle =
      base::Microseconds(kIntervalUs) * 2;
  EXPECT_EQ(expected_60hz_throttle, received[0].interval);
  source_->DidFinishFrame(obs_.get());

  // Frame 1 must not burst immediately; it dispatches after 2 * 60 Hz ticks.
  task_runner_->RunUntilIdle();
  EXPECT_EQ(1u, received.size());
  task_runner_->FastForwardBy(expected_60hz_throttle);
  ASSERT_EQ(2u, received.size());
  EXPECT_EQ(t0 + expected_60hz_throttle, received[1].frame_time);
  source_->DidFinishFrame(obs_.get());

  // Idle 250 ms (timer at t0 + 2*throttle fires Frame 2 during FastForwardBy)
  // and switch to 50 Hz (20 ms): 33 ms snaps to 40 ms (2x 20 ms).
  task_runner_->FastForwardBy(base::Milliseconds(250));
  source_->OnUpdateVSyncParameters(base::TimeTicks(), base::Milliseconds(20));
  source_->DidFinishFrame(obs_.get());
  task_runner_->RunUntilIdle();
  const size_t after_50hz_resume = received.size();
  const base::TimeTicks frame3_time = received.back().frame_time;
  EXPECT_EQ(base::Milliseconds(40), received.back().interval);
  const base::TimeDelta delta_to_next_50hz =
      (frame3_time + base::Milliseconds(40)) - task_runner_->NowTicks();
  ASSERT_GT(delta_to_next_50hz, base::TimeDelta());
  ASSERT_LE(delta_to_next_50hz, base::Milliseconds(40));
  source_->DidFinishFrame(obs_.get());
  task_runner_->FastForwardBy(delta_to_next_50hz - base::Microseconds(1));
  EXPECT_EQ(after_50hz_resume, received.size());
  task_runner_->FastForwardBy(base::Microseconds(1));
  ASSERT_EQ(after_50hz_resume + 1, received.size());
  EXPECT_EQ(base::Milliseconds(40), received.back().interval);
  EXPECT_EQ(base::Milliseconds(40), received.back().frame_time - frame3_time);

  // Switch to 30 Hz (33.33 ms): ClampRound(33/33.33) == 1 -> throttling turns
  // off and full 2-interval pre-fill cushion resumes cleanly.
  source_->OnUpdateVSyncParameters(base::TimeTicks(),
                                   base::Microseconds(33333));
  task_runner_->FastForwardBy(base::Milliseconds(200));
  const base::TimeTicks resume_30hz = task_runner_->NowTicks();
  source_->DidFinishFrame(obs_.get());
  task_runner_->RunUntilIdle();
  ASSERT_EQ(after_50hz_resume + 2, received.size());
  EXPECT_EQ(base::Microseconds(33333), received.back().interval);
  EXPECT_LT(received.back().frame_time, resume_30hz);
  EXPECT_GE(received.back().frame_time,
            resume_30hz - base::Microseconds(33333) * 2);

  source_->RemoveObserver(obs_.get());
}

}  // namespace
}  // namespace viz
