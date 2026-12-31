// Copyright 2019 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "components/memory_pressure/multi_source_memory_pressure_monitor.h"

#include "base/check_op.h"
#include "base/functional/bind.h"
#include "base/metrics/histogram_functions.h"
#include "base/metrics/histogram_macros.h"
#include "base/time/time.h"
#include "base/trace_event/base_tracing.h"
#include "base/tracing_buildflags.h"
#include "build/build_config.h"
#include "components/memory_pressure/system_memory_pressure_evaluator.h"

#if BUILDFLAG(ENABLE_BASE_TRACING)
#include "base/trace_event/memory_pressure_level_proto.h"  // no-presubmit-check
#endif

#if BUILDFLAG(IS_COBALT)
#include <algorithm>

#include "base/feature_list.h"
#include "base/features.h"
#include "base/process/process_metrics.h"
#endif

namespace memory_pressure {

MultiSourceMemoryPressureMonitor::MultiSourceMemoryPressureMonitor()
    : current_pressure_level_(
          base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_NONE),
      dispatch_callback_(base::BindRepeating(
          &base::MemoryPressureListener::NotifyMemoryPressure)),
      aggregator_(this),
      level_reporter_(current_pressure_level_) {}

MultiSourceMemoryPressureMonitor::~MultiSourceMemoryPressureMonitor() {
  // Destroy system evaluator early while the remaining members of this class
  // still exist. MultiSourceMemoryPressureMonitor implements
  // MemoryPressureVoteAggregator::Delegate, and
  // delegate_->OnMemoryPressureLevelChanged() gets indirectly called during
  // ~SystemMemoryPressureEvaluator().
  system_evaluator_.reset();
}

void MultiSourceMemoryPressureMonitor::MaybeStartPlatformVoter() {
  system_evaluator_ =
      SystemMemoryPressureEvaluator::CreateDefaultSystemEvaluator(this);
}

base::MemoryPressureListener::MemoryPressureLevel
MultiSourceMemoryPressureMonitor::GetCurrentPressureLevel() const {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  return current_pressure_level_;
}

std::unique_ptr<MemoryPressureVoter>
MultiSourceMemoryPressureMonitor::CreateVoter() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  return aggregator_.CreateVoter();
}

#if BUILDFLAG(IS_COBALT)
base::TimeDelta MultiSourceMemoryPressureMonitor::GetCooldownPeriod() const {
  if (base::FeatureList::IsEnabled(
          base::features::kCobaltMemoryPressureCooldown)) {
    int cooldown_sec =
        base::features::kCobaltMemoryPressureCooldownSeconds.Get();
    return base::Seconds(std::max(1, cooldown_sec));
  }
  return base::Seconds(60);
}

MultiSourceMemoryPressureMonitor::MemorySnapshot
MultiSourceMemoryPressureMonitor::ReadMemorySnapshot() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (memory_snapshot_getter_) {
    return memory_snapshot_getter_.Run();
  }

  MemorySnapshot snapshot;
  if (!process_metrics_) {
    process_metrics_ = base::ProcessMetrics::CreateCurrentProcessMetrics();
  }
  if (process_metrics_) {
    if (auto mem_info = process_metrics_->GetMemoryInfo();
        mem_info.has_value()) {
#if BUILDFLAG(IS_LINUX) || BUILDFLAG(IS_CHROMEOS) || BUILDFLAG(IS_ANDROID) || \
    BUILDFLAG(IS_FUCHSIA)
      // Note: rss_anon_bytes + vm_swap_bytes intentionally tracks Cobalt CPU
      // anonymous/swap footprint and excludes Mali/GPU driver allocations and
      // RssShmem, so GPU or media memory spikes rely on emergency_avail_drop
      // and the tight-RAM system_available_bytes cap.
      snapshot.process_bytes =
          mem_info->rss_anon_bytes + mem_info->vm_swap_bytes;
#elif BUILDFLAG(IS_APPLE)
      snapshot.process_bytes = mem_info->physical_footprint_bytes;
#elif BUILDFLAG(IS_WIN)
      snapshot.process_bytes = mem_info->private_bytes;
#endif
      if (snapshot.process_bytes == 0) {
        snapshot.process_bytes = mem_info->resident_set_bytes;
      }
    }
  }

#if BUILDFLAG(IS_LINUX) || BUILDFLAG(IS_CHROMEOS) || BUILDFLAG(IS_ANDROID) || \
    BUILDFLAG(IS_AIX)
  base::SystemMemoryInfoKB sys_info;
  if (base::GetSystemMemoryInfo(&sys_info) && sys_info.available > 0) {
    snapshot.system_available_bytes =
        static_cast<uint64_t>(sys_info.available) * 1024ULL;
  }
