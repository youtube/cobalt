// Copyright 2019 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef COMPONENTS_MEMORY_PRESSURE_MULTI_SOURCE_MEMORY_PRESSURE_MONITOR_H_
#define COMPONENTS_MEMORY_PRESSURE_MULTI_SOURCE_MEMORY_PRESSURE_MONITOR_H_

#include "base/memory/memory_pressure_monitor.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "build/build_config.h"
#include "components/memory_pressure/memory_pressure_level_reporter.h"
#include "components/memory_pressure/memory_pressure_voter.h"

#if BUILDFLAG(IS_COBALT)
#include <cstdint>
#include <memory>

#include "base/functional/callback.h"
#include "base/process/process_metrics.h"
#endif

namespace memory_pressure {

class SystemMemoryPressureEvaluator;

// This is a specialization of a MemoryPressureMonitor that relies on a set of
// MemoryPressureVoters to determine the memory pressure state. The
// MemoryPressureVoteAggregator is in charge of receiving votes from these
// voters and notifying MemoryPressureListeners of the MemoryPressureLevel via
// the monitor's |dispatch_callback_|. The pressure level is calculated as the
// most critical of all votes collected.
// This class is not thread safe and should be used from a single sequence.
class MultiSourceMemoryPressureMonitor
    : public base::MemoryPressureMonitor,
      public MemoryPressureVoteAggregator::Delegate {
 public:
  using MemoryPressureLevel = base::MemoryPressureMonitor::MemoryPressureLevel;
  using DispatchCallback = base::MemoryPressureMonitor::DispatchCallback;

  MultiSourceMemoryPressureMonitor();
  ~MultiSourceMemoryPressureMonitor() override;

  MultiSourceMemoryPressureMonitor(const MultiSourceMemoryPressureMonitor&) =
      delete;
  MultiSourceMemoryPressureMonitor& operator=(
      const MultiSourceMemoryPressureMonitor&) = delete;

  // Start monitoring memory pressure by creating the platform-specific voter.
  // Does nothing on ChromeOS & Chromecast, for which there is no default
  // system evaluator implementations.
  void MaybeStartPlatformVoter();

  // MemoryPressureMonitor implementation.
  MemoryPressureLevel GetCurrentPressureLevel() const override;

  // Creates a MemoryPressureVoter to be owned/used by a source that wishes to
  // have input on the overall memory pressure level.
  std::unique_ptr<MemoryPressureVoter> CreateVoter();

  // Sets the system evaluator on platforms where no default implementation
  // exists, because of layering concerns (ChromeOS & Chromecast).
  void SetSystemEvaluator(
      std::unique_ptr<SystemMemoryPressureEvaluator> evaluator);

  // Allows tests to override the call to
  // `base::MemoryPressureListener::NotifyMemoryPressure` that is done whenever
  // `OnNotifyListenersRequested` is invoked.
  void SetDispatchCallbackForTesting(const DispatchCallback& callback);

#if BUILDFLAG(IS_COBALT)
  // Outcome of adaptive memory pressure backoff evaluation recorded to
  // Cobalt.Memory.AdaptiveBackoffOutcome.
  // These values are persisted to logs. Entries should not be renumbered and
  // numeric values should never be reused.
  // LINT.IfChange(CobaltAdaptiveMemoryPressureOutcome)
  enum class AdaptiveBackoffOutcome {
    kDispatchedInitial = 0,
    kDispatchedEscalation = 1,
    kDispatchedQuietRecovery = 2,
    kDispatchedGrowth = 3,
    kDispatchedEmergencyAvail = 4,
    kDispatchedTightRamCap = 5,
    kDispatchedTimer = 6,
    kSuppressed = 7,
    kMaxValue = kSuppressed,
  };
  // LINT.ThenChange(//tools/metrics/histograms/metadata/cobalt/enums.xml:CobaltAdaptiveMemoryPressureOutcome)

  struct MemorySnapshot {
    uint64_t process_bytes = 0;
    uint64_t system_available_bytes = 0;
  };
  using MemorySnapshotGetter = base::RepeatingCallback<MemorySnapshot()>;

  void SetMemorySnapshotGetterForTesting(MemorySnapshotGetter getter);

  // Pre-checks whether a one-shot evaluator signal at |level| would dispatch
  // under the current cooldown/backoff policy. When suppressed, records the
  // incoming signal timestamp, suppression count, and UMA outcome without
  // mutating aggregator votes so level-change reporting does not churn.
  bool TryPrepareOneShotSignal(MemoryPressureLevel level);

  uint64_t dispatch_count() const {
    DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
    return dispatch_count_;
  }

  size_t suppressed_notifications_for_testing() const {
    DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
    return suppressed_notifications_count_;
  }
#endif

  MemoryPressureVoteAggregator* aggregator_for_testing() {
    return &aggregator_;
  }

  SystemMemoryPressureEvaluator* system_evaluator_for_testing() {
    return system_evaluator_.get();
  }

 private:
  // Delegate implementation.
  void OnMemoryPressureLevelChanged(MemoryPressureLevel level) override;
  void OnNotifyListenersRequested() override;

  MemoryPressureLevel current_pressure_level_;

  DispatchCallback dispatch_callback_;

  MemoryPressureVoteAggregator aggregator_;

  std::unique_ptr<SystemMemoryPressureEvaluator> system_evaluator_;

#if BUILDFLAG(IS_COBALT)
  struct AdaptiveBackoffDecision {
    bool allow = false;
    AdaptiveBackoffOutcome outcome = AdaptiveBackoffOutcome::kSuppressed;
    base::TimeDelta next_backoff;
  };

  base::TimeDelta GetCooldownPeriod() const;
  MemorySnapshot ReadMemorySnapshot();
  AdaptiveBackoffDecision EvaluateAdaptiveBackoff(
      MemoryPressureLevel level,
      const MemorySnapshot& snapshot,
      base::TimeTicks now) const;

  // The timestamp of the last dispatched notification.
  base::TimeTicks last_dispatch_time_;

  // The pressure level of the last dispatched notification.
  MemoryPressureLevel last_dispatched_level_ =
      base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_NONE;

  std::unique_ptr<base::ProcessMetrics> process_metrics_;
  MemorySnapshotGetter memory_snapshot_getter_;
  base::TimeTicks last_signal_time_;
  base::TimeDelta current_backoff_;
  uint64_t last_dispatched_process_bytes_ = 0;
  uint64_t last_dispatched_avail_bytes_ = 0;
  uint64_t dispatch_count_ = 0;
  size_t suppressed_notifications_count_ = 0;
#endif

  // The timestamp of the last pressure change event.
  base::TimeTicks last_pressure_change_timestamp_;

  MemoryPressureLevelReporter level_reporter_;

  SEQUENCE_CHECKER(sequence_checker_);
};

}  // namespace memory_pressure

#endif  // COMPONENTS_MEMORY_PRESSURE_MULTI_SOURCE_MEMORY_PRESSURE_MONITOR_H_
