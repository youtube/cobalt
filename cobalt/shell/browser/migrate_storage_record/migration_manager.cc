// Copyright 2025 The Cobalt Authors. All Rights Reserved.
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

#include "cobalt/shell/browser/migrate_storage_record/migration_manager.h"

#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "base/barrier_closure.h"
#include "base/base64url.h"
#include "base/base_paths.h"
#include "base/cancelable_callback.h"
#include "base/command_line.h"
#include "base/containers/adapters.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/files/important_file_writer.h"
#include "base/functional/bind.h"
#include "base/memory/ref_counted.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "base/metrics/histogram_functions.h"
#include "base/path_service.h"
#include "base/strings/stringprintf.h"
#include "base/task/sequenced_task_runner.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"
#include "base/timer/elapsed_timer.h"
#include "build/build_config.h"
#include "build/buildflag.h"
#include "cobalt/browser/switches.h"
#include "cobalt/shell/browser/migrate_storage_record/storage_record_util.h"
#include "cobalt/shell/common/shell_paths.h"
#include "cobalt/shell/common/shell_switches.h"
#include "components/services/storage/public/mojom/local_storage_control.mojom.h"
#include "components/url_matcher/url_util.h"
#include "content/public/browser/browser_context.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/storage_partition.h"
#include "content/public/browser/web_contents.h"
#include "mojo/public/cpp/bindings/remote.h"
#include "net/base/registry_controlled_domains/registry_controlled_domain.h"
#include "net/base/schemeful_site.h"
#include "net/cookies/canonical_cookie.h"
#include "net/cookies/cookie_access_result.h"
#include "net/cookies/cookie_options.h"
#include "services/network/public/mojom/cookie_manager.mojom.h"
#include "starboard/configuration_constants.h"
#include "starboard/system.h"
#include "third_party/blink/public/common/storage_key/storage_key.h"
#include "third_party/blink/public/mojom/dom_storage/storage_area.mojom.h"
#include "url/gurl.h"
#include "url/origin.h"

#if BUILDFLAG(IS_STARBOARD)
#include "base/task/bind_post_task.h"
#include "mojo/public/cpp/bindings/callback_helpers.h"
#endif  // BUILDFLAG(IS_STARBOARD)

namespace cobalt {
namespace migrate_storage_record {

using StorageAreaRemote = mojo::Remote<blink::mojom::StorageArea>;

namespace {

// ============================================================================
// Shared Utilities
// ============================================================================

std::string g_migration_status_param;

// A thread-safe, reference-counted wrapper around a base::OnceClosure.
// This is used to ensure a callback is executed exactly once, even if
// multiple async paths (like an IPC response and a timeout) attempt to run it.
struct SharedClosureState : public base::RefCounted<SharedClosureState> {
  base::OnceClosure cb;
  // Keeps the StorageArea Mojo connection alive during the injection process.
  mojo::Remote<blink::mojom::StorageArea> storage_area;
  base::CancelableOnceClosure timeout_callback;

  void Run() {
    scoped_refptr<SharedClosureState> self(this);
    timeout_callback.Cancel();
    storage_area.reset();
    if (cb) {
      std::move(cb).Run();
    }
  }

