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

// Maintains a minimal Cobalt 25-readable Starboard storage record for the
// initial URL origin on Starboard platforms so rolling back from Cobalt 27 to
// Cobalt 25 preserves sign-in state and local PIN/parental control settings,
// and reconciles Cobalt 25 credential changes on re-upgrade.

#ifndef COBALT_SHELL_BROWSER_MIGRATE_STORAGE_RECORD_LEGACY_STORAGE_WRITER_H_
#define COBALT_SHELL_BROWSER_MIGRATE_STORAGE_RECORD_LEGACY_STORAGE_WRITER_H_

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "base/files/file_path.h"
#include "base/functional/callback.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "base/sequence_checker.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "cobalt/shell/browser/migrate_storage_record/storage_record_util.h"
#include "mojo/public/cpp/bindings/pending_receiver.h"
#include "mojo/public/cpp/bindings/pending_remote.h"
#include "mojo/public/cpp/bindings/receiver.h"
#include "mojo/public/cpp/bindings/remote.h"
#include "third_party/blink/public/mojom/dom_storage/storage_area.mojom.h"
#include "url/origin.h"

namespace base {
class SequencedTaskRunner;
}  // namespace base

namespace content {
class StoragePartition;
}  // namespace content

namespace cobalt {
namespace storage {
class Storage;
}  // namespace storage

namespace migrate_storage_record {

// Allowed Living Room app localStorage namespaces (on the origin of the initial
// URL) whose credential and safety keys are mirrored and reconciled.
inline constexpr std::string_view kLegacyStorageNamespaces[] = {
    "yt.leanback.default", "yt.tv.upg",     "yt.tv.simply",
    "yt.tv.audio",         "yt.tv.preview",
};

// Identity suffixes mirrored under every allowed namespace.
inline constexpr std::string_view kLegacyCredentialSuffixes[] = {
    "available-identities",
    "last-identity-used",
};

// Client-local PIN and parental/safety suffixes mirrored atomically alongside
// identity keys under every allowed namespace (plus any extra suffixes supplied
// via CobaltLegacyRollbackRecord_extra_key_suffixes).
inline constexpr std::string_view kLegacySecuritySuffixes[] = {
    "ACCOUNT_CODE",
    "PARENT_CODE",
    "pin_code_rate_limit",
    "safe-mode-enabled",
    "ADVISORY_RATING_RESTRICTIONS",
    "PRE_APP_USER_SETTING_FOR_LIVING_ROOM",
    "sandboxed-visitor-id",
    "kids-signed-out-experience-enabled",
    "KIDS_CORPUS_PREFERENCE",
    "KIDS_SEARCH",
    "KIDS_PROFILE_PIN",
    "family_gate_toggle",
};

// Exact YouTube TV setting key mirrored without widening to sibling namespaces.
inline constexpr std::string_view kUpgClientSettingsKey =
    "yt.tv.upg::client-settings";

// OAuth access-token cache suffix. Never written to the legacy record; deleted
// during reconciliation so no cached access token outlives its identity.
inline constexpr std::string_view kCachedAccessTokensSuffix =
    "cached-access-tokens";
inline constexpr char kCachedAccessTokensKey[] =
    "yt.leanback.default::cached-access-tokens";

// Metadata files colocated in content::SHELL_DIR_USER_DATA alongside
// migration_completed.txt.
inline constexpr char kLegacyRecordDigestFileName[] =
    "legacy_record_sha256.txt";
inline constexpr char kDeletedRecordDigestSentinel[] = "DELETED";
inline constexpr char kC27CleanupNonceFileName[] = "c27_cleanup_nonce.txt";
inline constexpr size_t kC27CleanupNonceLength = 32;

// Shared named Starboard storage record listing active Cobalt 27 profile paths
// and their ownership nonces so Cobalt 25 cleanup handles arbitrary layouts.
inline constexpr char kC27CleanupManifestRecordName[] = "c27_cleanup_manifest";
inline constexpr size_t kMaxManifestBytes = 8192;
inline constexpr size_t kMaxManifestEntries = 16;

// Write size caps enforced when serializing the mirrored rollback record.
inline constexpr size_t kMaxLegacyRecordWriteBytes = 32 * 1024;
inline constexpr size_t kMaxSecurityKeyValueBytes = 4 * 1024;

// StorageArea source string passed to Put/Delete during reconciliation. The
// single trailing newline is required by
// blink::CachedStorageArea::UnpackSource.
inline constexpr char kReconcileSource[] = "rollback-reconcile\n";

inline constexpr base::TimeDelta kReconcileTimeout = base::Seconds(2);
inline constexpr base::TimeDelta kReconcileWithClearTimeout = base::Seconds(5);

enum class KeyCategory {
  kIgnored,
  kIdentity,
  kSecurityOrSafety,
  kDropOnReconcile,
};

// Result of fast-path rollback reconciliation handed directly to
// LegacyStorageWriter so startup avoids both redundant disk reads/writes and
// overwriting an unreadable or timed-out record.
struct ReconcileResult {
  bool ok = true;
  std::optional<std::string> verified_on_disk_digest;
  ReconcileResult();
  ReconcileResult(bool ok, std::optional<std::string> verified_on_disk_digest);
  ReconcileResult(const ReconcileResult&);
  ReconcileResult& operator=(const ReconcileResult&);
  ReconcileResult(ReconcileResult&&);
  ReconcileResult& operator=(ReconcileResult&&);
  ~ReconcileResult();
};

using ReconcileCallback = base::OnceCallback<void(ReconcileResult)>;

// Outcome recorded to Cobalt.Rollback.Reconcile.Outcome.
// These values are persisted to logs. Entries should not be renumbered and
// numeric values should never be reused.
enum class ReconcileOutcome {
  kUnchanged = 0,
  kNoRecordNoDigest = 1,
  kReconciled = 2,
  kReconciledWithClear = 3,
  kReadTooLarge = 4,
  kReadIoError = 5,
  kParseError = 6,
  kOpFailed = 7,
  kTimedOut = 8,
  kInvalidUrl = 9,
  kMaxValue = kInvalidUrl,
};

// Returns true when rollback sunset cleanup is enabled (takes precedence over
// kCobaltLegacyRollbackRecord).
bool IsLegacyRollbackSunset();

// Returns true when rollback mirroring, reconciliation, and manifest updates
// are active (kCobaltLegacyRollbackRecord enabled and sunset disabled).
bool IsLegacyRollbackActive();

// Classifies a localStorage key against the built-in namespace/suffix allowlist
// plus any Finch-configured extra namespaces and suffixes.
KeyCategory ClassifyLocalStorageKey(std::string_view key);

// Returns true if |key| belongs to kIdentity or kSecurityOrSafety.
bool IsMirroredKey(std::string_view key);

// Uppercase ASCII hex SHA-256 digest of a raw storage record payload.
std::string ComputeLegacyRecordDigest(std::string_view bytes);

// Returns <content::SHELL_DIR_USER_DATA>/kLegacyRecordDigestFileName, or empty
// if the directory cannot be resolved.
base::FilePath GetLegacyRecordDigestPath();

// Returns <content::SHELL_DIR_USER_DATA>/kC27CleanupNonceFileName, or empty if
// the directory cannot be resolved.
base::FilePath GetCleanupNoncePath();

// Returns the mirrored entries for |origin| (https, same origin) extracted from
// a parsed Cobalt 25 storage record.
std::map<std::string, std::string> ExtractLegacyCredentialEntries(
    const url::Origin& origin,
    const cobalt::storage::Storage& storage);

// Returns true when reconciling |c27_all| / |c27_mirrored| against
// |c25_mirrored| must first clear origin-scoped cookies, storage, and HTTP
// cache (identity removal, active identity switch, empty C25 mirrored state
// with non-empty C27 storage, or unparseable differing identity JSON).
bool ShouldClearOriginData(
    const std::map<std::string, std::string>& c27_all,
    const std::map<std::string, std::string>& c27_mirrored,
    const std::map<std::string, std::string>& c25_mirrored);

// Returns false only when no namespace contains a non-empty
// available-identities "data" object and no namespace contains an authenticated
// last-identity-used value. Unparseable non-empty identity strings return true
// to fail safe.
bool HasSignedInCredentials(const std::map<std::string, std::string>& entries);

// Returns "SAV1" + serialized cobalt.storage.Storage holding one
// LocalStorage{serialized_origin = origin.Serialize(), entries} and no cookies.
// Empty |entries| yields the exact 4-byte string "SAV1".
std::string SerializeLegacyStorageRecord(
    const url::Origin& origin,
    const std::map<std::string, std::string>& entries);

// Packs all kSecurityOrSafety entries first (rejecting any single value over
// kMaxSecurityKeyValueBytes or a security-only record over
// kMaxLegacyRecordWriteBytes), then adds remaining entries. Returns nullopt if
// the combined record exceeds kMaxLegacyRecordWriteBytes so identities are
// never serialized without every present security key.
std::optional<std::string> SerializeLegacyStorageRecordCapped(
    const url::Origin& origin,
    const std::map<std::string, std::string>& entries);

// Reconciles |origin|'s localStorage (and origin-scoped data when
// ShouldClearOriginData() triggers) against |c25_mirrored|, flushes
// LocalStorageControl, and runs |done| once on completion or timeout. Bails out
// with ok=false if |get_partition| returns nullptr during shutdown.
void ReconcileLocalStorageWithEntries(
    StoragePartitionGetter get_partition,
    const url::Origin& origin,
    std::map<std::string, std::string> c25_mirrored,
    ReconcileCallback done);

// Reads |record_name| and |digest_path| on GetSharedStorageTaskRunner() and
// evaluates the rollback reconciliation transition table, running |done| on the
// calling sequence with the outcome and any verified steady-state digest. Bails
// out with ok=false if |get_partition| returns nullptr during shutdown.
void ReconcileCredentialsFromLegacyRecord(StoragePartitionGetter get_partition,
                                          const url::Origin& origin,
                                          const std::string& record_name,
                                          const base::FilePath& digest_path,
                                          ReconcileCallback done);

// Same as above for the initial launch URL, its Cobalt 25 record name, and
// GetLegacyRecordDigestPath().
void ReconcileCredentialsFromLegacyRecordForInitialUrl(
    StoragePartitionGetter get_partition,
    ReconcileCallback done);

// Deletes the unnamed default Starboard storage record without creating it.
// Logs absence/failure at VLOG(1) because POSIX returns false on ENOENT.
void DeleteUnnamedFallbackRecord();

// Atomically ensures c27_cleanup_nonce.txt exists under SHELL_DIR_USER_DATA and
// upserts this app's v1 entry into c27_cleanup_manifest (skipping the write
// when unchanged). Must run on GetSharedStorageTaskRunner().
void EnsureCleanupManifestWritten(const std::string& raw_url);
void EnsureCleanupManifestWrittenForPaths(const std::string& raw_url,
                                          const base::FilePath& user_data_dir,
                                          const base::FilePath& cache_dir,
                                          const base::FilePath& sb_cache_dir);

// Idempotently deletes this app's named legacy record, unnamed fallback record,
// digest file, cleanup nonce file, and entry in c27_cleanup_manifest (deleting
// the manifest record when empty). Must run on GetSharedStorageTaskRunner().
void RunSunsetLegacyRollbackCleanup(const std::string& raw_url);

// Keeps ~/.starboard.<record_name>.storage (Cobalt 25 format) synchronized with
// the mirrored localStorage keys of |origin|. Lives on the browser UI sequence.
class LegacyStorageWriter : public blink::mojom::StorageAreaObserver {
 public:
  using BindAreaCallback = base::RepeatingCallback<void(
      mojo::PendingReceiver<blink::mojom::StorageArea>)>;

