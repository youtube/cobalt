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

#include "cobalt/browser/metrics/cobalt_stability_metrics_helper.h"

#include <algorithm>
#include <atomic>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/atomicops.h"
#include "base/compiler_specific.h"
#include "base/containers/span.h"
#include "base/feature_list.h"
#include "base/files/file_enumerator.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/files/important_file_writer.h"
#include "base/files/memory_mapped_file.h"
#include "base/functional/bind.h"
#include "base/logging.h"
#include "base/memory/ref_counted.h"
#include "base/metrics/histogram_functions.h"
#include "base/metrics/persistent_histogram_allocator.h"
#include "base/metrics/persistent_memory_allocator.h"
#include "base/process/process_handle.h"
#include "base/strings/strcat.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"
#include "build/build_config.h"
#include "cobalt/browser/features.h"

namespace cobalt {

namespace {

struct PmaFileInfo {
  base::FilePath path;
  base::Time timestamp;
  int64_t size;
};

void RecordPriorPmaFileAction(StabilityPmaFileAction action) {
  base::UmaHistogramEnumeration("Cobalt.StabilityMetrics.PriorPmaFileAction",
                                action);
}

#if BUILDFLAG(IS_ANDROID)
std::string_view ExitReasonToHistogramSuffix(int reason) {
  // Matches dev.cobalt.util.ProcessExitReasonHelper.ExitReason.
  switch (reason) {
    case 0:  // REASON_ANR
      return "Anr";
    case 1:  // REASON_CRASH
      return "Crash";
    case 2:  // REASON_CRASH_NATIVE
      return "CrashNative";
    case 3:  // REASON_DEPENDENCY_DIED
      return "DependencyDied";
    case 4:  // REASON_EXCESSIVE_RESOURCE_USAGE
      return "ExcessiveResourceUsage";
    case 5:  // REASON_EXIT_SELF
      return "ExitSelf";
    case 6:  // REASON_INITIALIZATION_FAILURE
      return "InitFailure";
    case 7:  // REASON_LOW_MEMORY
      return "LowMemory";
    case 8:  // REASON_OTHER
      return "Other";
    case 9:  // REASON_PERMISSION_CHANGE
      return "PermissionChange";
    case 10:  // REASON_SIGNALED
      return "Signaled";
    case 12:  // REASON_USER_REQUESTED
      return "UserRequested";
    case 13:  // REASON_USER_STOPPED
      return "UserStopped";
    case 15:  // REASON_FREEZER
      return "Freezer";
    case 16:  // REASON_PACKAGE_STATE_CHANGE
      return "PackageStateChange";
    case 17:  // REASON_PACKAGE_UPDATED
      return "PackageUpdated";
    default:
      return "Other";
  }
}
#endif  // BUILDFLAG(IS_ANDROID)

}  // namespace

int64_t GetTotalStabilityMetricsPmaDirSizeBytes(
    const base::FilePath& metrics_dir) {
  int64_t total_size = 0;
  base::FileEnumerator file_iter(metrics_dir, /*recursive=*/false,
                                 base::FileEnumerator::FILES);
  for (base::FilePath file = file_iter.Next(); !file.empty();
       file = file_iter.Next()) {
    if (file.Extension() == FILE_PATH_LITERAL(".pma")) {
      total_size += file_iter.GetInfo().GetSize();
    }
  }
  return total_size;
}

bool EnsurePmaDirectoryBudget(const base::FilePath& metrics_dir,
                              const std::string& expected_allocator_name,
                              int64_t max_total_bytes,
                              int64_t bytes_to_add) {
  if (bytes_to_add > max_total_bytes) {
    return false;
  }

  std::vector<PmaFileInfo> pma_files;
  int64_t total_size = 0;

  base::FileEnumerator file_iter(metrics_dir, /*recursive=*/false,
                                 base::FileEnumerator::FILES);
  for (base::FilePath file = file_iter.Next(); !file.empty();
       file = file_iter.Next()) {
    if (file.Extension() != FILE_PATH_LITERAL(".pma")) {
      continue;
    }

    int64_t file_size = file_iter.GetInfo().GetSize();

    std::string name;
    base::Time stamp;
    base::ProcessId file_pid;
    bool valid = base::GlobalHistogramAllocator::ParseFilePath(
        file, &name, &stamp, &file_pid);
    if (!valid || name != expected_allocator_name || file_pid <= 0) {
      base::DeleteFile(file);
      continue;
    }

    pma_files.push_back({file, stamp, file_size});
    total_size += file_size;
  }

  if (total_size + bytes_to_add <= max_total_bytes) {
    return true;
  }

  std::sort(pma_files.begin(), pma_files.end(),
            [](const PmaFileInfo& a, const PmaFileInfo& b) {
              return a.timestamp < b.timestamp;
            });

  for (const auto& file_info : pma_files) {
    if (total_size + bytes_to_add <= max_total_bytes) {
      break;
    }
    if (base::DeleteFile(file_info.path)) {
      total_size -= file_info.size;
    }
  }

  return total_size + bytes_to_add <= max_total_bytes;
}

void ClearOtherStabilityMetricsPmaFiles(
    const base::FilePath& metrics_dir,
    const std::string& expected_allocator_name,
    base::ProcessId current_pid) {
  int64_t total_pma_bytes =
      GetTotalStabilityMetricsPmaDirSizeBytes(metrics_dir);
  base::UmaHistogramMemoryKB("Cobalt.Stability.Pma.StartupTotalSizeKB",
                             static_cast<int>(total_pma_bytes / 1024));

  const bool deduplicate = base::FeatureList::IsEnabled(
      features::kCobaltStabilityMetricsDeduplication);
  int merged_files_count = 0;

  base::FileEnumerator file_iter(metrics_dir, /*recursive=*/false,
                                 base::FileEnumerator::FILES);
  for (base::FilePath file = file_iter.Next(); !file.empty();
       file = file_iter.Next()) {
    if (file.Extension() != FILE_PATH_LITERAL(".pma")) {
      continue;
    }

    std::string name;
    base::Time stamp;
    base::ProcessId file_pid;
    bool valid = base::GlobalHistogramAllocator::ParseFilePath(
        file, &name, &stamp, &file_pid);
    if (!valid || name != expected_allocator_name || file_pid <= 0) {
      base::DeleteFile(file);
      RecordPriorPmaFileAction(StabilityPmaFileAction::kInvalidFileNameDeleted);
      continue;
    }

    if (current_pid != base::kNullProcessId && file_pid == current_pid) {
      continue;
    }

    {
      auto mapped = std::make_unique<base::MemoryMappedFile>();
      const auto access_mode = deduplicate ? base::MemoryMappedFile::READ_WRITE
                                           : base::MemoryMappedFile::READ_ONLY;
      if (mapped->Initialize(file, access_mode) &&
          base::FilePersistentMemoryAllocator::IsFileAcceptable(
              *mapped, /*read_only=*/!deduplicate)) {
        const auto alloc_mode =
            deduplicate
                ? base::FilePersistentMemoryAllocator::kReadWriteExisting
                : base::FilePersistentMemoryAllocator::kReadOnly;
        auto memory_allocator =
            std::make_unique<base::FilePersistentMemoryAllocator>(
                std::move(mapped), 0, 0, std::string_view(), alloc_mode);
        if (memory_allocator->IsCorrupt()) {
          RecordPriorPmaFileAction(
              StabilityPmaFileAction::kCorruptOrUnacceptableDeleted);
        } else if (memory_allocator->GetMemoryState() ==
                   base::PersistentMemoryAllocator::MEMORY_DELETED) {
          RecordPriorPmaFileAction(
              StabilityPmaFileAction::kAlreadyMarkedDeleted);
        } else {
          if (deduplicate) {
            // Mark header deleted before consuming unlogged deltas so that
            // even if the process crashes mid-merge or another reader inspects
            // the file before unmap, samples can never be merged twice.
            memory_allocator->SetMemoryState(
                base::PersistentMemoryAllocator::MEMORY_DELETED);
          }
          base::PersistentHistogramAllocator allocator(
              std::move(memory_allocator));
          base::PersistentHistogramAllocator::Iterator histogram_iter(
              &allocator);
          while (auto histogram = histogram_iter.GetNext()) {
            if (deduplicate) {
              allocator.MergeHistogramDeltaToStatisticsRecorder(
                  histogram.get());
            } else {
              allocator.MergeHistogramFinalDeltaToStatisticsRecorder(
                  histogram.get());
            }
          }
          if (allocator.memory_allocator()->IsCorrupt()) {
            RecordPriorPmaFileAction(
                StabilityPmaFileAction::kCorruptOrUnacceptableDeleted);
          } else {
            ++merged_files_count;
            RecordPriorPmaFileAction(StabilityPmaFileAction::kMergedAndDeleted);
          }
        }
      } else {
        RecordPriorPmaFileAction(
            StabilityPmaFileAction::kCorruptOrUnacceptableDeleted);
      }
    }
    base::DeleteFile(file);
  }

  base::UmaHistogramCounts100(
      "Cobalt.StabilityMetrics.PriorPmaFilesMergedCount", merged_files_count);

  // Clean up any orphaned ImportantFileWriter temp files left behind if a
  // prior session crashed mid-flush. Serialized strictly before the current
  // session's first flush when kCobaltStabilityPmaPeriodicFlush is enabled.
  base::FileEnumerator temp_iter(
      metrics_dir, /*recursive=*/false, base::FileEnumerator::FILES,
      base::FormatTemporaryFileName(FILE_PATH_LITERAL("*")).value());
  for (base::FilePath temp = temp_iter.Next(); !temp.empty();
       temp = temp_iter.Next()) {
    base::DeleteFile(temp);
  }
}

base::TimeDelta GetStabilityPmaFlushInterval() {
  constexpr int kMinFlushIntervalSec = 30;
  constexpr int kMaxFlushIntervalSec = 3600;
  const int interval_sec =
      std::clamp(features::kCobaltStabilityPmaFlushIntervalSec.Get(),
                 kMinFlushIntervalSec, kMaxFlushIntervalSec);
  return base::Seconds(interval_sec);
}

bool WriteStabilityPmaSnapshot(
    const base::GlobalHistogramAllocator* allocator) {
  if (!allocator || !allocator->HasPersistentLocation()) {
    return false;
  }
  const void* raw_data = allocator->data();
  const size_t total_bytes =
      allocator->size() &
      ~(base::PersistentMemoryAllocator::kAllocAlignment - 1);
  if (!raw_data || total_bytes == 0) {
    return false;
  }

  static_assert(base::PersistentMemoryAllocator::kAllocAlignment %
                    sizeof(base::subtle::Atomic32) ==
                0);
  // Copy the full allocator segment (128 KiB) via 32-bit atomic acquire loads
  // into a local buffer before WriteFileAtomically(). This avoids both TSan
  // data races from reading live allocator memory during write() and truncated
  // tail `block->next` pointers if concurrent allocations grow `used()` while
  // the temp file is opened and written, while acquiring MakeIterable() links
  // on weakly ordered architectures (ARM64).
  const size_t word_count = total_bytes / sizeof(base::subtle::Atomic32);
  std::vector<base::subtle::Atomic32> snapshot(word_count);
  const auto src =
      UNSAFE_BUFFERS(base::span<const volatile base::subtle::Atomic32>(
          static_cast<const volatile base::subtle::Atomic32*>(raw_data),
          word_count));
  for (size_t i = 0; i < word_count; ++i) {
    snapshot[i] = base::subtle::Acquire_Load(&src[i]);
  }

  std::string_view contents(reinterpret_cast<const char*>(snapshot.data()),
                            total_bytes);
  if (!base::ImportantFileWriter::WriteFileAtomically(
          allocator->GetPersistentLocation(), contents,
          "PersistentHistogramAllocator")) {
    LOG(ERROR) << "Could not write \"" << allocator->Name()
               << "\" persistent histograms to file: "
               << allocator->GetPersistentLocation().value();
    return false;
  }
  return true;
}

// Coordinates coalesced flush requests and cancellation between
// StabilityPmaFlushController (UI sequence) and its background flush tasks.
//
// Lifetime/Ownership: Ref-counted via base::RefCountedThreadSafe. Retained by
// StabilityPmaFlushController and by posted background flush tasks so tasks
// outliving the controller observe Cancel() safely.
//
// Threading Model: Thread-safe via atomic `pending_` and `cancelled_` flags.
class StabilityPmaFlushController::FlushState
    : public base::RefCountedThreadSafe<FlushState> {
 public:
  FlushState() = default;

  bool TryMarkPending() {
    return !pending_.exchange(true, std::memory_order_acq_rel);
  }

  void Cancel() { cancelled_.store(true, std::memory_order_release); }

  void RunFlush() {
    // Clear `pending_` with acquire-release ordering before writing so any
    // coalesced request happens-before the snapshot read, and any request
    // arriving during the write queues one follow-up flush on the sequence.
    pending_.exchange(false, std::memory_order_acq_rel);
    if (cancelled_.load(std::memory_order_acquire)) {
      return;
    }
    WriteStabilityPmaSnapshot(base::GlobalHistogramAllocator::Get());
  }

 private:
  friend class base::RefCountedThreadSafe<FlushState>;
  ~FlushState() = default;

  std::atomic<bool> pending_{false};
  std::atomic<bool> cancelled_{false};
};

StabilityPmaFlushController::StabilityPmaFlushController(
    base::TimeDelta initial_delay,
    base::TimeDelta flush_interval,
    bool initially_paused,
    scoped_refptr<base::SequencedTaskRunner> background_task_runner)
    : initial_delay_(initial_delay),
      flush_interval_(flush_interval),
      background_task_runner_(
          background_task_runner
              ? std::move(background_task_runner)
              : base::ThreadPool::CreateSequencedTaskRunner(
                    {base::MayBlock(), base::TaskPriority::BEST_EFFORT,
                     base::TaskShutdownBehavior::BLOCK_SHUTDOWN})),
      state_(base::MakeRefCounted<FlushState>()),
      paused_(initially_paused) {}

StabilityPmaFlushController::~StabilityPmaFlushController() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  timer_.Stop();
  state_->Cancel();
}