 private:
  friend class base::RefCounted<SharedClosureState>;
  ~SharedClosureState() = default;
};

constexpr char kOutcomeHistogram[] = "Cobalt.StorageMigration.Outcome";
constexpr char kFastPathDurationHistogram[] =
    "Cobalt.StorageMigration.FastPathDuration";
constexpr char kReadResultHistogram[] = "Cobalt.StorageMigration.ReadResult";
constexpr char kCookieInjectionResultHistogram[] =
    "Cobalt.StorageMigration.CookieInjectionResult";
constexpr char kLocalStorageInjectionResultHistogram[] =
    "Cobalt.StorageMigration.LocalStorageInjectionResult";
constexpr char kCookiesCountHistogram[] =
    "Cobalt.StorageMigration.CookiesCount";
constexpr char kLocalStorageCountHistogram[] =
    "Cobalt.StorageMigration.LocalStorageCount";
constexpr char kDurationHistogram[] = "Cobalt.StorageMigration.Duration";
constexpr char kSentinelWriteResultHistogram[] =
    "Cobalt.StorageMigration.SentinelWriteResult";

#if !BUILDFLAG(IS_STARBOARD)
// On Android TV, keeps `migration_completed.txt` in
// `StoragePartition::GetPath()` (`UserData`, with a one-time background copy of
// an existing `DIR_CACHE` sentinel). Not a Finch flag: migration runs before
// experiments are fetched, and clearing `DIR_CACHE` also clears cached
// experiment config, so a flag would read its default on every launch where
// this matters.
// Starboard (`IS_STARBOARD`) handles UserData sentinel colocation and atomic
// digest promotion via `HasOrPromoteMigrationSentinel()`.
constexpr bool kOptimizeMigration = BUILDFLAG(IS_ANDROIDTV);
#endif  // !BUILDFLAG(IS_STARBOARD)

// ============================================================================
// General File / Cache Utilities
// ============================================================================

// Retrieves the system cache directory used by the legacy Starboard app.
base::FilePath GetOldCachePath() {
  std::vector<char> path(kSbFileMaxPath, 0);
  bool success =
      SbSystemGetPath(kSbSystemPathCacheDirectory, path.data(), path.size());
  if (!success) {
    return base::FilePath();
  }
  return base::FilePath(path.data());
}

void WriteSentinelContent(const base::FilePath& sentinel_path,
                          const std::string& content) {
  SentinelWriteResult result = SentinelWriteResult::kSuccess;
  if (sentinel_path.empty()) {
    LOG(ERROR) << "Sentinel path is empty, cannot write sentinel file.";
    result = SentinelWriteResult::kEmptyPath;
  } else if (!base::CreateDirectory(sentinel_path.DirName()) ||
             !base::ImportantFileWriter::WriteFileAtomically(sentinel_path,
                                                             content)) {
    LOG(ERROR) << "Failed to write migration sentinel file to "
               << sentinel_path.value();
    result = SentinelWriteResult::kWriteFailed;
  }
  base::UmaHistogramEnumeration(kSentinelWriteResultHistogram, result);
}

#if BUILDFLAG(IS_STARBOARD)
// Retrieves the path to the sentinel file used to fast-path skip the migration.
// Colocated in content::SHELL_DIR_USER_DATA so marker lifetime matches the
// profile directory.
base::FilePath GetMigrationSentinelPath() {
  base::FilePath user_data_path;
  if (!base::PathService::Get(content::SHELL_DIR_USER_DATA, &user_data_path)) {
    LOG(ERROR) << "Failed to get user data directory for migration sentinel "
                  "file.";
    return base::FilePath();
  }
  return user_data_path.Append(kMigrationSentinelFileName);
}

enum class SentinelStatus {
  kAbsent,
  kPresent,
  kPromotionFailed,
};

// Performs a one-time atomic promotion of legacy record digest (promoted first
// so the sentinel never appears without its digest) and sentinel files from
// base::DIR_CACHE to content::SHELL_DIR_USER_DATA. Must run on
// GetSharedStorageTaskRunner() so atomic writes and fsyncs stay off the UI
// thread.
SentinelStatus HasOrPromoteMigrationSentinel() {
  constexpr size_t kMaxLegacyMetadataBytes = 128;
  const base::FilePath sentinel_path = GetMigrationSentinelPath();
  if (sentinel_path.empty()) {
    return SentinelStatus::kAbsent;
  }
  if (base::PathExists(sentinel_path)) {
    return SentinelStatus::kPresent;
  }
  base::FilePath legacy_cache_dir;
  if (!base::PathService::Get(base::DIR_CACHE, &legacy_cache_dir) ||
      legacy_cache_dir == sentinel_path.DirName()) {
    return SentinelStatus::kAbsent;
  }
  const base::FilePath legacy_sentinel_path =
      legacy_cache_dir.Append(kMigrationSentinelFileName);
  if (!base::PathExists(legacy_sentinel_path)) {
    return SentinelStatus::kAbsent;
  }

  std::vector<base::FilePath> legacy_files_to_delete;
  const base::FilePath legacy_digest_path =
      legacy_cache_dir.Append(kLegacyRecordDigestFileName);
  if (base::PathExists(legacy_digest_path)) {
    const base::FilePath digest_path = GetLegacyRecordDigestPath();
    if (digest_path.empty()) {
      LOG(WARNING) << "Failed to resolve user data path for legacy record "
                      "digest promotion.";
      return SentinelStatus::kPromotionFailed;
    }
    if (!base::PathExists(digest_path)) {
      std::string digest_contents;
      if (!base::ReadFileToStringWithMaxSize(
              legacy_digest_path, &digest_contents, kMaxLegacyMetadataBytes) ||
          !base::CreateDirectory(digest_path.DirName()) ||
          !base::ImportantFileWriter::WriteFileAtomically(digest_path,
                                                          digest_contents)) {
        LOG(WARNING) << "Failed to promote legacy record digest file to "
                     << digest_path.value();
        return SentinelStatus::kPromotionFailed;
      }
    }
    legacy_files_to_delete.push_back(legacy_digest_path);
  }

  std::string sentinel_contents;
  if (!base::ReadFileToStringWithMaxSize(
          legacy_sentinel_path, &sentinel_contents, kMaxLegacyMetadataBytes)) {
    sentinel_contents = "0-0-0";
  }
  if (!base::CreateDirectory(sentinel_path.DirName()) ||
      !base::ImportantFileWriter::WriteFileAtomically(sentinel_path,
                                                      sentinel_contents)) {
    LOG(WARNING) << "Failed to promote legacy migration sentinel file to "
                 << sentinel_path.value();
    return SentinelStatus::kPromotionFailed;
  }
  legacy_files_to_delete.push_back(legacy_sentinel_path);

  for (const base::FilePath& path : legacy_files_to_delete) {
    base::DeleteFile(path);
  }
  return SentinelStatus::kPresent;
}

// Atomically writes the sentinel file `migration_completed.txt` in the
// background so future app launches take the fast path.
void WriteMigrationSentinelBlocking(scoped_refptr<MigrationState> state) {
  WriteSentinelContent(GetMigrationSentinelPath(), state->GetStatusString());
}
#else
base::FilePath GetCacheMigrationSentinelPath() {
  base::FilePath current_cache_path;
  if (!base::PathService::Get(base::DIR_CACHE, &current_cache_path)) {
    LOG(ERROR) << "Failed to get cache directory for migration sentinel file.";
    return base::FilePath();
  }
  return current_cache_path.Append(kMigrationSentinelFileName);
}

base::FilePath GetTargetMigrationSentinelPath(
    const base::FilePath& partition_path) {
  if (kOptimizeMigration) {
    if (partition_path.empty()) {
      LOG(ERROR) << "Storage partition path is empty for migration sentinel.";
      return base::FilePath();
    }
    return partition_path.Append(kMigrationSentinelFileName);
  }
  return GetCacheMigrationSentinelPath();
}

void BackfillUserDataSentinelAsync(const base::FilePath& legacy_cache_sentinel,
                                   const base::FilePath& user_data_sentinel) {
  std::string contents;
  if (!base::ReadFileToString(legacy_cache_sentinel, &contents) ||
      contents.empty()) {
    contents = "0-0-0";
  }
  WriteSentinelContent(user_data_sentinel, contents);
}

void DeleteLegacyStorageFilesBlocking(const std::string& raw_url) {
  const auto remove = GetStorageRecordCallbacks().remove;
  GURL initial_url(raw_url);
  if (initial_url.is_valid()) {
    remove.Run(GetApplicationKey(initial_url));
  }
  remove.Run("");
}
#endif  // BUILDFLAG(IS_STARBOARD)

// Deletes legacy cache subdirectories asynchronously to free up disk space.
// It ensures that it does not accidentally delete the current actively used
// cache directory.
void DeleteOldCacheDirectoryAsync() {
  base::FilePath old_cache_path = GetOldCachePath();
  if (old_cache_path.empty() || !base::PathExists(old_cache_path)) {
    return;
  }

  base::FilePath current_cache_path;
  if (!base::PathService::Get(base::DIR_CACHE, &current_cache_path)) {
    LOG(ERROR) << "Failed to get current cache directory. Skipping "
                  "deletion of old cache path.";
    return;
  }

  // Safety check: Don't delete the directory if it's currently in use.
  if (!old_cache_path.IsParent(current_cache_path) &&
      old_cache_path != current_cache_path) {
    if (!base::DeletePathRecursively(old_cache_path)) {
      LOG(ERROR) << "Failed to delete old cache directory: "
                 << old_cache_path.value();
    }
    return;
  }

  // If the paths overlap, we delete only specific legacy subdirectories.
  const std::vector<std::string> kOldCacheSubpaths = {
      "cache_settings.json",
      "compiled_js",
      "css",
      "font",
      "html",
      "image",
      "other",
      "service_worker_settings.json",
      "settings.json",
      "splash",
      "splash_screen",
      "uncompiled_js",
  };

  for (const auto& subpath : kOldCacheSubpaths) {
    base::FilePath old_cache_subpath = old_cache_path.Append(subpath);
    if (base::PathExists(old_cache_subpath)) {
      if (!base::DeletePathRecursively(old_cache_subpath)) {
        LOG(ERROR) << "Failed to delete old cache subpath: "
                   << old_cache_subpath.value();
      }
    }
  }
}

void SetMigrationStatusUrlParameter(scoped_refptr<MigrationState> state) {
  g_migration_status_param = "migration_status=" + state->GetStatusString();
}

#if BUILDFLAG(IS_STARBOARD)
// Triggers deletion of old cache directories, writes the migration sentinel
// file atomically, and serializes Starboard storage cleanup/manifest writes on
// GetSharedStorageTaskRunner().
void CleanupLegacyFilesAsync(scoped_refptr<MigrationState> state,
                             const std::string& raw_url) {
  base::UmaHistogramEnumeration(kOutcomeHistogram, state->GetOutcome());
  SetMigrationStatusUrlParameter(state);

  auto traits =
      base::TaskTraits{base::MayBlock(), base::TaskPriority::BEST_EFFORT,
                       base::ThreadPolicy::PREFER_BACKGROUND,
                       base::TaskShutdownBehavior::CONTINUE_ON_SHUTDOWN};
  base::ThreadPool::PostTask(FROM_HERE, traits,
                             base::BindOnce(&DeleteOldCacheDirectoryAsync));
  const bool rollback_active = IsLegacyRollbackActive();
  const bool rollback_sunset = IsLegacyRollbackSunset();
  GetSharedStorageTaskRunner()->PostTask(
      FROM_HERE,
      base::BindOnce(
          [](scoped_refptr<MigrationState> state, std::string raw_url,
             bool rollback_active, bool rollback_sunset) {
            WriteMigrationSentinelBlocking(state);
            if (rollback_sunset) {
              RunSunsetLegacyRollbackCleanup(raw_url);
            } else if (rollback_active) {
              DeleteUnnamedFallbackRecord();
              EnsureCleanupManifestWritten(raw_url);
            }
          },
          std::move(state), raw_url, rollback_active, rollback_sunset));
}

// Creates a task that runs the legacy files cleanup and then immediately
// advances the migration pipeline.
Task CleanupLegacyFilesTask(
    scoped_refptr<MigrationState> state,
    std::string raw_url,
    scoped_refptr<base::RefCountedData<bool>> prune_ok) {
  return base::BindOnce(
      [](scoped_refptr<MigrationState> state, std::string raw_url,
         scoped_refptr<base::RefCountedData<bool>> prune_ok,
         base::OnceClosure callback) {
        bool should_cleanup = !prune_ok || prune_ok->data;
        if (IsLegacyRollbackActive() &&
            state->local_storage_result.load(std::memory_order_relaxed) !=
                InjectionResult::kSuccess) {
          should_cleanup = false;
        }
        if (should_cleanup) {
          CleanupLegacyFilesAsync(std::move(state), raw_url);
        } else {
          const MigrationOutcome outcome =
              state->GetOutcome() == MigrationOutcome::kTimeout
                  ? MigrationOutcome::kTimeout
                  : MigrationOutcome::kFailed;
          base::UmaHistogramEnumeration(kOutcomeHistogram, outcome);
          SetMigrationStatusUrlParameter(state);
        }
        std::move(callback).Run();
      },
      std::move(state), std::move(raw_url), std::move(prune_ok));
}

// Defense-in-depth for non-fast-path migration when the sentinel was absent:
// deletes any mirrored localStorage keys absent from the migrated payload plus
// cached access tokens for allowed namespaces.
class PruneStaleKeysState : public base::RefCounted<PruneStaleKeysState> {
 public:
  PruneStaleKeysState(StoragePartitionGetter get_partition,
                      url::Origin origin,
                      std::set<std::string> migrated_keys,
                      scoped_refptr<base::RefCountedData<bool>> prune_ok,
                      base::OnceClosure done)
      : get_partition_(std::move(get_partition)),
        origin_(std::move(origin)),
        migrated_keys_(std::move(migrated_keys)),
        prune_ok_(std::move(prune_ok)),
        done_(std::move(done)) {}

