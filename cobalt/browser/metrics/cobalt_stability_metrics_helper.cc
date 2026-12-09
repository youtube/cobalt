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
#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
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
#include "base/thread_annotations.h"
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
                  histogram.get(), /*name_override=*/"");
            } else {
              allocator.MergeHistogramFinalDeltaToStatisticsRecorder(
                  histogram.get(), /*name_override=*/"");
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

base::TimeDelta GetStabilityPmaMidpointDelay(base::TimeDelta upload_interval) {
  constexpr base::TimeDelta kMinMidpointDelay = base::Seconds(30);
  constexpr base::TimeDelta kMaxMidpointDelay = base::Minutes(30);
  return std::clamp(upload_interval / 2, kMinMidpointDelay, kMaxMidpointDelay);
}

std::optional<base::TimeDelta> GetStabilityPmaInitialFlushDelay() {
  const int delay_sec = features::kCobaltStabilityPmaInitialFlushDelaySec.Get();
  if (delay_sec <= 0) {
    return std::nullopt;
  }
  constexpr base::TimeDelta kMinInitialDelay = base::Seconds(5);
  constexpr base::TimeDelta kMaxInitialDelay = base::Minutes(5);
  return std::clamp(base::Seconds(delay_sec), kMinInitialDelay,
                    kMaxInitialDelay);
}

std::optional<base::TimeDelta> GetStabilityPmaFixedFlushInterval() {
  const int interval_sec = features::kCobaltStabilityPmaFlushIntervalSec.Get();
  if (interval_sec <= 0) {
    return std::nullopt;
  }
  constexpr base::TimeDelta kMinFlushInterval = base::Seconds(10);
  constexpr base::TimeDelta kMaxFlushInterval = base::Minutes(30);
  return std::clamp(base::Seconds(interval_sec), kMinFlushInterval,
                    kMaxFlushInterval);
}

bool WriteStabilityPmaSnapshot(
    const base::GlobalHistogramAllocator* allocator) {
  if (!allocator || !allocator->HasPersistentLocation()) {
    return false;
  }
  constexpr size_t kAlign = base::PersistentMemoryAllocator::kAllocAlignment;
  constexpr size_t kMaxAttempts = 4;
  static_assert(kAlign % sizeof(base::subtle::Atomic32) == 0);
  constexpr size_t kWordsPerChunk = kAlign / sizeof(base::subtle::Atomic32);
  struct alignas(kAlign) AlignedWords {
    std::array<base::subtle::Atomic32, kWordsPerChunk> words;
  };
  static_assert(sizeof(AlignedWords) == kAlign);
  static_assert(std::has_unique_object_representations_v<AlignedWords>);

  const void* raw_data = allocator->data();
  const size_t max_bytes = allocator->size() & ~(kAlign - 1);
  if (!raw_data || max_bytes == 0 ||
      reinterpret_cast<uintptr_t>(raw_data) % kAlign != 0) {
    return false;
  }

  const size_t max_words = max_bytes / sizeof(base::subtle::Atomic32);
  // SAFETY: `raw_data` points to `allocator`'s immutable backing segment of at
  // least `allocator->size()` bytes, `max_bytes <= allocator->size()`,
  // `raw_data` is verified above to be `kAlign`-aligned, and `kAlign` is an
  // exact multiple of `sizeof(base::subtle::Atomic32)`.
  const auto src =
      UNSAFE_BUFFERS(base::span<const volatile base::subtle::Atomic32>(
          static_cast<const volatile base::subtle::Atomic32*>(raw_data),
          max_words));

  // Copy only the aligned `used()` prefix so unused anonymous pages remain
  // demand-paged and trailing zero pages are not written to disk. Acquire word
  // loads plus read-only iterator validation catch stale `freeptr`, dangling
  // tail links past `target_bytes`, and out-of-order concurrent MakeIterable()
  // chains before persisting (note: concurrent non-atomic histogram payload
  // initialization writes mean the read is still not strictly TSan-free).
  // Next-session ClearOtherStabilityMetricsPmaFiles() keeps its post-loop
  // IsCorrupt() check as defense in depth.
  std::vector<AlignedWords> snapshot;
  bool snapshot_valid = false;
  for (size_t attempt = 0; attempt < kMaxAttempts; ++attempt) {
    const size_t raw_used = allocator->used();
    if (raw_used == 0) {
      return false;
    }
    const size_t clamped_used = std::min(raw_used, max_bytes);
    const size_t target_bytes =
        std::min(max_bytes, (clamped_used + kAlign - 1) & ~(kAlign - 1));
    snapshot.resize(target_bytes / kAlign);
    size_t word_index = 0;
    for (AlignedWords& chunk : snapshot) {
      for (base::subtle::Atomic32& word : chunk.words) {
        word = base::subtle::Acquire_Load(&src[word_index++]);
      }
    }
    // Retry with the expanded prefix if concurrent allocations grew `used()`
    // beyond the slice we just copied.
    if (allocator->used() > target_bytes && target_bytes < max_bytes) {
      continue;
    }
    // Check `readonly = false` alignment rules so next-session
    // `kReadWriteExisting` deduplicating merges accept the persisted prefix.
    if (!base::PersistentMemoryAllocator::IsMemoryAcceptable(
            snapshot.data(), target_bytes, /*page_size=*/0,
            /*readonly=*/false)) {
      continue;
    }
    base::PersistentMemoryAllocator validator(
        snapshot.data(), target_bytes, /*page_size=*/0, /*id=*/0,
        /*name=*/std::string_view(),
        base::PersistentMemoryAllocator::kReadOnly);
    base::PersistentMemoryAllocator::Iterator iter(&validator);
    uint32_t type = 0;
    while (iter.GetNext(&type) !=
           base::PersistentMemoryAllocator::kReferenceNull) {
    }
    if (!validator.IsCorrupt()) {
      snapshot_valid = true;
      break;
    }
  }
  if (!snapshot_valid) {
    LOG(WARNING) << "Skipping \"" << allocator->Name()
                 << "\" persistent histogram snapshot after " << kMaxAttempts
                 << " concurrent validation retries.";
    return false;
  }

  const std::string_view contents =
      base::as_string_view(base::as_chars(base::span(snapshot)));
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

// Coordinates coalesced flush requests, stale-snapshot deletions, and
// cancellation between StabilityPmaFlushController (UI sequence) and its
// background tasks.
//
// Lifetime/Ownership: Ref-counted via base::RefCountedThreadSafe. Retained by
// StabilityPmaFlushController and by posted background tasks so tasks outliving
// the controller observe Cancel() safely.
//
// Threading Model: `flush_gen_`, `flush_pending_`, and `cancelled_` are atomic
// across UI and background sequences; `file_on_disk_` is accessed exclusively
// on the background sequence.
class StabilityPmaFlushController::FlushState
    : public base::RefCountedThreadSafe<FlushState> {
 public:
  FlushState() { DETACH_FROM_SEQUENCE(background_sequence_checker_); }

  uint64_t current_flush_gen() const {
    return flush_gen_.load(std::memory_order_acquire);
  }

  // Bumps `flush_gen_` before exchanging `flush_pending_` so that a coalesced
  // flush synchronizes-with `RunFlush()`'s release-acquire clear and
  // invalidates any already-queued `DeleteStaleSnapshot()` behind it.
  bool TryQueueFlush() {
    flush_gen_.fetch_add(1, std::memory_order_acq_rel);
    return !flush_pending_.exchange(true, std::memory_order_acq_rel);
  }

  void Cancel() { cancelled_.store(true, std::memory_order_release); }

  void RunFlush() {
    DCHECK_CALLED_ON_VALID_SEQUENCE(background_sequence_checker_);
    // Clear `flush_pending_` with acquire-release ordering before writing so
    // any coalesced request happens-before the snapshot read, and any request
    // arriving during the write queues one follow-up flush on the sequence.
    flush_pending_.exchange(false, std::memory_order_acq_rel);
    if (cancelled_.load(std::memory_order_acquire)) {
      return;
    }
    if (WriteStabilityPmaSnapshot(base::GlobalHistogramAllocator::Get())) {
      file_on_disk_ = true;
    }
  }

  void DeleteStaleSnapshot(uint64_t expected_flush_gen) {
    DCHECK_CALLED_ON_VALID_SEQUENCE(background_sequence_checker_);
    if (cancelled_.load(std::memory_order_acquire) || !file_on_disk_) {
      return;
    }
    if (flush_gen_.load(std::memory_order_acquire) != expected_flush_gen) {
      return;
    }
    auto* allocator = base::GlobalHistogramAllocator::Get();
    if (!allocator || !allocator->HasPersistentLocation()) {
      return;
    }
    // Unlink only the stale on-disk snapshot via base::DeleteFile() — NOT
    // GlobalHistogramAllocator::DeletePersistentLocation(), which sets
    // MEMORY_DELETED in live RAM and would cause all later snapshots written
    // during this session to be skipped on next launch.
    if (base::DeleteFile(allocator->GetPersistentLocation())) {
      file_on_disk_ = false;
    }
  }

 private:
  friend class base::RefCountedThreadSafe<FlushState>;
  ~FlushState() = default;

  std::atomic<uint64_t> flush_gen_{0};
  std::atomic<bool> flush_pending_{false};
  std::atomic<bool> cancelled_{false};
  bool file_on_disk_ GUARDED_BY_CONTEXT(background_sequence_checker_) = false;
  SEQUENCE_CHECKER(background_sequence_checker_);
};

StabilityPmaFlushController::StabilityPmaFlushController(
    bool initially_paused,
    scoped_refptr<base::SequencedTaskRunner> background_task_runner)
    : background_task_runner_(
          background_task_runner
              ? std::move(background_task_runner)
              : base::ThreadPool::CreateSequencedTaskRunner(
                    {base::MayBlock(), base::TaskPriority::BEST_EFFORT,
                     base::TaskShutdownBehavior::BLOCK_SHUTDOWN})),
      state_(base::MakeRefCounted<FlushState>()),
      initial_flush_delay_(GetStabilityPmaInitialFlushDelay()),
      fixed_flush_interval_(GetStabilityPmaFixedFlushInterval()),
      initial_flush_pending_(initial_flush_delay_.has_value()),
      paused_(initially_paused) {
  if (!paused_ && initial_flush_pending_) {
    ArmInitialFlushTimer();
  }
}

StabilityPmaFlushController::~StabilityPmaFlushController() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  initial_flush_timer_.Stop();
  timer_.Stop();
  state_->Cancel();
}

void StabilityPmaFlushController::OnAppPaused() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  paused_ = true;
  initial_flush_timer_.Stop();
  timer_.Stop();
}