void StabilityPmaFlushController::Start() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  auto* allocator = base::GlobalHistogramAllocator::Get();
  if (!allocator || !allocator->HasPersistentLocation() || started_ ||
      stopped_) {
    return;
  }
  started_ = true;
  if (!paused_) {
    timer_.Start(FROM_HERE, initial_delay_, this,
                 &StabilityPmaFlushController::OnTimerFired);
  }
}

void StabilityPmaFlushController::OnAppPaused() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  paused_ = true;
  timer_.Stop();
}

void StabilityPmaFlushController::OnAppResumed() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (!paused_ || stopped_) {
    return;
  }
  paused_ = false;
  auto* allocator = base::GlobalHistogramAllocator::Get();
  if (!started_ || !allocator || !allocator->HasPersistentLocation()) {
    return;
  }
  const base::TimeDelta delay =
      initial_flush_completed_ ? flush_interval_ : initial_delay_;
  timer_.Start(FROM_HERE, delay, this,
               &StabilityPmaFlushController::OnTimerFired);
}

void StabilityPmaFlushController::RequestFlush() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (stopped_) {
    return;
  }
  RequestFlushInternal();
}

void StabilityPmaFlushController::StopAndFlush() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (stopped_) {
    return;
  }
  stopped_ = true;
  paused_ = true;
  timer_.Stop();
  RequestFlushInternal();
}

