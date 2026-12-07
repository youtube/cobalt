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

#ifndef COBALT_BROWSER_METRICS_COBALT_STABILITY_METRICS_HELPER_H_
#define COBALT_BROWSER_METRICS_COBALT_STABILITY_METRICS_HELPER_H_

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

#include "base/files/file_path.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/scoped_refptr.h"
#include "base/process/process_handle.h"
#include "base/sequence_checker.h"
#include "base/task/sequenced_task_runner.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "build/build_config.h"

namespace base {
class GlobalHistogramAllocator;
}  // namespace base

#if BUILDFLAG(IS_ANDROID)
#include "cobalt/browser/metrics/cobalt_process_state_summary_manager.h"
#endif

namespace cobalt {

#if BUILDFLAG(IS_ANDROID)
// Emits pre-joined memory and stability histograms for a prior session snapshot
// according to |exit_reason|.
void EmitPriorSessionExitSummaryHistograms(
    int exit_reason,
    const ProcessStateSummaryData& summary);
#endif

// Returns the total size in bytes of all .pma files in |metrics_dir|.
int64_t GetTotalStabilityMetricsPmaDirSizeBytes(
    const base::FilePath& metrics_dir);

// Ensures that the total size of .pma files in |metrics_dir| plus
// |bytes_to_add| does not exceed |max_total_bytes|. If the budget is exceeded,
// prunes the oldest .pma files (and any invalid .pma files) until the budget is
// satisfied. Returns true if the budget is satisfied, or false if it cannot be
// met.
bool EnsurePmaDirectoryBudget(const base::FilePath& metrics_dir,
                              const std::string& expected_allocator_name,
                              int64_t max_total_bytes,
                              int64_t bytes_to_add);

// Action taken on each prior-session .pma file encountered in
// ClearOtherStabilityMetricsPmaFiles().
// These values are persisted to logs (CobaltStabilityPmaFileAction in
// enums.xml). Entries should not be renumbered and numeric values should
// never be reused.
enum class StabilityPmaFileAction {
  kMergedAndDeleted = 0,
  kAlreadyMarkedDeleted = 1,
  kCorruptOrUnacceptableDeleted = 2,
  kInvalidFileNameDeleted = 3,
  kMaxValue = kInvalidFileNameDeleted,
};

// Reads all persistent memory allocator (.pma) files in |metrics_dir|
// matching |expected_allocator_name| (excluding |current_pid|) into memory by
// merging their histogram deltas into the global StatisticsRecorder, and then
// removes them from disk. Also removes any corrupt, invalid, or mismatched
// .pma files, while preserving active files matching |current_pid|.
void ClearOtherStabilityMetricsPmaFiles(
    const base::FilePath& metrics_dir,
    const std::string& expected_allocator_name,
    base::ProcessId current_pid = base::kNullProcessId);

// Initial delay after PreMainMessageLoopRun() before the first periodic
// stability PMA snapshot is flushed (+15 s: after +10 s StartupWriteKB and
// before +30 s delayed storage cleanup).
inline constexpr base::TimeDelta kInitialStabilityPmaFlushDelay =
    base::Seconds(15);

// Short coalescing delay used by `RequestExitFlush()` on `h5vcc.system.exit()`
// so `PerformExitStrategy()` (Android `moveTaskToBack()` -> `onPause()`,
// Starboard `Conceal` -> `DoBlur()`, or `Stop` -> `PostMainMessageLoopRun()`)
// cancels the fallback and issues a single uncontended PMA flush after the
// pause cookie/LocalStorage flush completes, instead of double-flushing.
inline constexpr base::TimeDelta kExitStabilityPmaFlushDelay =
    base::Milliseconds(750);

// Returns the configured periodic flush interval for
// `kCobaltStabilityPmaPeriodicFlush`, clamped to [30 s, 3600 s].
base::TimeDelta GetStabilityPmaFlushInterval();

// Writes |allocator|'s active used() bytes (up to 128 KiB) atomically via
// ImportantFileWriter using a TSan-safe snapshot of the allocator memory.
// Skips the write when |force| is false and the snapshot contents match
// |last_flushed_hash|. Updates |last_flushed_hash| on a successful write and
// returns true when a write occurred. Must be called on a blocking sequence.
bool FlushStabilityPmaIfChanged(base::GlobalHistogramAllocator* allocator,
                                std::optional<size_t>* last_flushed_hash,
                                bool force = false);

// Schedules periodic and on-demand (pause/exit) atomic flushes of a
// local-memory GlobalHistogramAllocator on a dedicated BEST_EFFORT blocking
// sequence. Lives on the UI thread (owned by CobaltBrowserMainParts).
class StabilityPmaFlushController {
 public:
  StabilityPmaFlushController(base::GlobalHistogramAllocator* allocator,
                              base::TimeDelta initial_delay,
                              base::TimeDelta flush_interval,
                              scoped_refptr<base::SequencedTaskRunner>
                                  background_task_runner = nullptr);

  StabilityPmaFlushController(const StabilityPmaFlushController&) = delete;
  StabilityPmaFlushController& operator=(const StabilityPmaFlushController&) =
      delete;
  ~StabilityPmaFlushController();

  // Returns the single blocking SequencedTaskRunner used for stability PMA
  // disk operations so startup cleanup can be serialized strictly before any
  // flush in the current session.
  scoped_refptr<base::SequencedTaskRunner> background_task_runner() const {
    return background_task_runner_;
  }

  // Starts the initial (+15 s) and recurring periodic flush timer.
  void Start();

  // Pauses the periodic timer while the app is blurred/backgrounded so the UI
  // thread does not wake unnecessarily while inactive.
  void OnAppPaused();

  // Resumes the periodic timer when the app regains focus/foreground.
  void OnAppResumed();

  // Requests an asynchronous, coalesced flush on the background sequence
  // (e.g., after pause cookie flush). Passes `force = true` so lifecycle
  // flushes never skip samples recorded during an earlier atomic write, adds
  // zero blocking latency on the calling thread, cancels any pending exit
  // fallback timer, and resets the periodic countdown if running.
  void RequestFlush();

  // Schedules a short-delay fallback flush for `h5vcc.system.exit()`.
  // Cancelled automatically by `OnAppPaused()`, `RequestFlush()`, or
  // `StopTimerAndRequestFinalFlush()` so normal exit-to-background flows issue
  // only one post-pause PMA flush without colliding with pause storage I/O.
  void RequestExitFlush();

  // Stops all timers and queues one forced final flush during browser shutdown
  // (executed on the BLOCK_SHUTDOWN runner before ThreadPool exits).
  void StopTimerAndRequestFinalFlush();

 private:
  class FlusherState;

  void RequestFlushInternal(bool force);
  void OnTimerFired();

  const raw_ptr<base::GlobalHistogramAllocator> allocator_;
  const base::TimeDelta initial_delay_;
  const base::TimeDelta flush_interval_;
  scoped_refptr<base::SequencedTaskRunner> background_task_runner_;
  scoped_refptr<FlusherState> state_;
  base::OneShotTimer timer_;
  base::OneShotTimer exit_flush_timer_;
  bool started_ = false;
  bool initial_flush_completed_ = false;
  bool paused_ = false;
  SEQUENCE_CHECKER(sequence_checker_);
};

}  // namespace cobalt

#endif  // COBALT_BROWSER_METRICS_COBALT_STABILITY_METRICS_HELPER_H_