  void Start() {
    content::StoragePartition* partition =
        get_partition_ ? get_partition_.Run() : nullptr;
    if (!partition) {
      OnFailure();
      return;
    }
    timeout_callback_.Reset(
        base::BindOnce(&PruneStaleKeysState::OnFailure, this));
    base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
        FROM_HERE, timeout_callback_.callback(), kReconcileTimeout);
    partition->GetLocalStorageControl()->BindStorageArea(
        blink::StorageKey::CreateFirstParty(origin_),
        area_.BindNewPipeAndPassReceiver());
    area_.set_disconnect_handler(
        base::BindOnce(&PruneStaleKeysState::OnFailure, this));
    area_->GetAll(mojo::NullRemote(),
                  base::BindOnce(&PruneStaleKeysState::OnGetAll, this));
  }

 private:
  friend class base::RefCounted<PruneStaleKeysState>;
  ~PruneStaleKeysState() = default;

  void OnGetAll(std::vector<blink::mojom::KeyValuePtr> data) {
    if (!done_) {
      return;
    }
    std::vector<std::string> keys_to_delete;
    for (const auto& kv : data) {
      std::optional<std::string> key = DecodeLocalStorageString(kv->key);
      if (!key) {
        continue;
      }
      const KeyCategory category = ClassifyLocalStorageKey(*key);
      if (category == KeyCategory::kDropOnReconcile ||
          (IsMirroredKey(*key) &&
           migrated_keys_.find(*key) == migrated_keys_.end())) {
        keys_to_delete.push_back(std::move(*key));
      }
    }
    if (keys_to_delete.empty()) {
      Finish();
      return;
    }
    base::RepeatingClosure barrier = base::BarrierClosure(
        keys_to_delete.size(),
        base::BindOnce(&PruneStaleKeysState::OnDeletesComplete, this));
    for (const std::string& key : keys_to_delete) {
      area_->Delete(
          EncodeLocalStorageString(key), std::nullopt, kReconcileSource,
          base::BindOnce(&PruneStaleKeysState::OnDelete, this, barrier, key));
    }
  }

  void OnDelete(base::RepeatingClosure barrier,
                const std::string& key,
                bool success) {
    if (!success) {
      LOG(ERROR) << "MigrationManager: failed to prune stale key " << key;
      prune_ok_->data = false;
    }
    barrier.Run();
  }

  void OnDeletesComplete() {
    if (!done_) {
      return;
    }
    if (!prune_ok_->data) {
      Finish();
      return;
    }
    content::StoragePartition* partition =
        get_partition_ ? get_partition_.Run() : nullptr;
    if (!partition) {
      OnFailure();
      return;
    }
    partition->GetLocalStorageControl()->FlushWithStatus(
        mojo::WrapCallbackWithDefaultInvokeIfNotRun(
            base::BindPostTaskToCurrentDefault(
                base::BindOnce(&PruneStaleKeysState::OnFlushComplete, this)),
            false));
  }

  void OnFlushComplete(bool success) {
    if (!done_) {
      return;
    }
    if (!success) {
      LOG(ERROR) << "MigrationManager: failed to flush pruned localStorage "
                    "changes.";
      prune_ok_->data = false;
    }
    Finish();
  }

  void OnFailure() {
    prune_ok_->data = false;
    Finish();
  }

  void Finish() {
    if (!done_) {
      return;
    }
    timeout_callback_.Cancel();
    area_.reset();
    std::move(done_).Run();
  }