void StabilityPmaFlushController::OnAppResumed() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (!paused_ || stopped_) {
    return;
  }
  paused_ = false;
  if (!recording_enabled_) {
    return;
  }
  if (initial_flush_pending_) {
    ArmInitialFlushTimer();
  }
  if (log_close_in_progress_) {
    return;
  }
  if (std::optional<base::TimeDelta> delay = GetEffectivePeriodicDelay()) {
    ArmPeriodicTimer(*delay);
  }
}

void StabilityPmaFlushController::OnMetricsRecordingEnabled() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (recording_enabled_ || stopped_) {
    return;
  }
  recording_enabled_ = true;
  if (paused_) {
    return;
  }
  if (initial_flush_pending_) {
    ArmInitialFlushTimer();
  }
  if (log_close_in_progress_) {
    return;
  }
  if (std::optional<base::TimeDelta> delay = GetEffectivePeriodicDelay()) {
    ArmPeriodicTimer(*delay);
  }
}

void StabilityPmaFlushController::OnMetricsRecordingDisabled() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  recording_enabled_ = false;
  initial_flush_timer_.Stop();
  timer_.Stop();
}

void StabilityPmaFlushController::OnMetricsLogCloseStarted() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (stopped_) {
    return;
  }
  timer_.Stop();
  if (!log_close_in_progress_) {
    log_close_in_progress_ = true;
    flush_during_log_close_ = false;
  }
}