#endif
  return snapshot;
}
MultiSourceMemoryPressureMonitor::AdaptiveBackoffDecision
MultiSourceMemoryPressureMonitor::EvaluateAdaptiveBackoff(
    MemoryPressureLevel level,
    const MemorySnapshot& snapshot,
    base::TimeTicks now) const {
  base::TimeDelta max_backoff = GetCooldownPeriod();
  // When neither own-process nor system-available memory telemetry exists on a
  // platform, bound the silent window to 30 seconds so reclaim cannot stall.
  if (snapshot.process_bytes == 0 && snapshot.system_available_bytes == 0) {
    max_backoff = std::min(max_backoff, base::Seconds(30));
  }
  const base::TimeDelta initial_backoff = std::min(
      max_backoff,
      base::Seconds(std::max(
          1, base::features::kCobaltAdaptiveMemoryPressureInitialBackoffSeconds
                 .Get())));

  const bool first_dispatch = last_dispatch_time_.is_null();
  bool quiet_recovered = false;
  base::TimeDelta uncapped_backoff = initial_backoff;
  base::TimeDelta active_backoff = initial_backoff;
  if (!first_dispatch) {
    uncapped_backoff = current_backoff_.is_positive()
                           ? std::min(current_backoff_, max_backoff)
                           : initial_backoff;
    active_backoff = uncapped_backoff;
    // Measure quiet gaps from the previous incoming signal (including
    // suppressed storm ticks) with a floor above the 10s periodic evaluator
    // poll cadence so active storms cannot false-reset backoff.
    const base::TimeDelta quiet_threshold =
        std::max(active_backoff * 2, base::Seconds(15));
    quiet_recovered = !last_signal_time_.is_null() &&
                      (now - last_signal_time_) >= quiet_threshold;
  }

  const bool is_escalation = level > last_dispatched_level_;
  const uint64_t growth_threshold =
      static_cast<uint64_t>(
          std::max(1, base::features::kCobaltAdaptiveMemoryPressureGrowthBypassMb
                          .Get())) *
      1024ULL * 1024ULL;
  const bool process_grew =
      !first_dispatch && snapshot.process_bytes > 0 &&
      last_dispatched_process_bytes_ > 0 &&
      snapshot.process_bytes > last_dispatched_process_bytes_ &&
      (snapshot.process_bytes - last_dispatched_process_bytes_) >=
          growth_threshold;

  const uint64_t avail_floor =
      static_cast<uint64_t>(std::max(
          0, base::features::kCobaltAdaptiveMemoryPressureEmergencyAvailMb
                 .Get())) *
      1024ULL * 1024ULL;
  const uint64_t avail_drop =
      static_cast<uint64_t>(std::max(
          1, base::features::kCobaltAdaptiveMemoryPressureEmergencyAvailDropMb
                 .Get())) *
      1024ULL * 1024ULL;
  const bool tight_ram_avail = avail_floor > 0 &&
                               snapshot.system_available_bytes > 0 &&
                               snapshot.system_available_bytes < avail_floor;
  if (tight_ram_avail) {
    // On tight-RAM devices already below avail_floor, cap backoff to
    // initial_backoff so OOM-bound devices do not wait for another full
    // avail_drop before reclaiming.
    active_backoff = std::min(active_backoff, initial_backoff);
  }
  const bool emergency_avail_drop =
      !first_dispatch && tight_ram_avail && last_dispatched_avail_bytes_ > 0 &&
      last_dispatched_avail_bytes_ > snapshot.system_available_bytes &&
      (last_dispatched_avail_bytes_ - snapshot.system_available_bytes) >=
          avail_drop;

  const bool backoff_elapsed =
      !first_dispatch && (now - last_dispatch_time_) >= active_backoff;

  if (!first_dispatch && !is_escalation && !process_grew &&
      !emergency_avail_drop && !backoff_elapsed) {
    return AdaptiveBackoffDecision{
        .allow = false,
        .outcome = AdaptiveBackoffOutcome::kSuppressed,
        .next_backoff = active_backoff,
    };
  }

  AdaptiveBackoffOutcome outcome = AdaptiveBackoffOutcome::kDispatchedTimer;
  if (first_dispatch) {
    outcome = AdaptiveBackoffOutcome::kDispatchedInitial;
  } else if (is_escalation) {
    outcome = AdaptiveBackoffOutcome::kDispatchedEscalation;
  } else if (emergency_avail_drop) {
    outcome = AdaptiveBackoffOutcome::kDispatchedEmergencyAvail;
  } else if (process_grew) {
    outcome = AdaptiveBackoffOutcome::kDispatchedGrowth;
  } else if (quiet_recovered) {
    outcome = AdaptiveBackoffOutcome::kDispatchedQuietRecovery;
  } else if (tight_ram_avail &&
             (now - last_dispatch_time_) < uncapped_backoff) {
    outcome = AdaptiveBackoffOutcome::kDispatchedTightRamCap;
  }

  const bool reset_backoff = first_dispatch || is_escalation ||
                             emergency_avail_drop || quiet_recovered ||
                             tight_ram_avail;
  // Keep active_backoff intact across process_grew bypasses: sustained leaks or
  // OOM ramps continue to bypass immediately on every growth step, while
  // transient spikes that stabilize avoid re-entering a 5s->10s->20s->40s loop.
  base::TimeDelta next_backoff;
  if (reset_backoff) {
    next_backoff = initial_backoff;
  } else if (process_grew) {
    next_backoff = active_backoff;
  } else {
    next_backoff = std::min(max_backoff, active_backoff * 2);
  }

  return AdaptiveBackoffDecision{
      .allow = true,
      .outcome = outcome,
      .next_backoff = next_backoff,
  };
}