  static constexpr base::TimeDelta kWriteDelay = base::Milliseconds(500);
  static constexpr int kMaxRebindAttempts = 5;
  static constexpr int kMaxWriteRetries = 4;

  // Derives origin and record name from the initial launch URL, binds the
  // origin's StorageArea via |bind_area| (or directly from |partition| when
  // |bind_area| is null), and starts observing. Returns nullptr if
  // |reconcile_result.ok| is false or the initial URL is invalid/opaque.
  static std::unique_ptr<LegacyStorageWriter> CreateForInitialUrl(
      content::StoragePartition* partition,
      const ReconcileResult& reconcile_result = {},
      BindAreaCallback bind_area = {});

  LegacyStorageWriter(
      const url::Origin& origin,
      std::string record_name,
      base::FilePath digest_path = base::FilePath(),
      std::optional<std::string> initial_on_disk_digest = std::nullopt,
      BindAreaCallback bind_area = {});
  LegacyStorageWriter(const LegacyStorageWriter&) = delete;
  LegacyStorageWriter& operator=(const LegacyStorageWriter&) = delete;
  // Posts a final BLOCK_SHUTDOWN write if an initial snapshot completed and
  // unposted local mutations remain.
  ~LegacyStorageWriter() override;

  // Attaches disconnect handlers and requests the initial snapshot plus
  // observer binding over |area|.
  void Start(mojo::PendingRemote<blink::mojom::StorageArea> area);

