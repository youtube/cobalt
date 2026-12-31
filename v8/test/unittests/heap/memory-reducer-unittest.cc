// Copyright 2014 the V8 project authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include <limits>

#include "src/flags/flags.h"
#include "src/heap/memory-reducer.h"
#include "testing/gtest/include/gtest/gtest.h"

#if BUILDFLAG(IS_COBALT)
#include "test/common/flag-utils.h"
#endif  // BUILDFLAG(IS_COBALT)

namespace v8 {
namespace internal {

MemoryReducer::Event MarkCompactEvent(double time_ms,
                                      bool next_gc_likely_to_collect_more,
                                      size_t committed_memory) {
  MemoryReducer::Event event;
  event.type = MemoryReducer::kMarkCompact;
  event.time_ms = time_ms;
  event.next_gc_likely_to_collect_more = next_gc_likely_to_collect_more;
  event.committed_memory = committed_memory;
  event.is_frozen = false;
  return event;
}

MemoryReducer::Event MarkCompactEventGarbageLeft(double time_ms,
                                                 size_t committed_memory) {
  return MarkCompactEvent(time_ms, true, committed_memory);
}

MemoryReducer::Event MarkCompactEventNoGarbageLeft(double time_ms,
                                                   size_t committed_memory) {
  return MarkCompactEvent(time_ms, false, committed_memory);
}


MemoryReducer::Event TimerEvent(double time_ms,
                                bool should_start_incremental_gc,
                                bool can_start_incremental_gc) {
  MemoryReducer::Event event;
  event.type = MemoryReducer::kTimer;
  event.time_ms = time_ms;
  event.should_start_incremental_gc = should_start_incremental_gc;
  event.can_start_incremental_gc = can_start_incremental_gc;
  event.is_frozen = false;
  return event;
}

MemoryReducer::Event TimerEventLowAllocationRate(double time_ms) {
  return TimerEvent(time_ms, true, true);
}


MemoryReducer::Event TimerEventHighAllocationRate(double time_ms) {
  return TimerEvent(time_ms, false, true);
}


MemoryReducer::Event TimerEventPendingGC(double time_ms) {
  return TimerEvent(time_ms, true, false);
}

MemoryReducer::Event PossibleGarbageEvent(double time_ms) {
  MemoryReducer::Event event;
  event.type = MemoryReducer::kPossibleGarbage;
  event.time_ms = time_ms;
  return event;
}


TEST(MemoryReducer, FromDoneToDone) {
  MemoryReducer::State state0(MemoryReducer::State::CreateDone(1.0, 0)),
      state1(MemoryReducer::State::CreateDone(1.0, 0));

  state1 = MemoryReducer::Step(state0, TimerEventLowAllocationRate(0));
  EXPECT_EQ(MemoryReducer::kDone, state1.id());

  state1 = MemoryReducer::Step(state0, TimerEventHighAllocationRate(0));
  EXPECT_EQ(MemoryReducer::kDone, state1.id());

  state1 = MemoryReducer::Step(state0, TimerEventPendingGC(0));
  EXPECT_EQ(MemoryReducer::kDone, state1.id());

  state1 = MemoryReducer::Step(
      state0,
      MarkCompactEventGarbageLeft(0, MemoryReducer::kCommittedMemoryDelta - 1));
  EXPECT_EQ(MemoryReducer::kDone, state1.id());

  state0 = MemoryReducer::State::CreateDone(1, 1000 * MB);
  state1 = MemoryReducer::Step(
      state0, MarkCompactEventGarbageLeft(
                  0, static_cast<size_t>(
                         1000 * MB * MemoryReducer::kCommittedMemoryFactor) -
                         1));
  EXPECT_EQ(MemoryReducer::kDone, state1.id());
}


TEST(MemoryReducer, FromDoneToWait) {
  if (!v8_flags.incremental_marking) return;

  MemoryReducer::State state0(MemoryReducer::State::CreateDone(1.0, 0)),
      state1(MemoryReducer::State::CreateDone(1.0, 0));

  state1 = MemoryReducer::Step(
      state0,
      MarkCompactEventGarbageLeft(2, MemoryReducer::kCommittedMemoryDelta));
  EXPECT_EQ(MemoryReducer::kWait, state1.id());
  EXPECT_EQ(v8_flags.gc_memory_reducer_start_delay_ms + 2,
            state1.next_gc_start_ms());
  EXPECT_EQ(0, state1.started_gcs());
  EXPECT_EQ(2, state1.last_gc_time_ms());

  state1 = MemoryReducer::Step(
      state0,
      MarkCompactEventNoGarbageLeft(2, MemoryReducer::kCommittedMemoryDelta));
  EXPECT_EQ(MemoryReducer::kWait, state1.id());
  EXPECT_EQ(v8_flags.gc_memory_reducer_start_delay_ms + 2,
            state1.next_gc_start_ms());
  EXPECT_EQ(0, state1.started_gcs());
  EXPECT_EQ(2, state1.last_gc_time_ms());

  state1 = MemoryReducer::Step(state0, PossibleGarbageEvent(0));
  EXPECT_EQ(MemoryReducer::kWait, state1.id());
  EXPECT_EQ(v8_flags.gc_memory_reducer_start_delay_ms,
            state1.next_gc_start_ms());
  EXPECT_EQ(0, state1.started_gcs());
  EXPECT_EQ(state0.last_gc_time_ms(), state1.last_gc_time_ms());

  state0 = MemoryReducer::State::CreateDone(1, 1000 * MB);
  state1 = MemoryReducer::Step(
      state0, MarkCompactEventGarbageLeft(
                  2, static_cast<size_t>(
                         1000 * MB * MemoryReducer::kCommittedMemoryFactor)));
  EXPECT_EQ(MemoryReducer::kWait, state1.id());
  EXPECT_EQ(v8_flags.gc_memory_reducer_start_delay_ms + 2,
            state1.next_gc_start_ms());
  EXPECT_EQ(0, state1.started_gcs());
  EXPECT_EQ(2, state1.last_gc_time_ms());
}


TEST(MemoryReducer, FromWaitToWait) {
  if (!v8_flags.incremental_marking) return;

  MemoryReducer::State state0(MemoryReducer::State::CreateWait(
      MemoryReducer::MaxNumberOfGCs() - 1, 1000.0, 1)),
      state1(MemoryReducer::State::CreateDone(1.0, 0));

  state1 = MemoryReducer::Step(state0, PossibleGarbageEvent(2000));
  EXPECT_EQ(MemoryReducer::kWait, state1.id());
  EXPECT_EQ(state0.next_gc_start_ms(), state1.next_gc_start_ms());
  EXPECT_EQ(state0.started_gcs(), state1.started_gcs());

  state1 = MemoryReducer::Step(
      state0, TimerEventLowAllocationRate(state0.next_gc_start_ms() - 1));
  EXPECT_EQ(MemoryReducer::kWait, state1.id());
  EXPECT_EQ(state0.next_gc_start_ms(), state1.next_gc_start_ms());
  EXPECT_EQ(state0.started_gcs(), state1.started_gcs());

  state1 = MemoryReducer::Step(state0, TimerEventHighAllocationRate(2000));
  EXPECT_EQ(MemoryReducer::kWait, state1.id());
  EXPECT_EQ(2000 + MemoryReducer::kLongDelayMs, state1.next_gc_start_ms());
  EXPECT_EQ(state0.started_gcs(), state1.started_gcs());

  state1 = MemoryReducer::Step(state0, TimerEventPendingGC(2000));
  EXPECT_EQ(MemoryReducer::kWait, state1.id());
  EXPECT_EQ(2000 + MemoryReducer::kLongDelayMs, state1.next_gc_start_ms());
  EXPECT_EQ(state0.started_gcs(), state1.started_gcs());

  state1 = MemoryReducer::Step(state0, MarkCompactEventGarbageLeft(2000, 0));
  EXPECT_EQ(MemoryReducer::kWait, state1.id());
  EXPECT_EQ(2000 + MemoryReducer::kLongDelayMs, state1.next_gc_start_ms());
  EXPECT_EQ(state0.started_gcs(), state1.started_gcs());
  EXPECT_EQ(2000, state1.last_gc_time_ms());

  state1 = MemoryReducer::Step(state0, MarkCompactEventNoGarbageLeft(2000, 0));
  EXPECT_EQ(MemoryReducer::kWait, state1.id());
  EXPECT_EQ(2000 + MemoryReducer::kLongDelayMs, state1.next_gc_start_ms());
  EXPECT_EQ(state0.started_gcs(), state1.started_gcs());
  EXPECT_EQ(2000, state1.last_gc_time_ms());

  state0 = MemoryReducer::State::CreateWait(MemoryReducer::MaxNumberOfGCs() - 1,
                                            1000.0, 0);

  state1 = MemoryReducer::Step(
      state0,
      TimerEventHighAllocationRate(MemoryReducer::kWatchdogDelayMs + 1));
  EXPECT_EQ(MemoryReducer::kWait, state1.id());
  EXPECT_EQ(MemoryReducer::kWatchdogDelayMs + 1 + MemoryReducer::kLongDelayMs,
            state1.next_gc_start_ms());
  EXPECT_EQ(state0.started_gcs(), state1.started_gcs());
  EXPECT_EQ(state0.last_gc_time_ms(), state1.last_gc_time_ms());

  state0 = MemoryReducer::State::CreateWait(MemoryReducer::MaxNumberOfGCs() - 1,
                                            1000.0, 1);
  state1 = MemoryReducer::Step(state0, TimerEventHighAllocationRate(2000));
  EXPECT_EQ(MemoryReducer::kWait, state1.id());
  EXPECT_EQ(2000 + MemoryReducer::kLongDelayMs, state1.next_gc_start_ms());
  EXPECT_EQ(state0.started_gcs(), state1.started_gcs());
  EXPECT_EQ(state0.last_gc_time_ms(), state1.last_gc_time_ms());
}


TEST(MemoryReducer, FromWaitToRun) {
  if (!v8_flags.incremental_marking) return;

  MemoryReducer::State state0(MemoryReducer::State::CreateWait(0, 1000.0, 1)),
      state1(MemoryReducer::State::CreateDone(1.0, 0));

  state1 = MemoryReducer::Step(
      state0, TimerEventLowAllocationRate(state0.next_gc_start_ms() + 1));
  EXPECT_EQ(MemoryReducer::kRun, state1.id());
  EXPECT_EQ(state0.started_gcs() + 1, state1.started_gcs());

  state1 = MemoryReducer::Step(
      state0,
      TimerEventHighAllocationRate(MemoryReducer::kWatchdogDelayMs + 2));
  EXPECT_EQ(MemoryReducer::kRun, state1.id());
  EXPECT_EQ(state0.started_gcs() + 1, state1.started_gcs());
}


TEST(MemoryReducer, FromWaitToDone) {
  if (!v8_flags.incremental_marking) return;
  if (MemoryReducer::MaxNumberOfGCs() <= 1) return;

  MemoryReducer::State state0(MemoryReducer::State::CreateWait(
      MemoryReducer::MaxNumberOfGCs(), 0.0, 1)),
      state1(MemoryReducer::State::CreateDone(1.0, 0));

  state1 = MemoryReducer::Step(state0, TimerEventLowAllocationRate(2000));
  EXPECT_EQ(MemoryReducer::kDone, state1.id());
  EXPECT_EQ(state0.last_gc_time_ms(), state1.last_gc_time_ms());

  state1 = MemoryReducer::Step(state0, TimerEventHighAllocationRate(2000));
  EXPECT_EQ(MemoryReducer::kDone, state1.id());
  EXPECT_EQ(state0.last_gc_time_ms(), state1.last_gc_time_ms());

  state1 = MemoryReducer::Step(state0, TimerEventPendingGC(2000));
  EXPECT_EQ(MemoryReducer::kDone, state1.id());
  EXPECT_EQ(state0.last_gc_time_ms(), state1.last_gc_time_ms());
}


TEST(MemoryReducer, FromRunToRun) {
  if (!v8_flags.incremental_marking) return;

  MemoryReducer::State state0(MemoryReducer::State::CreateRun(1)),
      state1(MemoryReducer::State::CreateDone(1.0, 0));

  state1 = MemoryReducer::Step(state0, TimerEventLowAllocationRate(2000));
  EXPECT_EQ(MemoryReducer::kRun, state1.id());
  EXPECT_EQ(state0.started_gcs(), state1.started_gcs());

  state1 = MemoryReducer::Step(state0, TimerEventHighAllocationRate(2000));
  EXPECT_EQ(MemoryReducer::kRun, state1.id());
  EXPECT_EQ(state0.started_gcs(), state1.started_gcs());

  state1 = MemoryReducer::Step(state0, TimerEventPendingGC(2000));
  EXPECT_EQ(MemoryReducer::kRun, state1.id());
  EXPECT_EQ(state0.started_gcs(), state1.started_gcs());

  state1 = MemoryReducer::Step(state0, PossibleGarbageEvent(2000));
  EXPECT_EQ(MemoryReducer::kRun, state1.id());
  EXPECT_EQ(state0.started_gcs(), state1.started_gcs());
}


TEST(MemoryReducer, FromRunToDone) {
  if (!v8_flags.incremental_marking) return;

  const int started_gcs = MemoryReducer::MaxNumberOfGCs() > 1 ? 2 : 1;
  MemoryReducer::State state0(MemoryReducer::State::CreateRun(started_gcs));
  MemoryReducer::State state1 =
      MemoryReducer::Step(state0, MarkCompactEventNoGarbageLeft(2000, 0));
  EXPECT_EQ(MemoryReducer::kDone, state1.id());
  EXPECT_EQ(2000, state1.last_gc_time_ms());

  state0 = MemoryReducer::State::CreateRun(MemoryReducer::MaxNumberOfGCs());

  state1 = MemoryReducer::Step(state0, MarkCompactEventGarbageLeft(2000, 0));
  EXPECT_EQ(MemoryReducer::kDone, state1.id());
}


TEST(MemoryReducer, FromRunToWait) {
  if (!v8_flags.incremental_marking) return;
  if (MemoryReducer::MaxNumberOfGCs() <= 1) return;

  MemoryReducer::State state0(MemoryReducer::State::CreateRun(2)),
      state1(MemoryReducer::State::CreateDone(1.0, 0));

  if (MemoryReducer::MaxNumberOfGCs() > 2) {
    state1 = MemoryReducer::Step(state0, MarkCompactEventGarbageLeft(2000, 0));
    EXPECT_EQ(MemoryReducer::kWait, state1.id());
    EXPECT_EQ(2000 + MemoryReducer::kShortDelayMs, state1.next_gc_start_ms());
    EXPECT_EQ(state0.started_gcs(), state1.started_gcs());
    EXPECT_EQ(2000, state1.last_gc_time_ms());
  }

  state0 = MemoryReducer::State::CreateRun(1);

  state1 = MemoryReducer::Step(state0, MarkCompactEventNoGarbageLeft(2000, 0));
  EXPECT_EQ(MemoryReducer::kWait, state1.id());
  EXPECT_EQ(2000 + MemoryReducer::kShortDelayMs, state1.next_gc_start_ms());
  EXPECT_EQ(state0.started_gcs(), state1.started_gcs());
  EXPECT_EQ(2000, state1.last_gc_time_ms());
}

TEST(MemoryReducer, FromWaitToRunFrozen) {
  if (!v8_flags.incremental_marking) return;

  MemoryReducer::State state0(MemoryReducer::State::CreateWait(0, 1000.0, 1));

  MemoryReducer::Event event =
      TimerEventLowAllocationRate(state0.next_gc_start_ms() + 1);
  event.is_frozen = true;

  MemoryReducer::State state1 = MemoryReducer::Step(state0, event);
  EXPECT_EQ(MemoryReducer::kDone, state1.id());
}

TEST(MemoryReducer, FromRunToDoneFrozen) {
  if (!v8_flags.incremental_marking) return;
  if (MemoryReducer::MaxNumberOfGCs() <= 1) return;

  MemoryReducer::State state0(MemoryReducer::State::CreateRun(1));

  MemoryReducer::Event event = MarkCompactEventNoGarbageLeft(2000, 0);
  event.is_frozen = true;

  MemoryReducer::State state1 = MemoryReducer::Step(state0, event);
  EXPECT_EQ(MemoryReducer::kDone, state1.id());
}

#if BUILDFLAG(IS_COBALT)
// Covers the user browsing journey where Oilpan (CppHeap) memory grows across
// UI screens while the V8 JS heap remains below upstream's 10 MB wake delta:
// enabling --memory-reducer-cpp-heap-delta-mb wakes MemoryReducer from kDone at
// the configured delta while keeping large-heap 1.1x factor gating intact.
TEST(MemoryReducer, CppHeapDeltaFlagWakesFromDoneAtCustomThreshold) {
  if (!v8_flags.incremental_marking || !v8_flags.memory_reducer) return;

  const MemoryReducer::State done_20mb =
      MemoryReducer::State::CreateDone(1.0, 20 * MB);

  // Disabled control (delta = 0): upstream 10 MB delta applies.
  {
    FlagScope<int> delta_flag(&v8_flags.memory_reducer_cpp_heap_delta_mb, 0);
    MemoryReducer::State stay_done = MemoryReducer::Step(
        done_20mb, MarkCompactEventNoGarbageLeft(2.0, 26 * MB));
    EXPECT_EQ(MemoryReducer::kDone, stay_done.id());

    MemoryReducer::State wake = MemoryReducer::Step(
        done_20mb, MarkCompactEventNoGarbageLeft(2.0, 30 * MB));
    EXPECT_EQ(MemoryReducer::kWait, wake.id());
  }

  // Enabled with custom 6 MB delta: stays kDone below 26 MB, wakes at 26 MB.
  {
    FlagScope<int> delta_flag(&v8_flags.memory_reducer_cpp_heap_delta_mb, 6);
    MemoryReducer::State below = MemoryReducer::Step(
        done_20mb, MarkCompactEventNoGarbageLeft(2.0, 26 * MB - 1));
    EXPECT_EQ(MemoryReducer::kDone, below.id());

    MemoryReducer::State at_threshold = MemoryReducer::Step(
        done_20mb, MarkCompactEventNoGarbageLeft(2.0, 26 * MB));
    EXPECT_EQ(MemoryReducer::kWait, at_threshold.id());
    EXPECT_EQ(2.0 + MemoryReducer::kLongDelayMs,
              at_threshold.next_gc_start_ms());

    // Large heap: 1.1x growth factor (110 MB) still gates above +6 MB (106 MB).
    const MemoryReducer::State done_100mb =
        MemoryReducer::State::CreateDone(1.0, 100 * MB);
    EXPECT_EQ(MemoryReducer::kDone,
              MemoryReducer::Step(done_100mb,
                                  MarkCompactEventNoGarbageLeft(2.0, 106 * MB))
                  .id());
    EXPECT_EQ(MemoryReducer::kWait,
              MemoryReducer::Step(done_100mb,
                                  MarkCompactEventNoGarbageLeft(2.0, 110 * MB))
                  .id());
  }
}

// Covers active foreground scrolling/navigation where continuous allocation
// keeps the mutator busy past the 100s watchdog window: enabling
// --memory-reducer-skip-watchdog-on-high-alloc defers MemoryReducer instead of
// forcing a watchdog GC mid-scroll, while still running when allocation drops.
TEST(MemoryReducer, SkipWatchdogOnHighAllocDefersRunDuringActiveAllocation) {
  if (!v8_flags.incremental_marking || !v8_flags.memory_reducer) return;

  const MemoryReducer::State wait_state =
      MemoryReducer::State::CreateWait(0, 1000.0, 1.0);
  const double after_watchdog_ms = MemoryReducer::kWatchdogDelayMs + 2.0;

  // Control: watchdog forces kRun during high allocation when flag is false.
  {
    FlagScope<bool> skip_watchdog(
        &v8_flags.memory_reducer_skip_watchdog_on_high_alloc, false);
    MemoryReducer::State forced = MemoryReducer::Step(
        wait_state, TimerEventHighAllocationRate(after_watchdog_ms));
    EXPECT_EQ(MemoryReducer::kRun, forced.id());
  }

  // Enabled: watchdog does not force kRun during high allocation, deferring
  // another kLongDelayMs instead; low allocation still transitions to kRun.
  {
    FlagScope<bool> skip_watchdog(
        &v8_flags.memory_reducer_skip_watchdog_on_high_alloc, true);
    MemoryReducer::State deferred = MemoryReducer::Step(
        wait_state, TimerEventHighAllocationRate(after_watchdog_ms));
    EXPECT_EQ(MemoryReducer::kWait, deferred.id());
    EXPECT_EQ(after_watchdog_ms + MemoryReducer::kLongDelayMs,
              deferred.next_gc_start_ms());

    MemoryReducer::State idle_run = MemoryReducer::Step(
        wait_state,
        TimerEventLowAllocationRate(wait_state.next_gc_start_ms() + 1.0));
    EXPECT_EQ(MemoryReducer::kRun, idle_run.id());
  }
}
#endif

}  // namespace internal
}  // namespace v8
