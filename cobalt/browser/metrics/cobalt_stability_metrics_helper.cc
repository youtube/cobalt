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
#include <cstring>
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

// Copies [0..used()) of |allocator| into |out| using relaxed atomic 32-bit
// loads so concurrent histogram increments (`NoBarrier_AtomicIncrement`) and
// metadata updates do not cause C++/TSan data races. Loops up to 4 passes if
// `used()` grows mid-copy (refreshing SharedMetadata on growth and falling back
// to the full segment size on the final pass) so `SharedMetadata::freeptr` and
// tail block `next` pointers stay consistent and within snapshot bounds.
bool CopyAllocatorSnapshot(const base::GlobalHistogramAllocator* allocator,
                           std::vector<uint8_t>* out) {
  constexpr size_t kMinHeaderBytes = 64;
  constexpr size_t kAlignBytes =
      base::PersistentMemoryAllocator::kAllocAlignment;
  static_assert(kMinHeaderBytes % sizeof(base::subtle::Atomic32) == 0);
  static_assert(kAlignBytes % sizeof(base::subtle::Atomic32) == 0);

  const void* raw_data = allocator->data();
  const size_t total_size = allocator->size() & ~(kAlignBytes - 1);
  if (!raw_data || total_size < kMinHeaderBytes) {
    return false;
  }

  const auto* words =
      static_cast<const volatile base::subtle::Atomic32*>(raw_data);
  auto copy_words = [&](size_t start_byte, size_t end_byte) {
    const size_t start_word = start_byte / sizeof(base::subtle::Atomic32);
    const size_t end_word = end_byte / sizeof(base::subtle::Atomic32);
    for (size_t i = start_word; i < end_word; ++i) {
      const base::subtle::Atomic32 word =
          base::subtle::NoBarrier_Load(UNSAFE_BUFFERS(words + i));
      UNSAFE_BUFFERS(
          std::memcpy(out->data() + i * sizeof(word), &word, sizeof(word)));
    }
  };

  out->clear();
  size_t copied = 0;
  for (int pass = 0; pass < 4; ++pass) {
    size_t used =
        (pass == 3) ? total_size : std::min(allocator->used(), total_size);
    used &= ~(kAlignBytes - 1);
    if (used < kMinHeaderBytes) {
      return false;
    }
    if (used > copied) {
      out->resize(used);
      copy_words(copied, used);
      if (copied > 0) {
        // Refresh SharedMetadata ([0..64)) so `freeptr` and `tailptr` do not
        // stay stale from pass 0 when `used()` grew mid-copy.
        copy_words(0, kMinHeaderBytes);
      }
      copied = used;
    }
    if (std::min(allocator->used(), total_size) <= copied) {
      break;
    }
  }
  return out->size() >= kMinHeaderBytes;
}