  // Stops the debounce timer, immediately posts any pending/uncommitted write
  // once the initial snapshot has arrived, and runs |callback| after all queued
  // background storage operations finish.
  void Flush(base::OnceClosure callback);

  // blink::mojom::StorageAreaObserver:
  void KeyChanged(const std::vector<uint8_t>& key,
                  const std::vector<uint8_t>& new_value,
                  const std::optional<std::vector<uint8_t>>& old_value,
                  const std::string& source) override;
  void KeyChangeFailed(const std::vector<uint8_t>& key,
                       const std::string& source) override {}
  void KeyDeleted(const std::vector<uint8_t>& key,
                  const std::optional<std::vector<uint8_t>>& old_value,
                  const std::string& source) override;
  void AllDeleted(bool was_nonempty, const std::string& source) override;
  void ShouldSendOldValueOnMutations(bool value) override {}

 private:
  struct WriteRecordResult {
    bool ok = false;
    bool deleted_fallback = false;
  };
  static WriteRecordResult WriteRecordBlocking(
      const std::string& record_name,
      const base::FilePath& digest_path,
      const std::string& bytes,
      const std::string& digest,
      bool is_signed_out);

  void BindAndSnapshot();
  void AttachDisconnectHandlersAndSnapshot();
  void OnMojoDisconnect();
  bool UpdateEntry(const std::vector<uint8_t>& key,
                   const std::vector<uint8_t>* value);
  void ScheduleWrite();
  void OnWriteTimer();
  void OnSnapshot(uint64_t snapshot_gen,
                  bool is_reconnect,
                  std::vector<blink::mojom::KeyValuePtr> data);
  void WriteNow(bool allow_reply_callback);
  void OnWriteComplete(uint64_t gen,
                       std::string attempted_digest,
                       WriteRecordResult result);

