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

#include "base/compiler_specific.h"
#include "base/containers/span.h"
#include "base/feature_list.h"
#include "base/files/file_enumerator.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/files/memory_mapped_file.h"
#include "base/functional/bind.h"
#include "base/hash/hash.h"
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

size_t HashAllocatorContents(const base::GlobalHistogramAllocator* allocator) {
  const size_t used = allocator->used();
  const void* data = allocator->data();
  if (!data || used == 0) {
    return 0;
  }
  // SAFETY: `data` points to `allocator->size()` bytes and `used <= size()`.
  return base::FastHash(
      UNSAFE_BUFFERS(base::span(static_cast<const uint8_t*>(data), used)));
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
          ++merged_files_count;
          RecordPriorPmaFileAction(StabilityPmaFileAction::kMergedAndDeleted);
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
}

base::TimeDelta GetStabilityPmaFlushInterval() {
  constexpr int kMinFlushIntervalSec = 30;
  constexpr int kMaxFlushIntervalSec = 3600;
  const int interval_sec =
      std::clamp(features::kCobaltStabilityPmaFlushIntervalSec.Get(),
                 kMinFlushIntervalSec, kMaxFlushIntervalSec);
  return base::Seconds(interval_sec);
}

bool FlushStabilityPmaIfChanged(base::GlobalHistogramAllocator* allocator,
                                std::optional<size_t>* last_flushed_hash) {
  if (!allocator || !allocator->HasPersistentLocation()) {
    return false;
  }
  const size_t used = allocator->used();
  const void* data = allocator->data();
  if (!data || used == 0) {
    return false;
  }

  const size_t pre_write_hash = HashAllocatorContents(allocator);
  if (last_flushed_hash && *last_flushed_hash == pre_write_hash) {
    return false;
  }

  if (!allocator->WriteToPersistentLocation()) {
    return false;
  }
  if (last_flushed_hash) {
    // Re-hash after WriteToPersistentLocation(): ImportantFileWriter records
    // `ImportantFile.WriteDuration.PersistentHistogramAllocator` into the
    // active GlobalHistogramAllocator at the end of the write. Storing the
    // post-write hash prevents that self-emitted histogram from triggering an
    // infinite flush loop during idle periods.
    *last_flushed_hash = HashAllocatorContents(allocator);
  }
  return true;
}

class StabilityPmaFlushController::FlusherState
    : public base::RefCountedThreadSafe<FlusherState> {
 public:
  FlusherState() = default;

  bool TryMarkFlushPending() {
    return !flush_pending_.exchange(true, std::memory_order_acq_rel);
  }

  void Cancel() { cancelled_.store(true, std::memory_order_release); }

  void RunFlushOnBackgroundSequence(base::GlobalHistogramAllocator* allocator) {
    // Clear pending before flushing so a pause/exit request arriving while the
    // atomic write is in flight schedules one follow-up flush.
    flush_pending_.store(false, std::memory_order_release);
    if (cancelled_.load(std::memory_order_acquire)) {
      return;
    }
    FlushStabilityPmaIfChanged(allocator, &last_flushed_hash_);
  }

 private:
  friend class base::RefCountedThreadSafe<FlusherState>;
  ~FlusherState() = default;

  std::atomic<bool> flush_pending_{false};
  std::atomic<bool> cancelled_{false};
  // Accessed exclusively on the single background SequencedTaskRunner.
  std::optional<size_t> last_flushed_hash_;
};

StabilityPmaFlushController::StabilityPmaFlushController(
    base::GlobalHistogramAllocator* allocator,
    base::TimeDelta initial_delay,
    base::TimeDelta flush_interval,
    scoped_refptr<base::SequencedTaskRunner> background_task_runner)
    : allocator_(allocator),
      initial_delay_(initial_delay),
      flush_interval_(flush_interval),
      background_task_runner_(
          background_task_runner
              ? std::move(background_task_runner)
              : base::ThreadPool::CreateSequencedTaskRunner(
                    {base::MayBlock(), base::TaskPriority::BEST_EFFORT,
                     base::TaskShutdownBehavior::SKIP_ON_SHUTDOWN})),
      state_(base::MakeRefCounted<FlusherState>()) {}

StabilityPmaFlushController::~StabilityPmaFlushController() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  timer_.Stop();
  state_->Cancel();
}

void StabilityPmaFlushController::Start() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (!allocator_ || !allocator_->HasPersistentLocation() ||
      timer_.IsRunning()) {
    return;
  }
  timer_.Start(FROM_HERE, initial_delay_, this,
               &StabilityPmaFlushController::OnTimerFired);
}

void StabilityPmaFlushController::RequestFlush() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (!allocator_ || !allocator_->HasPersistentLocation()) {
    return;
  }
  if (!state_->TryMarkFlushPending()) {
    return;
  }
  // Safe: `allocator_` is either the leaked process-wide
  // GlobalHistogramAllocator or cancelled in ~StabilityPmaFlushController().
  background_task_runner_->PostTask(
      FROM_HERE, base::BindOnce(&FlusherState::RunFlushOnBackgroundSequence,
                                state_, base::Unretained(allocator_.get())));
}

void StabilityPmaFlushController::StopTimerAndRequestFinalFlush() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  timer_.Stop();
  RequestFlush();
}

void StabilityPmaFlushController::OnTimerFired() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  RequestFlush();
  timer_.Start(FROM_HERE, flush_interval_, this,
               &StabilityPmaFlushController::OnTimerFired);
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