bool MultiSourceMemoryPressureMonitor::TryPrepareOneShotSignal(
    MemoryPressureLevel level) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  const base::TimeTicks now = base::TimeTicks::Now();

  if (!base::FeatureList::IsEnabled(
          base::features::kCobaltAdaptiveMemoryPressureBackoff)) {
    const base::TimeDelta max_backoff = GetCooldownPeriod();
    const bool is_in_cooldown =
        !last_dispatch_time_.is_null() &&
        (now - last_dispatch_time_) < max_backoff;
    const bool is_escalation = level > last_dispatched_level_;
    if (is_in_cooldown && !is_escalation) {
      ++suppressed_notifications_count_;
      return false;
    }
    return true;
  }

  const MemorySnapshot snapshot = ReadMemorySnapshot();
  const AdaptiveBackoffDecision decision =
      EvaluateAdaptiveBackoff(level, snapshot, now);
  if (!decision.allow) {
    last_signal_time_ = now;
    ++suppressed_notifications_count_;
    base::UmaHistogramEnumeration("Cobalt.Memory.AdaptiveBackoffOutcome",
                                  decision.outcome);
    return false;
  }
  return true;
}
#endif

void MultiSourceMemoryPressureMonitor::OnMemoryPressureLevelChanged(
    base::MemoryPressureListener::MemoryPressureLevel level) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  DCHECK_NE(current_pressure_level_, level);

  level_reporter_.OnMemoryPressureLevelChanged(level);

  TRACE_EVENT_INSTANT(
      "base", "MultiSourceMemoryPressureMonitor::OnMemoryPressureLevelChanged",
      [&](perfetto::EventContext ctx) {
        auto* event = ctx.event<perfetto::protos::pbzero::ChromeTrackEvent>();
        auto* data = event->set_chrome_memory_pressure_notification();
        data->set_level(
            base::trace_event::MemoryPressureLevelToTraceEnum(level));
      });

  current_pressure_level_ = level;
}

void MultiSourceMemoryPressureMonitor::OnNotifyListenersRequested() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
#if BUILDFLAG(IS_COBALT)
  const base::TimeTicks now = base::TimeTicks::Now();

  if (!base::FeatureList::IsEnabled(
          base::features::kCobaltAdaptiveMemoryPressureBackoff)) {
    const base::TimeDelta max_backoff = GetCooldownPeriod();
    const bool is_in_cooldown = !last_dispatch_time_.is_null() &&
                                (now - last_dispatch_time_) < max_backoff;
    const bool is_escalation = current_pressure_level_ > last_dispatched_level_;
    if (is_in_cooldown && !is_escalation) {
      ++suppressed_notifications_count_;
      return;
    }
    last_dispatch_time_ = now;
    last_dispatched_level_ = current_pressure_level_;
    ++dispatch_count_;
    dispatch_callback_.Run(current_pressure_level_);
    return;
  }

  const MemorySnapshot snapshot = ReadMemorySnapshot();
  const AdaptiveBackoffDecision decision =
      EvaluateAdaptiveBackoff(current_pressure_level_, snapshot, now);
  last_signal_time_ = now;

  base::UmaHistogramEnumeration("Cobalt.Memory.AdaptiveBackoffOutcome",
                                decision.outcome);
  if (!decision.allow) {
    ++suppressed_notifications_count_;
    return;
  }

  current_backoff_ = decision.next_backoff;
  last_dispatch_time_ = now;
  last_dispatched_level_ = current_pressure_level_;
  if (snapshot.process_bytes > 0) {
    last_dispatched_process_bytes_ = snapshot.process_bytes;
  }
  if (snapshot.system_available_bytes > 0) {
    last_dispatched_avail_bytes_ = snapshot.system_available_bytes;
  }
  ++dispatch_count_;
  dispatch_callback_.Run(current_pressure_level_);
#else
  dispatch_callback_.Run(current_pressure_level_);
#endif
}

#if BUILDFLAG(IS_COBALT)
void MultiSourceMemoryPressureMonitor::SetMemorySnapshotGetterForTesting(
    MemorySnapshotGetter getter) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  memory_snapshot_getter_ = std::move(getter);
}
#endif

void MultiSourceMemoryPressureMonitor::SetSystemEvaluator(
    std::unique_ptr<SystemMemoryPressureEvaluator> evaluator) {
  DCHECK(!system_evaluator_);
  system_evaluator_ = std::move(evaluator);
}

void MultiSourceMemoryPressureMonitor::SetDispatchCallbackForTesting(
    const DispatchCallback& callback) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  // Must be called before `Start()`.
  DCHECK(!system_evaluator_);
  dispatch_callback_ = callback;
}

}  // namespace memory_pressure