void StabilityPmaFlushController::OnMetricsLogClosed(
    base::TimeDelta upload_interval) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (stopped_ || !log_close_in_progress_) {
    return;
  }
  log_close_in_progress_ = false;
  const bool had_flush_during_close =
      std::exchange(flush_during_log_close_, false);
  last_midpoint_delay_ = GetStabilityPmaMidpointDelay(upload_interval);

  if (had_flush_during_close) {
    RequestFlushInternal();
  } else if (auto* allocator = base::GlobalHistogramAllocator::Get();
             allocator && allocator->HasPersistentLocation()) {
    background_task_runner_->PostTask(
        FROM_HERE, base::BindOnce(&FlushState::DeleteStaleSnapshot, state_,
                                  state_->current_flush_gen()));
  }

  if (!paused_ && recording_enabled_) {
    if (std::optional<base::TimeDelta> delay = GetEffectivePeriodicDelay()) {
      ArmPeriodicTimer(*delay);
    }
  }
}

void StabilityPmaFlushController::RequestFlush() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (stopped_) {
    return;
  }
  if (log_close_in_progress_) {
    flush_during_log_close_ = true;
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
  initial_flush_pending_ = false;
  log_close_in_progress_ = false;
  flush_during_log_close_ = false;
  initial_flush_timer_.Stop();
  timer_.Stop();
  RequestFlushInternal();
}