std::optional<size_t> HashAllocatorContents(
    const base::GlobalHistogramAllocator* allocator) {
  std::vector<uint8_t> snapshot;
  if (!CopyAllocatorSnapshot(allocator, &snapshot)) {
    return std::nullopt;
  }
  return base::FastHash(snapshot);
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

bool FlushStabilityPmaIfChanged(base::GlobalHistogramAllocator* allocator,
                                std::optional<size_t>* last_flushed_hash,
                                bool force) {
  if (!allocator || !allocator->HasPersistentLocation()) {
    return false;
  }

  std::vector<uint8_t> snapshot;
  if (!CopyAllocatorSnapshot(allocator, &snapshot)) {
    return false;
  }

  const size_t pre_write_hash = base::FastHash(snapshot);
  if (!force && last_flushed_hash && *last_flushed_hash == pre_write_hash) {
    return false;
  }

  // Write the immutable snapshot rather than calling
  // GlobalHistogramAllocator::WriteToPersistentLocation() on live memory,
  // avoiding concurrent allocation races during temp-file creation/write.
  std::string_view contents(reinterpret_cast<const char*>(snapshot.data()),
                            snapshot.size());
  if (!base::ImportantFileWriter::WriteFileAtomically(
          allocator->GetPersistentLocation(), contents,
          "PersistentHistogramAllocator")) {
    return false;
  }
  if (last_flushed_hash) {
    // Re-hash after WriteFileAtomically(): ImportantFileWriter records
    // `ImportantFile.WriteDuration.PersistentHistogramAllocator` into the
    // active GlobalHistogramAllocator at the end of the write. Storing the
    // post-write hash prevents that self-emitted histogram from triggering an
    // infinite periodic flush loop while idle; final shutdown passes
    // `force = true` so any sample recorded mid-write is still persisted.
    *last_flushed_hash = HashAllocatorContents(allocator);
  }
  return true;
}

// Coordinates coalesced pending/forced PMA flush requests, cancellation, and
// snapshot-hash deduplication between StabilityPmaFlushController and its
// background flush tasks.
//
// Lifetime/Ownership: Ref-counted via base::RefCountedThreadSafe. Owned by
// StabilityPmaFlushController on the UI sequence and also retained by in-flight
// flush tasks posted to background_task_runner_ so tasks outliving the
// controller observe Cancel() safely without dereferencing the controller.
//
// Threading Model: Thread-safe. TryMarkFlushPending() and Cancel() are called
// on the controller's UI sequence, while RunFlushOnBackgroundSequence() runs on
// background_task_runner_. pending_flags_ and cancelled_ are synchronized via
// atomics; last_flushed_hash_ is accessed exclusively on
// background_task_runner_.
class StabilityPmaFlushController::FlusherState
    : public base::RefCountedThreadSafe<FlusherState> {
 public:
  FlusherState() = default;

  bool TryMarkFlushPending(bool force) {
    const uint8_t bits = kPendingBit | (force ? kForceBit : 0u);
    const uint8_t prev =
        pending_flags_.fetch_or(bits, std::memory_order_acq_rel);
    return (prev & kPendingBit) == 0u;
  }

  void Cancel() { cancelled_.store(true, std::memory_order_release); }

  void RunFlushOnBackgroundSequence(base::GlobalHistogramAllocator* allocator) {
    // Atomically claim and clear both pending and force bits together so a
    // forced pause/shutdown request arriving concurrently either rides this
    // execution (ordered before exchange) or posts a follow-up task (ordered
    // after exchange), avoiding any lost-wakeup window.
    const uint8_t prev = pending_flags_.exchange(0u, std::memory_order_acq_rel);
    const bool force = (prev & kForceBit) != 0u;
    if (cancelled_.load(std::memory_order_acquire)) {
      return;
    }
    FlushStabilityPmaIfChanged(allocator, &last_flushed_hash_, force);
  }

 private:
  friend class base::RefCountedThreadSafe<FlusherState>;
  ~FlusherState() = default;

  static constexpr uint8_t kPendingBit = 1u << 0;
  static constexpr uint8_t kForceBit = 1u << 1;

  std::atomic<uint8_t> pending_flags_{0u};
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
                     base::TaskShutdownBehavior::BLOCK_SHUTDOWN})),
      state_(base::MakeRefCounted<FlusherState>()) {}

StabilityPmaFlushController::~StabilityPmaFlushController() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  timer_.Stop();
  exit_flush_timer_.Stop();
  state_->Cancel();
}

void StabilityPmaFlushController::Start() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (!allocator_ || !allocator_->HasPersistentLocation() || started_) {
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
  exit_flush_timer_.Stop();
}

void StabilityPmaFlushController::OnAppResumed() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (!paused_) {
    return;
  }
  paused_ = false;
  if (!started_ || !allocator_ || !allocator_->HasPersistentLocation()) {
    return;
  }
  const base::TimeDelta delay =
      initial_flush_completed_ ? flush_interval_ : initial_delay_;
  timer_.Start(FROM_HERE, delay, this,
               &StabilityPmaFlushController::OnTimerFired);
}

void StabilityPmaFlushController::RequestFlush() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  exit_flush_timer_.Stop();
  initial_flush_completed_ = true;
  // Force lifecycle flushes (pause/exit) so samples recorded concurrently
  // during an earlier atomic write's fsync are never skipped by post-write
  // hash deduplication; periodic timer ticks keep `force = false`.
  RequestFlushInternal(/*force=*/true);
  if (!paused_ && timer_.IsRunning()) {
    timer_.Start(FROM_HERE, flush_interval_, this,
                 &StabilityPmaFlushController::OnTimerFired);
  }
}

void StabilityPmaFlushController::RequestExitFlush() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (!allocator_ || !allocator_->HasPersistentLocation()) {
    return;
  }
  exit_flush_timer_.Start(FROM_HERE, kExitStabilityPmaFlushDelay, this,
                          &StabilityPmaFlushController::RequestFlush);
}

void StabilityPmaFlushController::StopTimerAndRequestFinalFlush() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  paused_ = true;
  timer_.Stop();
  exit_flush_timer_.Stop();
  RequestFlushInternal(/*force=*/true);
}

void StabilityPmaFlushController::RequestFlushInternal(bool force) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (!allocator_ || !allocator_->HasPersistentLocation()) {
    return;
  }
  if (!state_->TryMarkFlushPending(force)) {
    return;
  }
  // Safe: `allocator_` is either the leaked process-wide
  // GlobalHistogramAllocator or cancelled in ~StabilityPmaFlushController().
  background_task_runner_->PostTask(
      FROM_HERE, base::BindOnce(&FlusherState::RunFlushOnBackgroundSequence,
                                state_, base::Unretained(allocator_.get())));
}

void StabilityPmaFlushController::OnTimerFired() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  initial_flush_completed_ = true;
  RequestFlushInternal(/*force=*/false);
  if (!paused_) {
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
