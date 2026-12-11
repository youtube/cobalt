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

#include <cstdint>
#include <optional>
#include <string>

#include "base/files/file_path.h"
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

// Returns the one-shot midpoint flush delay for a UMA log window of length
// `upload_interval`, computed as `clamp(upload_interval / 2, 30 s, 30 m)`.
base::TimeDelta GetStabilityPmaMidpointDelay(base::TimeDelta upload_interval);

// Returns the optional one-shot startup flush delay configured via
// `kCobaltStabilityPmaInitialFlushDelaySec` (clamped to [5 s, 300 s]), or
// `std::nullopt` when disabled (`<= 0`, the default).
std::optional<base::TimeDelta> GetStabilityPmaInitialFlushDelay();

// Returns the optional repeating flush interval override configured via
// `kCobaltStabilityPmaFlushIntervalSec` (clamped to [10 s, 30 m]), or
// `std::nullopt` when auto upload-driven midpoint mode (`<= 0`, default) is
// active.
std::optional<base::TimeDelta> GetStabilityPmaFixedFlushInterval();

// Writes the aligned used prefix of `allocator` atomically to
// `allocator->GetPersistentLocation()`, copying words with acquire loads and
// validating the copy with a read-only PersistentMemoryAllocator iterator
// (retrying up to a bounded cap on concurrent-allocation corruption). Returns
// false if writing fails or retries are exhausted. Must be called on a blocking
// sequence.
bool WriteStabilityPmaSnapshot(const base::GlobalHistogramAllocator* allocator);

// Schedules upload-driven midpoint (or Finch-configured periodic/startup) and
// lifecycle (pause/shutdown) atomic flushes of the process-wide local-memory
// GlobalHistogramAllocator on a dedicated BEST_EFFORT blocking sequence, and
// deletes stale on-disk snapshots once each UMA log closes.
//
// Lifetime/Ownership: Owned by CobaltContentBrowserClient and destroyed in
// CobaltBrowserMainParts::PostDestroyThreads() after ThreadPool shutdown drains
// any final BLOCK_SHUTDOWN flush.
//
// Threading Model: All public methods must be called on the UI sequence;
// blocking file writes and deletes execute on `background_task_runner_`.
class StabilityPmaFlushController {
 public:
  explicit StabilityPmaFlushController(bool initially_paused = false,
                                       scoped_refptr<base::SequencedTaskRunner>
                                           background_task_runner = nullptr);

  StabilityPmaFlushController(const StabilityPmaFlushController&) = delete;
  StabilityPmaFlushController& operator=(const StabilityPmaFlushController&) =
      delete;
  ~StabilityPmaFlushController();

  // Returns the single blocking SequencedTaskRunner used for stability PMA
  // disk operations so startup cleanup is serialized before any flush or
  // stale-snapshot deletion.
  scoped_refptr<base::SequencedTaskRunner> background_task_runner() const {
    return background_task_runner_;
  }

  // Pauses any pending startup or periodic/midpoint flush timers while the app
  // is blurred/backgrounded.
  void OnAppPaused();

  // Resumes any pending startup or periodic/midpoint flush timers when the app
  // regains focus/foreground (subject to recording state and active log close).
  void OnAppResumed();

  // Notifies the controller that MetricsService enabled recording. Re-arms any
  // pending startup flush timer and, if a prior UMA log has closed with no
  // close in progress, re-arms the periodic/midpoint flush timer when
  // foregrounded.
  void OnMetricsRecordingEnabled();

  // Notifies the controller that MetricsService disabled recording, stopping
  // any armed startup or periodic/midpoint flush timers and preventing
  // OnMetricsLogClosed() / OnAppResumed() from arming new ones until recording
  // is re-enabled.
  void OnMetricsRecordingDisabled();

  // Notifies the controller that MetricsService has started closing the
  // current UMA log (stops the periodic/midpoint timer and tracks any
  // concurrent flush during async log finalization).
  void OnMetricsLogCloseStarted();

  // Notifies the controller that MetricsService has finished closing a UMA log
  // and opened the next log. Ignored if no matching OnMetricsLogCloseStarted()
  // occurred (e.g. initial startup OpenNewLog()). If a flush occurred during
  // the async close, overwrites the snapshot with post-close deltas; otherwise
  // deletes any stale on-disk snapshot. Arms the midpoint (one-shot) or
  // Finch-configured periodic timer for the new window when foregrounded and
  // recording is enabled.
  void OnMetricsLogClosed(base::TimeDelta upload_interval);

  // Requests an asynchronous, coalesced flush on the background sequence.
  void RequestFlush();

  // Stops all flush timers and queues a final BLOCK_SHUTDOWN flush.
  void StopAndFlush();

 private:
  class FlushState;

  std::optional<base::TimeDelta> GetEffectivePeriodicDelay() const;
  void RequestFlushInternal();
  void ArmInitialFlushTimer();
  void ArmPeriodicTimer(base::TimeDelta delay);
  void OnInitialFlushTimerFired();
  void OnTimerFired();

  scoped_refptr<base::SequencedTaskRunner> background_task_runner_;
  scoped_refptr<FlushState> state_;
  base::OneShotTimer initial_flush_timer_;
  base::OneShotTimer timer_;
  std::optional<base::TimeDelta> initial_flush_delay_;
  std::optional<base::TimeDelta> fixed_flush_interval_;
  std::optional<base::TimeDelta> last_midpoint_delay_;
  bool initial_flush_pending_ = false;
  bool paused_ = false;
  bool recording_enabled_ = true;
  bool stopped_ = false;
  bool log_close_in_progress_ = false;
  bool flush_during_log_close_ = false;
  SEQUENCE_CHECKER(sequence_checker_);
};

}  // namespace cobalt

#endif  // COBALT_BROWSER_METRICS_COBALT_STABILITY_METRICS_HELPER_H_