void StabilityPmaFlushController::RequestFlushInternal() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  auto* allocator = base::GlobalHistogramAllocator::Get();
  if (!allocator || !allocator->HasPersistentLocation()) {
    return;
  }
  initial_flush_completed_ = true;
  if (state_->TryMarkPending()) {
    background_task_runner_->PostTask(
        FROM_HERE, base::BindOnce(&FlushState::RunFlush, state_));
  }
  if (!paused_ && timer_.IsRunning()) {
    timer_.Start(FROM_HERE, flush_interval_, this,
                 &StabilityPmaFlushController::OnTimerFired);
  }
}

void StabilityPmaFlushController::OnTimerFired() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  RequestFlush();
  if (!paused_ && !stopped_) {
    timer_.Start(FROM_HERE, flush_interval_, this,
                 &StabilityPmaFlushController::OnTimerFired);
  }
}

#if BUILDFLAG(IS_ANDROID)
void EmitPriorSessionExitSummaryHistograms(
    int exit_reason,
    const ProcessStateSummaryData& summary) {
  if (summary.startup_guard_triggered_kill) {
    base::UmaHistogramExactLinear(
        "Cobalt.Stability.Android.StartupGuardWatchdogKilled.HighestMilestone",
        summary.highest_milestone, 64);
    return;
  }

  std::string_view suffix = ExitReasonToHistogramSuffix(exit_reason);

  // 1. Emit per-exit-reason histograms
  base::UmaHistogramBoolean(
      base::StrCat(
          {"Cobalt.Stability.Android.PriorSessionExit.StartupGuardArmed.",
           suffix}),
      summary.startup_guard_armed);
  base::UmaHistogramExactLinear(
      base::StrCat(
          {"Cobalt.Stability.Android.PriorSessionExit.HighestMilestone.",
           suffix}),
      summary.highest_milestone, 64);

  // 2. Emit baseline aggregate across all exits
  base::UmaHistogramBoolean(
      "Cobalt.Stability.Android.PriorSessionExit.StartupGuardArmed.AllExits",
      summary.startup_guard_armed);
  base::UmaHistogramExactLinear(
      "Cobalt.Stability.Android.PriorSessionExit.HighestMilestone.AllExits",
      summary.highest_milestone, 64);
}
#endif  // BUILDFLAG(IS_ANDROID)

}  // namespace cobalt