std::optional<base::TimeDelta>
StabilityPmaFlushController::GetEffectivePeriodicDelay() const {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (!last_midpoint_delay_.has_value()) {
    return std::nullopt;
  }
  return fixed_flush_interval_.value_or(*last_midpoint_delay_);
}

void StabilityPmaFlushController::RequestFlushInternal() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  auto* allocator = base::GlobalHistogramAllocator::Get();
  if (!allocator || !allocator->HasPersistentLocation()) {
    return;
  }
  if (state_->TryQueueFlush()) {
    background_task_runner_->PostTask(
        FROM_HERE, base::BindOnce(&FlushState::RunFlush, state_));
  }
}

void StabilityPmaFlushController::ArmInitialFlushTimer() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (!initial_flush_delay_.has_value()) {
    return;
  }
  auto* allocator = base::GlobalHistogramAllocator::Get();
  if (!allocator || !allocator->HasPersistentLocation()) {
    return;
  }
  initial_flush_timer_.Start(
      FROM_HERE, *initial_flush_delay_, this,
      &StabilityPmaFlushController::OnInitialFlushTimerFired);
}

void StabilityPmaFlushController::ArmPeriodicTimer(base::TimeDelta delay) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  auto* allocator = base::GlobalHistogramAllocator::Get();
  if (!allocator || !allocator->HasPersistentLocation()) {
    return;
  }
  timer_.Start(FROM_HERE, delay, this,
               &StabilityPmaFlushController::OnTimerFired);
}

void StabilityPmaFlushController::OnInitialFlushTimerFired() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  initial_flush_pending_ = false;
  RequestFlush();
}

void StabilityPmaFlushController::OnTimerFired() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  RequestFlush();
  if (fixed_flush_interval_.has_value() && !paused_ && recording_enabled_ &&
      !stopped_ && !log_close_in_progress_) {
    ArmPeriodicTimer(*fixed_flush_interval_);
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