  const url::Origin origin_;
  const std::string record_name_;
  const base::FilePath digest_path_;
  BindAreaCallback bind_area_;
  scoped_refptr<base::SequencedTaskRunner> io_task_runner_;
  mojo::Remote<blink::mojom::StorageArea> area_;
  mojo::Receiver<blink::mojom::StorageAreaObserver> observer_receiver_{this};
  std::map<std::string, std::string> entries_;
  std::set<std::string> undecodable_security_keys_;
  bool has_snapshot_ = false;
  bool dirty_ = false;
  uint64_t mutation_gen_ = 0;
  std::optional<std::string> last_committed_digest_;
  std::optional<std::string> in_flight_digest_;
  uint64_t next_write_gen_ = 0;
  int write_retry_count_ = 0;
  bool write_retry_pending_ = false;
  int rebind_attempts_ = 0;
  base::OneShotTimer write_timer_;
  base::OneShotTimer rebind_timer_;
  SEQUENCE_CHECKER(sequence_checker_);
  base::WeakPtrFactory<LegacyStorageWriter> weak_factory_{this};
};

}  // namespace migrate_storage_record
}  // namespace cobalt

#endif  // COBALT_SHELL_BROWSER_MIGRATE_STORAGE_RECORD_LEGACY_STORAGE_WRITER_H_