  StoragePartitionGetter get_partition_;
  const url::Origin origin_;
  const std::set<std::string> migrated_keys_;
  scoped_refptr<base::RefCountedData<bool>> prune_ok_;
  base::OnceClosure done_;
  mojo::Remote<blink::mojom::StorageArea> area_;
  base::CancelableOnceClosure timeout_callback_;
};

Task PruneStaleLocalStorageTask(
    StoragePartitionGetter get_partition,
    const url::Origin& origin,
    std::set<std::string> migrated_keys,
    scoped_refptr<base::RefCountedData<bool>> prune_ok) {
  return base::BindOnce(
      [](StoragePartitionGetter get_partition, url::Origin origin,
         std::set<std::string> migrated_keys,
         scoped_refptr<base::RefCountedData<bool>> prune_ok,
         base::OnceClosure callback) {
        auto state = base::MakeRefCounted<PruneStaleKeysState>(
            std::move(get_partition), std::move(origin),
            std::move(migrated_keys), std::move(prune_ok), std::move(callback));
        state->Start();
      },
      std::move(get_partition), origin, std::move(migrated_keys),
      std::move(prune_ok));
}
#else
// Triggers deletion of old cache directories, deletes the legacy storage
// files without O_CREAT, and writes the migration sentinel file.
void CleanupLegacyFilesAsync(scoped_refptr<MigrationState> state,
                             const std::string& raw_url,
                             const base::FilePath& sentinel_path) {
  base::UmaHistogramEnumeration(kOutcomeHistogram, state->GetOutcome());
  SetMigrationStatusUrlParameter(state);

  auto traits =
      base::TaskTraits{base::MayBlock(), base::TaskPriority::BEST_EFFORT,
                       base::ThreadPolicy::PREFER_BACKGROUND,
                       base::TaskShutdownBehavior::CONTINUE_ON_SHUTDOWN};
  base::ThreadPool::PostTask(FROM_HERE, traits,
                             base::BindOnce(&DeleteOldCacheDirectoryAsync));
  GetSharedStorageTaskRunner()->PostTask(
      FROM_HERE, base::BindOnce(
                     [](scoped_refptr<MigrationState> state,
                        std::string raw_url, base::FilePath sentinel_path) {
                       WriteSentinelContent(sentinel_path,
                                            state->GetStatusString());
                       DeleteLegacyStorageFilesBlocking(raw_url);
                     },
                     std::move(state), raw_url, sentinel_path));
}

// Creates a task that runs the legacy files cleanup and then immediately
// advances the migration pipeline.
Task CleanupLegacyFilesTask(scoped_refptr<MigrationState> state,
                            std::string raw_url,
                            base::FilePath sentinel_path) {
  return base::BindOnce(
      [](scoped_refptr<MigrationState> state, std::string raw_url,
         base::FilePath sentinel_path, base::OnceClosure callback) {
        CleanupLegacyFilesAsync(std::move(state), raw_url, sentinel_path);
        std::move(callback).Run();
      },
      std::move(state), std::move(raw_url), std::move(sentinel_path));
}
#endif  // BUILDFLAG(IS_STARBOARD)

// Emits UMA metrics for the total duration of the migration process.
Task RecordMigrationDurationTask(
    std::unique_ptr<base::ElapsedTimer> elapsed_timer) {
  return base::BindOnce(
      [](std::unique_ptr<base::ElapsedTimer> elapsed_timer,
         base::OnceClosure callback) {
        base::TimeDelta elapsed = elapsed_timer->Elapsed();
        base::UmaHistogramTimes(kDurationHistogram, elapsed);
        LOG(INFO) << "Cookie and localStorage migration completed in "
                  << elapsed.InMilliseconds() << " ms.";
        std::move(callback).Run();
      },
      std::move(elapsed_timer));
}

// ============================================================================
// Legacy Storage Reader
// ============================================================================

struct LegacyStorageReadOutput {
  StorageReadResult result = StorageReadResult::kSuccess;
  std::unique_ptr<cobalt::storage::Storage> storage;
};

// Reads the legacy Starboard storage record from disk and parses it into a
// cobalt::storage::Storage protobuf, alongside the final StorageReadResult.
LegacyStorageReadOutput ReadAndParseLegacyStorageRecord(
    const GURL& initial_url) {
  StorageReadResult result = StorageReadResult::kSuccess;
  std::unique_ptr<cobalt::storage::Storage> storage;

  [&]() {
    if (!initial_url.is_valid()) {
      result = StorageReadResult::kRecordInvalid;
      return;
    }

    const std::string partition_key = GetApplicationKey(initial_url);
    auto read_result =
        ReadStorageRecord(partition_key, kMaxMigrationRecordReadBytes);
    if (!read_result.has_value() &&
        read_result.error() == StorageRecordReadError::kAbsentOrEmpty &&
        partition_key == GetApplicationKey(GURL(::switches::kDefaultURL))) {
      read_result = ReadStorageRecord("", kMaxMigrationRecordReadBytes);
    }
    if (!read_result.has_value()) {
      switch (read_result.error()) {
        case StorageRecordReadError::kAbsentOrEmpty:
          result = StorageReadResult::kRecordInvalid;
          return;
        case StorageRecordReadError::kTooLarge:
          result = StorageReadResult::kSizeTooLarge;
          return;
        case StorageRecordReadError::kIoError:
          result = StorageReadResult::kReadMismatch;
          return;
      }
    }

    auto parsed = ParseLegacyStorageRecord(*read_result);
    if (!parsed.has_value()) {
      switch (parsed.error()) {
        case StorageRecordParseError::kTooSmall:
          result = StorageReadResult::kSizeTooSmall;
          return;
        case StorageRecordParseError::kHeaderMismatch:
          result = StorageReadResult::kHeaderMismatch;
          return;
        case StorageRecordParseError::kParseError:
          result = StorageReadResult::kParseError;
          return;
      }
    }
    storage = std::move(*parsed);
  }();

  if (storage) {
    LOG(INFO) << "Successfully parsed storage. Cookies: "
              << storage->cookies_size()
              << ", LocalStorage groups: " << storage->local_storages_size();
  } else {
    LOG(INFO) << "Legacy storage was not found or failed to parse.";
  }
  return {result, std::move(storage)};
}

// ============================================================================
// Cookie Migration Utilities
// ============================================================================

// Retrieves the CookieManager for the given StoragePartition.
network::mojom::CookieManager* GetCookieManager(
    content::StoragePartition* partition) {
  return partition->GetCookieManagerForBrowserProcess();
}

// ============================================================================
// LocalStorage Migration Utilities
// ============================================================================

// Binds a mojo remote to the StorageArea for the given origin, allowing direct
// write access to the DOM Storage subsystem.
void GetLocalStorageArea(content::StoragePartition* partition,
                         const url::Origin& origin,
                         mojo::Remote<blink::mojom::StorageArea>& out_area) {
  auto storage_key = blink::StorageKey::CreateFirstParty(origin);
  partition->GetLocalStorageControl()->BindStorageArea(
      storage_key, out_area.BindNewPipeAndPassReceiver());
}

// Formats a string to match the internal binary layout expected by the
// Chromium LocalStorage database backend (LevelDB).
std::vector<uint8_t> FormatStringForLocalStorage(const std::string& input) {
  return EncodeLocalStorageString(input);
}

}  // namespace

std::string GetApplicationKey(const GURL& url) {
  std::string encoded_url;
  base::Base64UrlEncode(url_matcher::util::Normalize(url).spec(),
                        base::Base64UrlEncodePolicy::INCLUDE_PADDING,
                        &encoded_url);
  return encoded_url;
}

// static
std::string MigrationManager::GetMigrationStatusUrlParameter() {
  return g_migration_status_param;
}

// static
void MigrationManager::ResetMigrationStatusForTesting() {
  g_migration_status_param.clear();
}

// static
// Groups multiple sequential asynchronous tasks into a single chain of
// callbacks. When the returned Task is invoked, it will execute the first task,
// which in turn will trigger the second, and so on, until all tasks are run.
Task MigrationManager::GroupTasks(std::vector<Task> tasks) {
  return base::BindOnce(
      [](std::vector<Task> tasks, base::OnceClosure callback) {
        base::OnceClosure all_tasks_closure = std::move(callback);
        for (Task& task : base::Reversed(tasks)) {
          all_tasks_closure =
              base::BindOnce(std::move(task), std::move(all_tasks_closure));
        }
        std::move(all_tasks_closure).Run();
      },
      std::move(tasks));
}

// Executes the entire one-time migration pipeline.
// If the migration has already completed on a previous launch (determined by
// the presence of a sentinel file), this function instantly invokes the
// done_callback to resume app startup immediately.
#if BUILDFLAG(IS_STARBOARD)
void MigrationManager::RunMigration(StoragePartitionGetter get_partition,
                                    ReconcileCallback done_callback) {
#else
void MigrationManager::RunMigration(StoragePartitionGetter get_partition,
                                    base::OnceClosure done_callback) {
#endif  // BUILDFLAG(IS_STARBOARD)
  LOG(INFO) << "Starting Pre-MainLoop Migration.";

  auto elapsed_timer = std::make_unique<base::ElapsedTimer>();
  const std::string raw_url =
      switches::GetInitialURL(*base::CommandLine::ForCurrentProcess());

  auto start_read = base::BindOnce([](StoragePartitionGetter get_partition,
                                      std::string raw_url,
                                      std::unique_ptr<base::ElapsedTimer>
                                          elapsed_timer,
#if BUILDFLAG(IS_STARBOARD)
                                      ReconcileCallback done_callback
#else
                                      base::FilePath target_sentinel_path,
                                      base::OnceClosure done_callback
#endif  // BUILDFLAG(IS_STARBOARD)
                                   ) {
    GURL initial_url(raw_url);
    if (!initial_url.is_valid()) {
      LOG(INFO) << "RunMigration invalid URL early exit.";
#if BUILDFLAG(IS_STARBOARD)
      std::move(done_callback).Run(ReconcileResult(/*ok=*/true, std::nullopt));
#else
      std::move(done_callback).Run();
#endif  // BUILDFLAG(IS_STARBOARD)
      return;
    }
    url::Origin origin = url::Origin::Create(initial_url);

    // Offload Starboard storage I/O onto the shared serialized sequence so
    // no record is ever opened on the browser UI sequence.
    GetSharedStorageTaskRunner()->PostTaskAndReplyWithResult(
        FROM_HERE,
        base::BindOnce(&ReadAndParseLegacyStorageRecord, initial_url),
        base::BindOnce(
            [](StoragePartitionGetter get_partition, std::string raw_url,
               url::Origin origin,
               std::unique_ptr<base::ElapsedTimer> elapsed_timer,
#if BUILDFLAG(IS_STARBOARD)
               ReconcileCallback done_callback,
#else
               base::FilePath target_sentinel_path,
               base::OnceClosure done_callback,
#endif  // BUILDFLAG(IS_STARBOARD)
               LegacyStorageReadOutput parsed_storage) {
              if (!get_partition || !get_partition.Run()) {
#if BUILDFLAG(IS_STARBOARD)
                std::move(done_callback)
                    .Run(ReconcileResult(/*ok=*/false, std::nullopt));
#else
                std::move(done_callback).Run();
#endif  // BUILDFLAG(IS_STARBOARD)
                return;
              }
              StorageReadResult read_result = parsed_storage.result;
              auto storage = std::move(parsed_storage.storage);
              base::UmaHistogramEnumeration(kReadResultHistogram, read_result);

              auto state = base::MakeRefCounted<MigrationState>();
              state->read_result = read_result;
              state->has_data_to_migrate =
                  storage && (storage->cookies_size() > 0 ||
                              storage->local_storages_size() > 0);

              if (!state->has_data_to_migrate) {
#if BUILDFLAG(IS_STARBOARD)
                if (IsLegacyRollbackActive() &&
                    read_result == StorageReadResult::kSuccess) {
                  ReconcileLocalStorageWithEntries(
                      std::move(get_partition), origin,
                      /*c25_mirrored=*/{},
                      base::BindOnce(
                          [](scoped_refptr<MigrationState> state,
                             std::string raw_url, ReconcileCallback done,
                             ReconcileResult result) {
                            if (result.ok) {
                              CleanupLegacyFilesAsync(std::move(state),
                                                      raw_url);
                            } else {
                              base::UmaHistogramEnumeration(
                                  kOutcomeHistogram, MigrationOutcome::kFailed);
                              SetMigrationStatusUrlParameter(state);
                            }
                            std::move(done).Run(std::move(result));
                          },
                          state, std::move(raw_url), std::move(done_callback)));
                  return;
                }
                const bool unreadable_record =
                    read_result == StorageReadResult::kSizeTooSmall ||
                    read_result == StorageReadResult::kSizeTooLarge ||
                    read_result == StorageReadResult::kReadMismatch ||
                    read_result == StorageReadResult::kHeaderMismatch ||
                    read_result == StorageReadResult::kParseError;
                LOG(INFO) << "Nothing to migrate.";
                if (unreadable_record) {
                  base::UmaHistogramEnumeration(kOutcomeHistogram,
                                                state->GetOutcome());
                  SetMigrationStatusUrlParameter(state);
                } else {
                  CleanupLegacyFilesAsync(state, raw_url);
                }
                std::move(done_callback)
                    .Run(ReconcileResult(!unreadable_record, std::nullopt));
#else
                LOG(INFO) << "Nothing to migrate.";
                CleanupLegacyFilesAsync(state, raw_url, target_sentinel_path);
                std::move(done_callback).Run();
#endif  // BUILDFLAG(IS_STARBOARD)
                return;
              }

              base::UmaHistogramCounts1000(kCookiesCountHistogram,
                                           storage->cookies_size());
              base::UmaHistogramCounts1000(kLocalStorageCountHistogram,
                                           storage->local_storages_size());

              LOG(INFO) << "RunMigration setup took "
                        << elapsed_timer->Elapsed().InMilliseconds() << " ms.";

              auto local_storage_items = ToLocalStorageItems(origin, *storage);
              std::vector<Task> tasks;
              tasks.push_back(CookieTask(get_partition,
                                         ToCanonicalCookies(*storage), state));
#if BUILDFLAG(IS_STARBOARD)
              auto prune_ok =
                  base::MakeRefCounted<base::RefCountedData<bool>>(true);
              const bool rollback_active = IsLegacyRollbackActive();
              std::set<std::string> migrated_keys;
              if (rollback_active) {
                for (const auto& item : local_storage_items) {
                  migrated_keys.insert(item->first);
                }
              }
              tasks.push_back(LocalStorageTask(get_partition, origin,
                                               std::move(local_storage_items),
                                               state));
              if (rollback_active) {
                tasks.push_back(PruneStaleLocalStorageTask(
                    get_partition, origin, std::move(migrated_keys), prune_ok));
              }
              tasks.push_back(
                  RecordMigrationDurationTask(std::move(elapsed_timer)));
              tasks.push_back(
                  CleanupLegacyFilesTask(state, std::move(raw_url), prune_ok));

              base::OnceClosure finish = base::BindOnce(
                  [](scoped_refptr<MigrationState> state,
                     scoped_refptr<base::RefCountedData<bool>> prune_ok,
                     ReconcileCallback done) {
                    const bool local_storage_ok =
                        state->local_storage_result.load(
                            std::memory_order_relaxed) ==
                        InjectionResult::kSuccess;
                    std::move(done).Run(ReconcileResult(
                        local_storage_ok && prune_ok->data, std::nullopt));
                  },
                  state, prune_ok, std::move(done_callback));
              std::move(GroupTasks(std::move(tasks))).Run(std::move(finish));
#else
              tasks.push_back(LocalStorageTask(get_partition, origin,
                                               std::move(local_storage_items),
                                               state));
              tasks.push_back(
                  RecordMigrationDurationTask(std::move(elapsed_timer)));
              tasks.push_back(CleanupLegacyFilesTask(
                  state, std::move(raw_url), std::move(target_sentinel_path)));
              std::move(GroupTasks(std::move(tasks)))
                  .Run(std::move(done_callback));
#endif  // BUILDFLAG(IS_STARBOARD)
            },
            std::move(get_partition), std::move(raw_url), origin,
            std::move(elapsed_timer),
#if !BUILDFLAG(IS_STARBOARD)
            std::move(target_sentinel_path),
#endif  // !BUILDFLAG(IS_STARBOARD)
            std::move(done_callback)));
  });

#if BUILDFLAG(IS_STARBOARD)
  // Fast Path: Check for the sentinel file (and perform any one-time atomic
  // promotion from base::DIR_CACHE) on the shared storage sequence so atomic
  // writes and fsyncs stay off the UI thread.
  GetSharedStorageTaskRunner()->PostTaskAndReplyWithResult(
      FROM_HERE, base::BindOnce(&HasOrPromoteMigrationSentinel),
      base::BindOnce(
          [](StoragePartitionGetter get_partition, std::string raw_url,
             std::unique_ptr<base::ElapsedTimer> elapsed_timer,
             ReconcileCallback done_callback,
             base::OnceCallback<void(StoragePartitionGetter, std::string,
                                     std::unique_ptr<base::ElapsedTimer>,
                                     ReconcileCallback)> start_read,
             SentinelStatus sentinel_status) {
            if (!get_partition || !get_partition.Run()) {
              std::move(done_callback)
                  .Run(ReconcileResult(/*ok=*/false, std::nullopt));
              return;
            }
            if (sentinel_status == SentinelStatus::kPromotionFailed) {
              LOG(WARNING) << "Legacy migration marker promotion failed; "
                              "skipping migration and rollback writer until "
                              "next launch.";
              std::move(done_callback)
                  .Run(ReconcileResult(/*ok=*/false, std::nullopt));
              return;
            }
            if (sentinel_status == SentinelStatus::kPresent) {
              LOG(INFO) << "Migration sentinel file found. Skipping migration.";
              base::UmaHistogramEnumeration(kOutcomeHistogram,
                                            MigrationOutcome::kFastPath);
              if (IsLegacyRollbackSunset()) {
                LOG(INFO) << "RunMigration fast path took "
                          << elapsed_timer->Elapsed().InMilliseconds()
                          << " ms.";
                base::UmaHistogramTimes(kFastPathDurationHistogram,
                                        elapsed_timer->Elapsed());
                GetSharedStorageTaskRunner()->PostTask(
                    FROM_HERE,
                    base::BindOnce(&RunSunsetLegacyRollbackCleanup, raw_url));
                std::move(done_callback)
                    .Run(ReconcileResult(/*ok=*/true, std::nullopt));
                return;
              }
              if (!IsLegacyRollbackActive()) {
                LOG(INFO) << "RunMigration fast path took "
                          << elapsed_timer->Elapsed().InMilliseconds()
                          << " ms.";
                base::UmaHistogramTimes(kFastPathDurationHistogram,
                                        elapsed_timer->Elapsed());
                std::move(done_callback)
                    .Run(ReconcileResult(/*ok=*/true, std::nullopt));
                return;
              }
              ReconcileCredentialsFromLegacyRecordForInitialUrl(
                  std::move(get_partition),
                  base::BindOnce(
                      [](std::unique_ptr<base::ElapsedTimer> timer,
                         ReconcileCallback done, ReconcileResult result) {
                        const base::TimeDelta elapsed = timer->Elapsed();
                        LOG(INFO) << "RunMigration fast path took "
                                  << elapsed.InMilliseconds() << " ms.";
                        base::UmaHistogramTimes(kFastPathDurationHistogram,
                                                elapsed);
                        std::move(done).Run(std::move(result));
                      },
                      std::move(elapsed_timer), std::move(done_callback)));
              GetSharedStorageTaskRunner()->PostTask(
                  FROM_HERE, base::BindOnce(
                                 [](std::string raw_url) {
                                   DeleteUnnamedFallbackRecord();
                                   EnsureCleanupManifestWritten(raw_url);
                                 },
                                 std::move(raw_url)));
              return;
            }
            std::move(start_read)
                .Run(std::move(get_partition), std::move(raw_url),
                     std::move(elapsed_timer), std::move(done_callback));
          },
          std::move(get_partition), raw_url, std::move(elapsed_timer),
          std::move(done_callback), std::move(start_read)));
#else
  // Fast Path: If the sentinel file exists, migration is already done.
  content::StoragePartition* partition =
      get_partition ? get_partition.Run() : nullptr;
  const base::FilePath partition_path =
      partition ? partition->GetPath() : base::FilePath();
  const base::FilePath target_sentinel_path =
      GetTargetMigrationSentinelPath(partition_path);
  bool sentinel_exists =
      !target_sentinel_path.empty() && base::PathExists(target_sentinel_path);
  if (!sentinel_exists && kOptimizeMigration) {
    const base::FilePath legacy_cache_sentinel =
        GetCacheMigrationSentinelPath();
    if (!legacy_cache_sentinel.empty() &&
        base::PathExists(legacy_cache_sentinel)) {
      sentinel_exists = true;
      if (!target_sentinel_path.empty()) {
        base::ThreadPool::PostTask(
            FROM_HERE,
            {base::MayBlock(), base::TaskPriority::BEST_EFFORT,
             base::ThreadPolicy::PREFER_BACKGROUND,
             base::TaskShutdownBehavior::CONTINUE_ON_SHUTDOWN},
            base::BindOnce(&BackfillUserDataSentinelAsync,
                           legacy_cache_sentinel, target_sentinel_path));
      }
    }
  }
  if (sentinel_exists) {
    LOG(INFO) << "Migration sentinel file found. Skipping migration.";
    LOG(INFO) << "RunMigration fast path took "
              << elapsed_timer->Elapsed().InMilliseconds() << " ms.";
    base::UmaHistogramEnumeration(kOutcomeHistogram,
                                  MigrationOutcome::kFastPath);
    base::UmaHistogramTimes(kFastPathDurationHistogram,
                            elapsed_timer->Elapsed());
    std::move(done_callback).Run();
    return;
  }
  std::move(start_read)
      .Run(std::move(get_partition), raw_url, std::move(elapsed_timer),
           target_sentinel_path, std::move(done_callback));
#endif  // BUILDFLAG(IS_STARBOARD)
}

// static
// Converts the legacy protobuf format for cookies into Chromium's
// CanonicalCookie format.
std::vector<std::unique_ptr<net::CanonicalCookie>>
MigrationManager::ToCanonicalCookies(const cobalt::storage::Storage& storage) {
  std::vector<std::unique_ptr<net::CanonicalCookie>> cookies;
  for (auto& c : storage.cookies()) {
    // CRITICAL for M138: SameSite=None MUST be Secure.
    // We force is_secure to true because legacy Cobalt cookies
    // often lack this bit but require cross-site access.
    bool is_secure = true;

    base::Time creation_time =
        base::Time::FromInternalValue(c.creation_time_us());
    base::Time expiration_time =
        base::Time::FromInternalValue(c.expiration_time_us());

    // Legacy Cobalt cookies might have arbitrarily high expiration dates.
    // Cap the expiration date at the Chromium limit to pass the
    // DCHECK(cookie->IsCanonical()) check during
    // CookieManager::SetCanonicalCookie.
    expiration_time = net::CanonicalCookie::ValidateAndAdjustExpiryDate(
        expiration_time, creation_time, net::CookieSourceScheme::kSecure);

    auto cookie = net::CanonicalCookie::FromStorage(
        c.name(), c.value(), c.domain(), c.path(), creation_time,
        expiration_time, base::Time::FromInternalValue(c.last_access_time_us()),
        creation_time, is_secure, c.http_only(),
        net::CookieSameSite::NO_RESTRICTION,  // SameSite=None
        net::COOKIE_PRIORITY_DEFAULT,
        std::nullopt,  // PartitionKey
        // Since we use https:// in CookieTask, use kSecure here.
        net::CookieSourceScheme::kSecure, 443, net::CookieSourceType::kOther);

    if (cookie) {
      if (cookie->IsCanonical()) {
        cookies.push_back(std::move(cookie));
      } else {
        LOG(ERROR) << "Cookie failed IsCanonical() check: "
                   << cookie->DebugString();
      }
    } else {
      LOG(ERROR) << "Failed to create CanonicalCookie from legacy "
                    "storage for: "
                 << "name=" << c.name() << " domain=" << c.domain()
                 << " path=" << c.path();
    }
  }
  return cookies;
}

// static
// Returns an asynchronous task that injects all legacy cookies into the new
// Chromium Network Service.

// Timeout Behavior Summary:
// If a 2-second timeout fires during CookieTask, this state guarantees the
// application startup callback is executed immediately to prevent blocking.
// The Mojo IPC connections are kept alive by the pending callbacks.
// - If the background thread eventually succeeds: the data is successfully
//   written to disk, UMA metrics are recorded, but this state swallows the
//   late callback (a no-op) to prevent running the startup callback twice.
//   The MigrationState ignores the late success, remaining as 'kTimeout'.
// - If the background thread hangs indefinitely: the thread remains blocked,
//   consuming resources or preventing further storage operations. The closures
//   and Mojo pipes are leaked for the lifetime of the application, but the
//   main thread remains unblocked and the application continues running.
Task MigrationManager::CookieTask(
    StoragePartitionGetter get_partition,
    std::vector<std::unique_ptr<net::CanonicalCookie>> cookies,
    scoped_refptr<MigrationState> state) {
  return base::BindOnce(
      [](StoragePartitionGetter get_partition,
         std::vector<std::unique_ptr<net::CanonicalCookie>> cookies,
         scoped_refptr<MigrationState> state, base::OnceClosure callback) {
        if (cookies.empty()) {
          std::move(callback).Run();
          return;
        }

        content::StoragePartition* partition =
            get_partition ? get_partition.Run() : nullptr;
        if (!partition) {
          state->UpdateCookieResult(InjectionResult::kError);
          std::move(callback).Run();
          return;
        }

        auto* cookie_manager = GetCookieManager(partition);
        auto shared_state = base::MakeRefCounted<SharedClosureState>();
        shared_state->cb = std::move(callback);

        // Success Path: The barrier executes the callback when all cookies are
        // injected.
        base::RepeatingClosure barrier = base::BarrierClosure(
            cookies.size(), base::BindOnce(
                                [](scoped_refptr<SharedClosureState> state) {
                                  LOG(INFO) << "Cookie injection complete.";
                                  state->Run();
                                },
                                shared_state));

        for (auto& cookie : cookies) {
          std::string name = cookie->Name();

          // M138/Network Service: Ensure the source_url is a full GURL
          // representing the cookie's domain to satisfy Schemeful Site checks.
          std::string host = cookie->Domain();
          if (!host.empty() && host[0] == '.') {
            host = host.substr(1);
          }
          GURL source_url("https://" + host + cookie->Path());

          // M138 Change: Explicitly set the SameSite Context to Inclusive.
          // This prevents IsSetPermittedInContext from crashing when it sees
          // a legacy cookie that doesn't match strict modern site rules.
          net::CookieOptions options = net::CookieOptions::MakeAllInclusive();
          options.set_same_site_cookie_context(
              net::CookieOptions::SameSiteCookieContext::MakeInclusive());

          // Mojo IPC call to the Network Service.
          cookie_manager->SetCanonicalCookie(
              *cookie, source_url, options,
              base::BindOnce(
                  [](base::RepeatingClosure barrier, std::string cookie_name,
                     scoped_refptr<MigrationState> state,
                     net::CookieAccessResult result) {
                    if (!result.status.IsInclude()) {
                      LOG(ERROR)
                          << "SetCanonicalCookie failed for: " << cookie_name
                          << " with status: " << result.status.GetDebugString();
                    }

                    InjectionResult inj_result = result.status.IsInclude()
                                                     ? InjectionResult::kSuccess
                                                     : InjectionResult::kError;

                    // Restored UMA Histograms
                    base::UmaHistogramEnumeration(
                        kCookieInjectionResultHistogram, inj_result);

                    state->UpdateCookieResult(inj_result);
                    barrier.Run();
                  },
                  barrier, name, state));
        }

        // Hard timeout fallback: guarantee app startup resumes after 2 seconds.
        base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
            FROM_HERE,
            base::BindOnce(
                [](scoped_refptr<SharedClosureState> shared_state,
                   scoped_refptr<MigrationState> migration_state) {
                  if (shared_state->cb) {
                    LOG(ERROR) << "Cookie injection timed out after 2 "
                                  "seconds. Proceeding anyway.";
                    migration_state->UpdateCookieResult(
                        InjectionResult::kTimeout);
                    shared_state->Run();
                  }
                },
                shared_state, state),
            base::Seconds(2));
      },
      std::move(get_partition), std::move(cookies), state);
}

// static
// Filters the legacy protobuf to retrieve only the LocalStorage key-value pairs
// belonging to the primary URL origin.
std::vector<std::unique_ptr<std::pair<std::string, std::string>>>
MigrationManager::ToLocalStorageItems(const url::Origin& page_origin,
                                      const cobalt::storage::Storage& storage) {
  std::vector<std::unique_ptr<std::pair<std::string, std::string>>> entries;
  for (const auto& local_storages : storage.local_storages()) {
    if (!IsHttpsSameOrigin(page_origin, local_storages.serialized_origin())) {
      continue;
    }

    for (const auto& local_storage_entry :
         local_storages.local_storage_entries()) {
      entries.emplace_back(new std::pair<std::string, std::string>(
          local_storage_entry.key(), local_storage_entry.value()));
    }
  }
  LOG(INFO) << "ToLocalStorageItems complete. Count=" << entries.size();
  return entries;
}

// static
// Returns an asynchronous task that injects all legacy LocalStorage key-value
// pairs into the Chromium Storage Service. This is executed as a multi-step
// sequence:
// 1. Send all Put commands over Mojo.
// 2. Call Flush() to ensure LocalStorage key-value pairs are in memory.
Task MigrationManager::LocalStorageTask(
    StoragePartitionGetter get_partition,
    const url::Origin& origin,
    std::vector<std::unique_ptr<std::pair<std::string, std::string>>> pairs,
    scoped_refptr<MigrationState> state) {
  return base::BindOnce(
      [](StoragePartitionGetter get_partition, url::Origin origin,
         std::vector<std::unique_ptr<std::pair<std::string, std::string>>>
             pairs,
         scoped_refptr<MigrationState> state, base::OnceClosure callback) {
        if (pairs.empty()) {
          LOG(INFO) << "No LocalStorage pairs, finishing.";
          std::move(callback).Run();
          return;
        }

        content::StoragePartition* partition =
            get_partition ? get_partition.Run() : nullptr;
        if (!partition) {
          state->UpdateLocalStorageResult(InjectionResult::kError);
          std::move(callback).Run();
          return;
        }

        // Shared context to keep the mojo::Remote alive until the entire
        // pipeline finishes.
        auto shared_state = base::MakeRefCounted<SharedClosureState>();
        shared_state->cb = std::move(callback);

        GetLocalStorageArea(partition, origin, shared_state->storage_area);
        shared_state->storage_area.set_disconnect_handler(base::BindOnce(
            [](scoped_refptr<SharedClosureState> shared_state,
               scoped_refptr<MigrationState> migration_state) {
              if (shared_state->cb) {
                LOG(ERROR) << "LocalStorage migration disconnected.";
                migration_state->UpdateLocalStorageResult(
                    InjectionResult::kError);
                shared_state->Run();
              }
            },
            shared_state, state));
        shared_state->timeout_callback.Reset(base::BindOnce(
            [](scoped_refptr<SharedClosureState> shared_state,
               scoped_refptr<MigrationState> migration_state) {
              if (shared_state->cb) {
                LOG(ERROR) << "LocalStorage migration timed out after 2 "
                              "seconds. Proceeding anyway.";
                migration_state->UpdateLocalStorageResult(
                    InjectionResult::kTimeout);
                shared_state->Run();
              }
            },
            shared_state, state));
        base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
            FROM_HERE, shared_state->timeout_callback.callback(),
            base::Seconds(2));

        // STEP 2: Flush step.
        // Tells the Storage Service to commit the LevelDB transactions to disk.
        // We use BindOnce with shared_state to ensure it is kept alive.
        base::OnceClosure flush_step = base::BindOnce(
            [](StoragePartitionGetter get_partition,
               scoped_refptr<MigrationState> state,
               scoped_refptr<SharedClosureState> shared_state) {
              if (!shared_state->cb) {
                return;
              }
              content::StoragePartition* partition =
                  get_partition ? get_partition.Run() : nullptr;
              if (!partition) {
                state->UpdateLocalStorageResult(InjectionResult::kError);
                shared_state->Run();
                return;
              }
              LOG(INFO) << "LocalStorage Puts complete. Flushing...";
#if BUILDFLAG(IS_STARBOARD)
              if (IsLegacyRollbackActive()) {
                partition->GetLocalStorageControl()->FlushWithStatus(
                    mojo::WrapCallbackWithDefaultInvokeIfNotRun(
                        base::BindPostTaskToCurrentDefault(base::BindOnce(
                            [](scoped_refptr<MigrationState> state,
                               scoped_refptr<SharedClosureState> shared_state,
                               bool success) {
                              if (!shared_state->cb) {
                                return;
                              }
                              if (!success) {
                                LOG(ERROR)
                                    << "MigrationManager: failed to flush "
                                       "migrated localStorage changes.";
                                state->UpdateLocalStorageResult(
                                    InjectionResult::kError);
                              }
                              shared_state->Run();
                            },
                            std::move(state), std::move(shared_state))),
                        false));
                return;
              }
#endif  // BUILDFLAG(IS_STARBOARD)
              partition->GetLocalStorageControl()->Flush();

              // Proceed immediately. Flush() is non-blocking and we don't need
              // to wait for disk IO to complete before starting the app.
              shared_state->Run();
            },
            std::move(get_partition), state, shared_state);

        // STEP 1: Put keys step.
        // Iterates through all k/v pairs and sends Mojo Put commands.
        // The `flush_step` runs only when the barrier closes (all Puts have
        // responded).
        base::RepeatingClosure barrier =
            base::BarrierClosure(pairs.size(), std::move(flush_step));

        for (const auto& pair : pairs) {
          std::string key_str = pair->first;
          std::vector<uint8_t> key = FormatStringForLocalStorage(pair->first);
          std::vector<uint8_t> value =
              FormatStringForLocalStorage(pair->second);

          LOG(INFO) << "Put for key: " << key_str;
          shared_state->storage_area->Put(
              key, value, std::nullopt, "migration\n",
              base::BindOnce(
                  [](base::RepeatingClosure barrier, std::string key_str,
                     scoped_refptr<MigrationState> state,
                     scoped_refptr<SharedClosureState> keep_alive,
                     bool success) {
                    if (success) {
                      LOG(INFO) << "Put SUCCESS for key: " << key_str;
                    } else {
                      LOG(ERROR) << "Put FAILED for key: " << key_str;
                    }
                    InjectionResult inj_result = success
                                                     ? InjectionResult::kSuccess
                                                     : InjectionResult::kError;
                    base::UmaHistogramEnumeration(
                        kLocalStorageInjectionResultHistogram, inj_result);
                    state->UpdateLocalStorageResult(inj_result);
                    barrier.Run();
                  },
                  barrier, key_str, state, shared_state));
        }
      },
      std::move(get_partition), origin, std::move(pairs), state);
}

}  // namespace migrate_storage_record
}  // namespace cobalt
