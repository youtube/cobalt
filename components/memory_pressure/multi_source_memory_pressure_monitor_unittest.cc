// Copyright 2019 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "components/memory_pressure/multi_source_memory_pressure_monitor.h"

#include <optional>

#include "base/test/bind.h"
#include "base/test/metrics/histogram_tester.h"
#include "base/test/task_environment.h"
#include "base/time/time.h"
#include "build/build_config.h"
#include "testing/gtest/include/gtest/gtest.h"

#if BUILDFLAG(IS_COBALT)
#include <cstdint>
#include <vector>

#include "base/features.h"
#include "base/test/scoped_feature_list.h"
#endif

namespace memory_pressure {

TEST(MultiSourceMemoryPressureMonitorTest, NoEvaluatorUponConstruction) {
  MultiSourceMemoryPressureMonitor monitor;
  EXPECT_FALSE(monitor.system_evaluator_for_testing());
}

TEST(MultiSourceMemoryPressureMonitorTest, RunDispatchCallback) {
  base::test::SingleThreadTaskEnvironment task_environment(
      base::test::TaskEnvironment::MainThreadType::IO);

  MultiSourceMemoryPressureMonitor monitor;
  bool callback_called = false;
  monitor.SetDispatchCallbackForTesting(base::BindLambdaForTesting(
      [&](base::MemoryPressureListener::MemoryPressureLevel) {
        callback_called = true;
      }));
  monitor.MaybeStartPlatformVoter();
  auto* const aggregator = monitor.aggregator_for_testing();

  aggregator->OnVoteForTesting(
      std::nullopt, base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_NONE);
  aggregator->NotifyListenersForTesting();
  EXPECT_TRUE(callback_called);

  // Clear vote so aggregator's destructor doesn't think there are loose voters.
  aggregator->OnVoteForTesting(
      base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_NONE, std::nullopt);
}

#if BUILDFLAG(IS_COBALT)
TEST(MultiSourceMemoryPressureMonitorTest,
     CobaltCooldownAndImmediateEscalation) {
  base::test::TaskEnvironment task_environment{
      base::test::TaskEnvironment::TimeSource::MOCK_TIME};

  MultiSourceMemoryPressureMonitor monitor;
  monitor.SetMemorySnapshotGetterForTesting(base::BindLambdaForTesting([]() {
    return MultiSourceMemoryPressureMonitor::MemorySnapshot{
        .process_bytes = 250ULL * 1024 * 1024,
        .system_available_bytes = 400ULL * 1024 * 1024,
    };
  }));
  std::vector<base::MemoryPressureListener::MemoryPressureLevel> dispatches;
  monitor.SetDispatchCallbackForTesting(base::BindLambdaForTesting(
      [&](base::MemoryPressureListener::MemoryPressureLevel level) {
        dispatches.push_back(level);
      }));

  auto voter1 = monitor.CreateVoter();
  auto voter2 = monitor.CreateVoter();

  // Initial MODERATE signal from voter1 dispatches immediately.
  voter1->SetVote(
      base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_MODERATE, true);
  ASSERT_EQ(dispatches.size(), 1u);
  EXPECT_EQ(dispatches[0],
            base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_MODERATE);

  // Duplicate MODERATE signal from voter2 arrives 1s later, suppressed by
  // shared cooldown.
  task_environment.FastForwardBy(base::Seconds(1));
  voter2->SetVote(
      base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_MODERATE, true);
  EXPECT_EQ(dispatches.size(), 1u);

  // Severity increases to CRITICAL from voter2 1s later, bypassing cooldown.
  task_environment.FastForwardBy(base::Seconds(1));
  voter2->SetVote(
      base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_CRITICAL, true);
  ASSERT_EQ(dispatches.size(), 2u);
  EXPECT_EQ(dispatches[1],
            base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_CRITICAL);

  // Another CRITICAL from voter1 arrives 2s later, suppressed by cooldown.
  task_environment.FastForwardBy(base::Seconds(2));
  voter1->SetVote(
      base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_CRITICAL, true);
  EXPECT_EQ(dispatches.size(), 2u);

  // After cooldown expires (>= 60s), re-evaluation dispatches again.
  task_environment.FastForwardBy(base::Seconds(61));
  voter1->SetVote(
      base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_CRITICAL, true);
  ASSERT_EQ(dispatches.size(), 3u);
  EXPECT_EQ(dispatches[2],
            base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_CRITICAL);
}

// Covers the user journey where a device platform emits repeated 5s critical
// memory pressure signals while Cobalt's footprint is steady: dispatches should
// back off exponentially (5s -> 10s -> 20s -> 40s) up to
// kCobaltMemoryPressureCooldown (default 60s or Finch-configured cap).
TEST(MultiSourceMemoryPressureMonitorTest,
     CobaltAdaptiveBackoffDoublesUpToCooldownCap) {
  base::test::TaskEnvironment task_environment{
      base::test::TaskEnvironment::TimeSource::MOCK_TIME};
  base::test::ScopedFeatureList feature_list;
  feature_list.InitWithFeaturesAndParameters(
      {{base::features::kCobaltAdaptiveMemoryPressureBackoff, {}},
       {base::features::kCobaltMemoryPressureCooldown,
        {{"cooldown-seconds", "35"}}}},
      {});

  MultiSourceMemoryPressureMonitor monitor;
  MultiSourceMemoryPressureMonitor::MemorySnapshot snapshot{
      .process_bytes = 240ULL * 1024 * 1024,
      .system_available_bytes = 500ULL * 1024 * 1024,
  };
  monitor.SetMemorySnapshotGetterForTesting(
      base::BindLambdaForTesting([&]() { return snapshot; }));

  std::vector<base::MemoryPressureListener::MemoryPressureLevel> dispatches;
  monitor.SetDispatchCallbackForTesting(base::BindLambdaForTesting(
      [&](base::MemoryPressureListener::MemoryPressureLevel level) {
        dispatches.push_back(level);
      }));

  auto voter = monitor.CreateVoter();
  auto fire_critical = [&]() {
    voter->SetVote(base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_CRITICAL,
                   true);
    voter->SetVote(base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_NONE,
                   false);
  };

  // First event dispatches immediately (next backoff = 5s).
  fire_critical();
  ASSERT_EQ(dispatches.size(), 1u);

  // At +4s: suppressed (< 5s). At +5s: dispatches (next backoff = 10s).
  task_environment.FastForwardBy(base::Seconds(4));
  fire_critical();
  EXPECT_EQ(dispatches.size(), 1u);
  task_environment.FastForwardBy(base::Seconds(1));
  fire_critical();
  ASSERT_EQ(dispatches.size(), 2u);

  // At +9s: suppressed (< 10s). At +10s: dispatches (next backoff = 20s).
  task_environment.FastForwardBy(base::Seconds(9));
  fire_critical();
  EXPECT_EQ(dispatches.size(), 2u);
  task_environment.FastForwardBy(base::Seconds(1));
  fire_critical();
  ASSERT_EQ(dispatches.size(), 3u);

  // At +19s: suppressed (< 20s). At +20s: dispatches (capped at 35s).
  task_environment.FastForwardBy(base::Seconds(19));
  fire_critical();
  EXPECT_EQ(dispatches.size(), 3u);
  task_environment.FastForwardBy(base::Seconds(1));
  fire_critical();
  ASSERT_EQ(dispatches.size(), 4u);

  // At +34s: suppressed (< 35s cap). At +35s: dispatches (cap honored).
  task_environment.FastForwardBy(base::Seconds(34));
  fire_critical();
  EXPECT_EQ(dispatches.size(), 4u);
  task_environment.FastForwardBy(base::Seconds(1));
  fire_critical();
  ASSERT_EQ(dispatches.size(), 5u);
  EXPECT_GE(monitor.suppressed_notifications_for_testing(), 4u);
}

// Covers a rapid allocation spike (such as 4K playback transition or OOM stress)
// during a long backoff window: sub-threshold browse jitter stays suppressed,
// each >= 16 MiB growth step bypasses immediately with zero delay, and once
// memory stabilizes the existing backoff window is preserved rather than
// collapsing back to 5s.
TEST(MultiSourceMemoryPressureMonitorTest,
     CobaltAdaptiveBackoffBypassesOnProcessMemoryGrowth) {
  base::test::TaskEnvironment task_environment{
      base::test::TaskEnvironment::TimeSource::MOCK_TIME};
  base::test::ScopedFeatureList feature_list;
  feature_list.InitAndEnableFeature(
      base::features::kCobaltAdaptiveMemoryPressureBackoff);

  MultiSourceMemoryPressureMonitor monitor;
  MultiSourceMemoryPressureMonitor::MemorySnapshot snapshot{
      .process_bytes = 250ULL * 1024 * 1024,
      .system_available_bytes = 500ULL * 1024 * 1024,
  };
  monitor.SetMemorySnapshotGetterForTesting(
      base::BindLambdaForTesting([&]() { return snapshot; }));

  std::vector<base::MemoryPressureListener::MemoryPressureLevel> dispatches;
  monitor.SetDispatchCallbackForTesting(base::BindLambdaForTesting(
      [&](base::MemoryPressureListener::MemoryPressureLevel level) {
        dispatches.push_back(level);
      }));

  auto voter = monitor.CreateVoter();
  auto fire_critical = [&]() {
    voter->SetVote(base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_CRITICAL,
                   true);
    voter->SetVote(base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_NONE,
                   false);
  };

  fire_critical();  // t=0s -> dispatches (1), backoff=5s
  task_environment.FastForwardBy(base::Seconds(5));
  fire_critical();  // t=5s -> dispatches (2), backoff=10s
  task_environment.FastForwardBy(base::Seconds(10));
  fire_critical();  // t=15s -> dispatches (3), backoff=20s
  ASSERT_EQ(dispatches.size(), 3u);

  // Browse-scale +12 MiB jitter 2s later stays suppressed.
  task_environment.FastForwardBy(base::Seconds(2));
  snapshot.process_bytes += 12ULL * 1024 * 1024;
  fire_critical();
  EXPECT_EQ(dispatches.size(), 3u);

  // Reaching +16 MiB growth 1s later bypasses the 20s backoff immediately.
  task_environment.FastForwardBy(base::Seconds(1));
  snapshot.process_bytes += 4ULL * 1024 * 1024;
  fire_critical();
  ASSERT_EQ(dispatches.size(), 4u);

  // Sustained OOM growth (+16 MiB again 2s later) still bypasses immediately.
  task_environment.FastForwardBy(base::Seconds(2));
  snapshot.process_bytes += 16ULL * 1024 * 1024;
  fire_critical();
  ASSERT_EQ(dispatches.size(), 5u);

  // Once memory stabilizes, the 20s backoff remains intact (not reset to 5s).
  task_environment.FastForwardBy(base::Seconds(5));
  fire_critical();
  EXPECT_EQ(dispatches.size(), 5u);
  task_environment.FastForwardBy(base::Seconds(14));
  fire_critical();
  EXPECT_EQ(dispatches.size(), 5u);
  task_environment.FastForwardBy(base::Seconds(1));
  fire_critical();
  ASSERT_EQ(dispatches.size(), 6u);
}

// Covers another system daemon exhausting device RAM while Cobalt stays flat:
// when system MemAvailable plunges below 64 MiB and drops >= 16 MiB since last
// dispatch, Cobalt bypasses backoff immediately to help free system RAM.
TEST(MultiSourceMemoryPressureMonitorTest,
     CobaltAdaptiveBackoffBypassesOnEmergencySystemAvailDrop) {
  base::test::TaskEnvironment task_environment{
      base::test::TaskEnvironment::TimeSource::MOCK_TIME};
  base::test::ScopedFeatureList feature_list;
  feature_list.InitAndEnableFeature(
      base::features::kCobaltAdaptiveMemoryPressureBackoff);

  MultiSourceMemoryPressureMonitor monitor;
  MultiSourceMemoryPressureMonitor::MemorySnapshot snapshot{
      .process_bytes = 250ULL * 1024 * 1024,
      .system_available_bytes = 80ULL * 1024 * 1024,
  };
  monitor.SetMemorySnapshotGetterForTesting(
      base::BindLambdaForTesting([&]() { return snapshot; }));

  std::vector<base::MemoryPressureListener::MemoryPressureLevel> dispatches;
  monitor.SetDispatchCallbackForTesting(base::BindLambdaForTesting(
      [&](base::MemoryPressureListener::MemoryPressureLevel level) {
        dispatches.push_back(level);
      }));

  auto voter = monitor.CreateVoter();
  auto fire_critical = [&]() {
    voter->SetVote(base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_CRITICAL,
                   true);
    voter->SetVote(base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_NONE,
                   false);
  };

  fire_critical();
  ASSERT_EQ(dispatches.size(), 1u);

  // Drop above 64 MiB floor stays suppressed at +1s.
  task_environment.FastForwardBy(base::Seconds(1));
  snapshot.system_available_bytes = 68ULL * 1024 * 1024;
  fire_critical();
  EXPECT_EQ(dispatches.size(), 1u);

  // Plunging below 64 MiB (>= 16 MiB drop from 80 MiB) bypasses immediately.
  task_environment.FastForwardBy(base::Seconds(1));
  snapshot.system_available_bytes = 50ULL * 1024 * 1024;
  fire_critical();
  ASSERT_EQ(dispatches.size(), 2u);
}

// Covers storm recovery vs. mid-storm GC dips: a genuine quiet gap >= 2x active
// backoff resets backoff to 5s, whereas a post-GC process memory drop during an
// ongoing storm does not collapse the backoff shield back to 5s.
TEST(MultiSourceMemoryPressureMonitorTest,
     CobaltAdaptiveBackoffResetsOnQuietPeriodNotMidStormDrop) {
  base::test::TaskEnvironment task_environment{
      base::test::TaskEnvironment::TimeSource::MOCK_TIME};
  base::test::ScopedFeatureList feature_list;
  feature_list.InitAndEnableFeature(
      base::features::kCobaltAdaptiveMemoryPressureBackoff);

  MultiSourceMemoryPressureMonitor monitor;
  MultiSourceMemoryPressureMonitor::MemorySnapshot snapshot{
      .process_bytes = 300ULL * 1024 * 1024,
      .system_available_bytes = 400ULL * 1024 * 1024,
  };
  monitor.SetMemorySnapshotGetterForTesting(
      base::BindLambdaForTesting([&]() { return snapshot; }));

  int dispatch_count = 0;
  monitor.SetDispatchCallbackForTesting(base::BindLambdaForTesting(
      [&](base::MemoryPressureListener::MemoryPressureLevel) {
        ++dispatch_count;
      }));

  auto voter = monitor.CreateVoter();
  auto fire_critical = [&]() {
    voter->SetVote(base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_CRITICAL,
                   true);
    voter->SetVote(base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_NONE,
                   false);
  };

  fire_critical();  // t=0s -> next backoff 5s
  task_environment.FastForwardBy(base::Seconds(5));
  fire_critical();  // t=5s -> next backoff 10s
  ASSERT_EQ(dispatch_count, 2);

  // Wait >= 2 * 10s = 20s quiet gap -> next dispatch resets backoff to 5s.
  task_environment.FastForwardBy(base::Seconds(20));
  fire_critical();
  ASSERT_EQ(dispatch_count, 3);
  task_environment.FastForwardBy(base::Seconds(5));
  fire_critical();  // t+5s -> succeeds because backoff reset to 5s (next=10s)
  ASSERT_EQ(dispatch_count, 4);

  // Mid-storm GC drop (300 -> 250 MiB) at +10s still doubles backoff to 20s.
  task_environment.FastForwardBy(base::Seconds(5));
  fire_critical();  // suppressed at +5s (< 10s)
  EXPECT_EQ(dispatch_count, 4);
  task_environment.FastForwardBy(base::Seconds(5));
  snapshot.process_bytes = 250ULL * 1024 * 1024;
  fire_critical();  // +10s -> dispatches (5), next backoff 20s (not reset)
  ASSERT_EQ(dispatch_count, 5);
  task_environment.FastForwardBy(base::Seconds(5));
  fire_critical();  // +5s -> must stay suppressed under 20s backoff
  EXPECT_EQ(dispatch_count, 5);
  task_environment.FastForwardBy(base::Seconds(15));
  fire_critical();  // +20s -> dispatches (6)
  ASSERT_EQ(dispatch_count, 6);
}

// Covers Starboard OSes lacking /proc memory counters: when snapshot fields are
// zero, adaptive backoff bounds the max silent window to 30 seconds instead of
// 60 seconds so memory reclamation cannot stall blindly.
TEST(MultiSourceMemoryPressureMonitorTest,
     CobaltAdaptiveBackoffNonProcFallbackCapsAt30Seconds) {
  base::test::TaskEnvironment task_environment{
      base::test::TaskEnvironment::TimeSource::MOCK_TIME};
  base::test::ScopedFeatureList feature_list;
  feature_list.InitAndEnableFeature(
      base::features::kCobaltAdaptiveMemoryPressureBackoff);

  MultiSourceMemoryPressureMonitor monitor;
  monitor.SetMemorySnapshotGetterForTesting(base::BindLambdaForTesting([]() {
    return MultiSourceMemoryPressureMonitor::MemorySnapshot{};
  }));

  int dispatch_count = 0;
  monitor.SetDispatchCallbackForTesting(base::BindLambdaForTesting(
      [&](base::MemoryPressureListener::MemoryPressureLevel) {
        ++dispatch_count;
      }));

  auto voter = monitor.CreateVoter();
  auto fire_critical = [&]() {
    voter->SetVote(base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_CRITICAL,
                   true);
    voter->SetVote(base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_NONE,
                   false);
  };

  fire_critical();  // 0s -> backoff 5s
  task_environment.FastForwardBy(base::Seconds(5));
  fire_critical();  // +5s -> backoff 10s
  task_environment.FastForwardBy(base::Seconds(10));
  fire_critical();  // +10s -> backoff 20s
  task_environment.FastForwardBy(base::Seconds(20));
  fire_critical();  // +20s -> capped at 30s (not 40s)
  ASSERT_EQ(dispatch_count, 4);

  task_environment.FastForwardBy(base::Seconds(29));
  fire_critical();
  EXPECT_EQ(dispatch_count, 4);
  task_environment.FastForwardBy(base::Seconds(1));
  fire_critical();
  EXPECT_EQ(dispatch_count, 5);
}

// Covers Finch kill-switch behavior: disabling CobaltAdaptiveMemoryPressureBackoff
// restores the legacy fixed 60s cooldown behavior.
TEST(MultiSourceMemoryPressureMonitorTest,
     CobaltAdaptiveBackoffDisabledUsesFlatCooldown) {
  base::test::TaskEnvironment task_environment{
      base::test::TaskEnvironment::TimeSource::MOCK_TIME};
  base::test::ScopedFeatureList feature_list;
  feature_list.InitAndDisableFeature(
      base::features::kCobaltAdaptiveMemoryPressureBackoff);

  MultiSourceMemoryPressureMonitor monitor;
  MultiSourceMemoryPressureMonitor::MemorySnapshot snapshot{
      .process_bytes = 250ULL * 1024 * 1024,
      .system_available_bytes = 400ULL * 1024 * 1024,
  };
  monitor.SetMemorySnapshotGetterForTesting(
      base::BindLambdaForTesting([&]() { return snapshot; }));

  int dispatch_count = 0;
  monitor.SetDispatchCallbackForTesting(base::BindLambdaForTesting(
      [&](base::MemoryPressureListener::MemoryPressureLevel) {
        ++dispatch_count;
      }));

  auto voter = monitor.CreateVoter();
  voter->SetVote(base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_CRITICAL,
                 true);
  ASSERT_EQ(dispatch_count, 1);

  // Even +32 MiB growth and +10s elapsed remain suppressed under flat 60s mode.
  task_environment.FastForwardBy(base::Seconds(10));
  snapshot.process_bytes += 32ULL * 1024 * 1024;
  voter->SetVote(base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_CRITICAL,
                 true);
  EXPECT_EQ(dispatch_count, 1);
}

// Covers CobaltSystemMemoryPressureEvaluator polling every 10 seconds during a
// steady CRITICAL plateau: consecutive 10s polls must double backoff (10s ->
// 20s -> 40s -> 60s) instead of falsely triggering quiet recovery at +10s.
TEST(MultiSourceMemoryPressureMonitorTest,
     CobaltAdaptiveBackoffDoublesFor10sPeriodicEvaluator) {
  base::test::TaskEnvironment task_environment{
      base::test::TaskEnvironment::TimeSource::MOCK_TIME};
  base::test::ScopedFeatureList feature_list;
  feature_list.InitAndEnableFeature(
      base::features::kCobaltAdaptiveMemoryPressureBackoff);

  MultiSourceMemoryPressureMonitor monitor;
  monitor.SetMemorySnapshotGetterForTesting(base::BindLambdaForTesting([]() {
    return MultiSourceMemoryPressureMonitor::MemorySnapshot{
        .process_bytes = 250ULL * 1024 * 1024,
        .system_available_bytes = 400ULL * 1024 * 1024,
    };
  }));

  int dispatch_count = 0;
  monitor.SetDispatchCallbackForTesting(base::BindLambdaForTesting(
      [&](base::MemoryPressureListener::MemoryPressureLevel) {
        ++dispatch_count;
      }));

  auto voter = monitor.CreateVoter();
  auto poll_critical = [&]() {
    voter->SetVote(base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_CRITICAL,
                   true);
  };

  poll_critical();  // t=0s -> dispatches (1), next backoff=5s
  ASSERT_EQ(dispatch_count, 1);

  task_environment.FastForwardBy(base::Seconds(10));
  poll_critical();  // t=10s -> dispatches (2), next backoff=10s (not reset)
  ASSERT_EQ(dispatch_count, 2);

  task_environment.FastForwardBy(base::Seconds(10));
  poll_critical();  // t=20s -> dispatches (3), next backoff=20s
  ASSERT_EQ(dispatch_count, 3);

  task_environment.FastForwardBy(base::Seconds(10));
  poll_critical();  // t=30s -> suppressed (elapsed 10s < 20s)
  EXPECT_EQ(dispatch_count, 3);

  task_environment.FastForwardBy(base::Seconds(10));
  poll_critical();  // t=40s -> dispatches (4), next backoff=40s
  ASSERT_EQ(dispatch_count, 4);

  for (int i = 0; i < 3; ++i) {
    task_environment.FastForwardBy(base::Seconds(10));
    poll_critical();  // t=50s, 60s, 70s -> suppressed
    EXPECT_EQ(dispatch_count, 4);
  }

  task_environment.FastForwardBy(base::Seconds(10));
  poll_critical();  // t=80s -> dispatches (5), next backoff capped at 60s
  ASSERT_EQ(dispatch_count, 5);
}

// Covers a 5-second Starboard low-memory storm with small dispatch-latency
// jitter: if the second event arrives at +4.99s (suppressed) and the third
// arrives at +10.01s, the intervening suppressed signal prevents quiet-period
// false reset so backoff still doubles from 5s to 10s and then 20s.
TEST(MultiSourceMemoryPressureMonitorTest,
     CobaltAdaptiveBackoff5sStormWithJitterDoesNotFalseReset) {
  base::test::TaskEnvironment task_environment{
      base::test::TaskEnvironment::TimeSource::MOCK_TIME};
  base::test::ScopedFeatureList feature_list;
  feature_list.InitAndEnableFeature(
      base::features::kCobaltAdaptiveMemoryPressureBackoff);

  MultiSourceMemoryPressureMonitor monitor;
  monitor.SetMemorySnapshotGetterForTesting(base::BindLambdaForTesting([]() {
    return MultiSourceMemoryPressureMonitor::MemorySnapshot{
        .process_bytes = 250ULL * 1024 * 1024,
        .system_available_bytes = 400ULL * 1024 * 1024,
    };
  }));

  int dispatch_count = 0;
  monitor.SetDispatchCallbackForTesting(base::BindLambdaForTesting(
      [&](base::MemoryPressureListener::MemoryPressureLevel) {
        ++dispatch_count;
      }));

  auto voter = monitor.CreateVoter();
  auto fire_critical = [&]() {
    voter->SetVote(base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_CRITICAL,
                   true);
    voter->SetVote(base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_NONE,
                   false);
  };

  fire_critical();  // t=0.00s -> dispatches (1), backoff=5s
  ASSERT_EQ(dispatch_count, 1);

  task_environment.FastForwardBy(base::Milliseconds(4990));
  fire_critical();  // t=4.99s -> suppressed (< 5s), updates last_signal_time_
  EXPECT_EQ(dispatch_count, 1);

  task_environment.FastForwardBy(base::Milliseconds(5020));
  fire_critical();  // t=10.01s -> dispatches (2), doubles backoff to 10s
  ASSERT_EQ(dispatch_count, 2);

  task_environment.FastForwardBy(base::Seconds(5));
  fire_critical();  // t=15.01s -> must be suppressed under 10s backoff
  EXPECT_EQ(dispatch_count, 2);

  task_environment.FastForwardBy(base::Seconds(5));
  fire_critical();  // t=20.01s -> dispatches (3), doubles backoff to 20s
  ASSERT_EQ(dispatch_count, 3);
}

// Covers Finch parameter overrides for CobaltAdaptiveMemoryPressureBackoff:
// custom initial_backoff_seconds, growth_bypass_mb, emergency_avail_mb, and
// emergency_avail_drop_mb must all take effect in place of compiled defaults.
TEST(MultiSourceMemoryPressureMonitorTest,
     CobaltAdaptiveBackoffRespectsCustomFeatureParams) {
  base::test::TaskEnvironment task_environment{
      base::test::TaskEnvironment::TimeSource::MOCK_TIME};
  base::test::ScopedFeatureList feature_list;
  feature_list.InitAndEnableFeatureWithParameters(
      base::features::kCobaltAdaptiveMemoryPressureBackoff,
      {
          {"CobaltAdaptiveMemoryPressureBackoff_initial_backoff_seconds", "2"},
          {"CobaltAdaptiveMemoryPressureBackoff_growth_bypass_mb", "8"},
          {"CobaltAdaptiveMemoryPressureBackoff_emergency_avail_mb", "48"},
          {"CobaltAdaptiveMemoryPressureBackoff_emergency_avail_drop_mb", "6"},
      });

  MultiSourceMemoryPressureMonitor monitor;
  MultiSourceMemoryPressureMonitor::MemorySnapshot snapshot{
      .process_bytes = 250ULL * 1024 * 1024,
      .system_available_bytes = 56ULL * 1024 * 1024,
  };
  monitor.SetMemorySnapshotGetterForTesting(
      base::BindLambdaForTesting([&]() { return snapshot; }));

  int dispatch_count = 0;
  monitor.SetDispatchCallbackForTesting(base::BindLambdaForTesting(
      [&](base::MemoryPressureListener::MemoryPressureLevel) {
        ++dispatch_count;
      }));

  auto voter = monitor.CreateVoter();
  auto fire_critical = [&]() {
    voter->SetVote(base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_CRITICAL,
                   true);
    voter->SetVote(base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_NONE,
                   false);
  };

  fire_critical();  // t=0s -> dispatches (1), custom initial_backoff = 2s
  ASSERT_EQ(dispatch_count, 1);

  task_environment.FastForwardBy(base::Seconds(1));
  fire_critical();  // +1s -> suppressed (< 2s)
  EXPECT_EQ(dispatch_count, 1);

  task_environment.FastForwardBy(base::Seconds(1));
  fire_critical();  // +2s -> dispatches (2), next backoff = 4s
  ASSERT_EQ(dispatch_count, 2);

  // +8 MiB growth bypasses custom 4s backoff immediately.
  task_environment.FastForwardBy(base::Seconds(1));
  snapshot.process_bytes += 8ULL * 1024 * 1024;
  fire_critical();  // dispatches (3)
  ASSERT_EQ(dispatch_count, 3);

  // Drop from 56 MiB -> 49 MiB stays above custom 48 MiB floor (suppressed).
  task_environment.FastForwardBy(base::Seconds(1));
  snapshot.system_available_bytes = 49ULL * 1024 * 1024;
  fire_critical();
  EXPECT_EQ(dispatch_count, 3);

  // Drop from 56 MiB -> 47 MiB (< 48 MiB floor and >= 6 MiB drop) bypasses.
  task_environment.FastForwardBy(base::Seconds(1));
  snapshot.system_available_bytes = 47ULL * 1024 * 1024;
  fire_critical();
  ASSERT_EQ(dispatch_count, 4);
}

// Covers tight-RAM embedded devices whose MemAvailable starts or lingers below
// 64 MiB without another 16 MiB drop: active backoff caps at initial_backoff
// (5s) and emits Cobalt.Memory.AdaptiveBackoffOutcome telemetry.
TEST(MultiSourceMemoryPressureMonitorTest,
     CobaltAdaptiveBackoffTightRamCapsBackoffAndEmitsOutcome) {
  base::test::TaskEnvironment task_environment{
      base::test::TaskEnvironment::TimeSource::MOCK_TIME};
  base::test::ScopedFeatureList feature_list;
  feature_list.InitAndEnableFeature(
      base::features::kCobaltAdaptiveMemoryPressureBackoff);
  base::HistogramTester histogram_tester;

  MultiSourceMemoryPressureMonitor monitor;
  MultiSourceMemoryPressureMonitor::MemorySnapshot snapshot{
      .process_bytes = 250ULL * 1024 * 1024,
      .system_available_bytes = 120ULL * 1024 * 1024,
  };
  monitor.SetMemorySnapshotGetterForTesting(
      base::BindLambdaForTesting([&]() { return snapshot; }));

  int dispatch_count = 0;
  monitor.SetDispatchCallbackForTesting(base::BindLambdaForTesting(
      [&](base::MemoryPressureListener::MemoryPressureLevel) {
        ++dispatch_count;
      }));

  auto voter = monitor.CreateVoter();
  auto fire_critical = [&]() {
    voter->SetVote(base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_CRITICAL,
                   true);
    voter->SetVote(base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_NONE,
                   false);
  };

  fire_critical();  // t=0s -> kDispatchedInitial, backoff=5s
  task_environment.FastForwardBy(base::Seconds(5));
  fire_critical();  // t=5s -> kDispatchedTimer, backoff=10s
  task_environment.FastForwardBy(base::Seconds(10));
  fire_critical();  // t=15s -> kDispatchedTimer, backoff=20s
  ASSERT_EQ(dispatch_count, 3);

  // MemAvailable falls to 48 MiB (< 64 MiB floor, >= 16 MiB drop): emergency
  // bypass fires immediately and resets backoff.
  task_environment.FastForwardBy(base::Seconds(2));
  snapshot.system_available_bytes = 48ULL * 1024 * 1024;
  fire_critical();  // t=17s -> kDispatchedEmergencyAvail (4)
  ASSERT_EQ(dispatch_count, 4);

  // While MemAvailable lingers at 46 MiB (< 64 MiB, only 2 MiB drop), ticks
  // stay capped at 5s rather than backing off to 10s/20s/60s.
  snapshot.system_available_bytes = 46ULL * 1024 * 1024;
  task_environment.FastForwardBy(base::Seconds(3));
  fire_critical();  // +3s -> kSuppressed
  EXPECT_EQ(dispatch_count, 4);
  task_environment.FastForwardBy(base::Seconds(2));
  fire_critical();  // +5s -> dispatches (5)
  ASSERT_EQ(dispatch_count, 5);
  task_environment.FastForwardBy(base::Seconds(5));
  fire_critical();  // +5s again -> dispatches (6) because tight RAM caps at 5s
  ASSERT_EQ(dispatch_count, 6);

  // Even if current_backoff_ is elevated on comfortable RAM and MemAvailable
  // drops to 55 MiB without hitting the 16 MiB drop threshold (e.g., from 68
  // MiB), tight RAM caps backoff from 10s to 5s and emits TightRamCap.
  snapshot.system_available_bytes = 68ULL * 1024 * 1024;
  task_environment.FastForwardBy(base::Seconds(5));
  fire_critical();  // dispatches (7), current_backoff_ becomes 10s
  ASSERT_EQ(dispatch_count, 7);
  task_environment.FastForwardBy(base::Seconds(5));
  snapshot.system_available_bytes = 55ULL * 1024 * 1024;
  fire_critical();  // 5s < 10s uncapped, 13 MiB < 16 MiB drop -> TightRamCap!
  ASSERT_EQ(dispatch_count, 8);

  histogram_tester.ExpectBucketCount(
      "Cobalt.Memory.AdaptiveBackoffOutcome",
      MultiSourceMemoryPressureMonitor::AdaptiveBackoffOutcome::
          kDispatchedInitial,
      1);
  histogram_tester.ExpectBucketCount(
      "Cobalt.Memory.AdaptiveBackoffOutcome",
      MultiSourceMemoryPressureMonitor::AdaptiveBackoffOutcome::
          kDispatchedEmergencyAvail,
      1);
  histogram_tester.ExpectBucketCount(
      "Cobalt.Memory.AdaptiveBackoffOutcome",
      MultiSourceMemoryPressureMonitor::AdaptiveBackoffOutcome::
          kDispatchedTightRamCap,
      1);
  histogram_tester.ExpectBucketCount(
      "Cobalt.Memory.AdaptiveBackoffOutcome",
      MultiSourceMemoryPressureMonitor::AdaptiveBackoffOutcome::kSuppressed, 1);
}
#endif

}  // namespace memory_pressure
