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

// Removes orphaned Cobalt 27 profile, cache, and migration marker data when
// launching Cobalt 25 after a rollback, reclaiming persistent storage without
// leaving stale credentials behind if the device later upgrades again.

#ifndef COBALT_STORAGE_C27_STORAGE_CLEANUP_H_
#define COBALT_STORAGE_C27_STORAGE_CLEANUP_H_

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "base/callback.h"
#include "base/files/file_path.h"
#include "base/macros.h"
#include "base/optional.h"

namespace cobalt {
namespace storage {

// Default sibling directory of kSbSystemPathStorageDirectory where reference
// Linux and RDK Starboard ports store Cobalt 27 profiles when no entry is
// present in kC27CleanupManifestRecordName.
extern const char kC27FilesDirectoryName[];

// Sentinel written by Cobalt 27 after finishing legacy storage import.
extern const char kC27MigrationMarkerFileName[];

// SHA-256 digest (or "DELETED") file written by Cobalt 27 for the mirrored
// legacy storage record.
extern const char kC27LegacyRecordDigestFileName[];

// 32-character uppercase hex ownership nonce stored inside a Cobalt 27 profile
// directory and matched against kC27CleanupManifestRecordName before removal.
extern const char kC27CleanupNonceFileName[];

// Named Starboard storage record listing active Cobalt 27 profile locations.
extern const char kC27CleanupManifestRecordName[];

// Outcome of resolving and removing the app's Cobalt 27 profile directory.
enum class ProfileStatus {
  // Profile directory (or fallback symlink) existed and was fully removed.
  kDeleted,
  // Profile directory did not exist at startup.
  kNotFound,
  // No valid, safe, nonce-verified profile path was resolved; nothing touched.
  kSkippedUnknownPath,
  // Profile directory existed, but one or more removals (or depth cap) failed.
  kFailed,
  // |c27_app_key| failed IsValidAppKey().
  kInvalidAppKey,
};

// Summary returned by DeleteOrphanedC27Storage().
struct CleanupResult {
  ProfileStatus profile_status = ProfileStatus::kNotFound;
  bool cache_deleted = false;
  bool had_digest_marker = false;
  // Count of deleted files, symlinks, and directories (without stat()).
  int64_t entries_deleted = 0;
};

// Result of reading a named Starboard storage record for cleanup coordination.
enum class StorageRecordReadStatus {
  kOk,
  kNotFound,
  kEmpty,
  kTooLarge,
  kError,
};

// Injectable storage record operations for hermetic unit tests.
struct C27StorageRecordCallbacks {
  C27StorageRecordCallbacks();
  C27StorageRecordCallbacks(const C27StorageRecordCallbacks& other);
  C27StorageRecordCallbacks& operator=(const C27StorageRecordCallbacks& other);
  ~C27StorageRecordCallbacks();

  base::RepeatingCallback<StorageRecordReadStatus(
      const std::string& name, size_t max_bytes, std::string* out_data)>
      read;
  base::RepeatingCallback<bool(const std::string& name,
                               const std::string& data)>
      write;
  base::RepeatingCallback<bool(const std::string& name)> remove;
};

// Overrides Starboard storage record access for the lifetime of this object.
// Pass |callbacks| with null callbacks to restore the production Starboard
// implementation temporarily inside a nested scope.
class ScopedC27StorageRecordCallbacksForTesting {
 public:
  explicit ScopedC27StorageRecordCallbacksForTesting(
      const C27StorageRecordCallbacks& callbacks);
  ~ScopedC27StorageRecordCallbacksForTesting();

 private:
  bool had_previous_ = false;
  C27StorageRecordCallbacks previous_;

  DISALLOW_COPY_AND_ASSIGN(ScopedC27StorageRecordCallbacksForTesting);
};

// Computes Cobalt 27's starboard::GetAppKey() directory and manifest key for
// |url|. Uses Cobalt 27's default URL when |url| is empty. User info, query,
// and fragment are stripped as raw text without GURL canonicalization, encoded
// with web-safe base64 (retaining '=' padding), and truncated to the trailing
// (kSbFileMaxName - 24) characters. Returns empty when kSbFileMaxName <= 24 or
// the stripped URL is empty.
std::string GetC27AppKey(const std::string& url);

// Resolves and deletes orphaned Cobalt 27 data for |c27_app_key| using the
// shared manifest record when present, or the ".cobalt_files" sibling of
// |storage_dir| (only when its basename is ".cobalt_storage") otherwise.
// Deletes non-marker profile entries before depth-1 markers and skips marker,
// cache, legacy dev-marker, and manifest removal unless |profile_status| is
// kDeleted or kNotFound. Symbolic links are unlinked rather than followed.
// Returns kSkippedUnknownPath with zero deletions on Android, Windows/MSVC, and
// Starboard < 16 builds (earlier Starboard versions lack non-following symlink
// primitives).
CleanupResult DeleteOrphanedC27Storage(const base::FilePath& storage_dir,
                                       const base::FilePath& cache_dir,
                                       const std::string& c27_app_key);

// Queries Starboard storage/cache paths and removes orphaned Cobalt 27 profile
// data, legacy marker files, and the app's manifest entry for |raw_url|. Must
// run before SavegameThread opens a Starboard storage record so only one record
// is open at a time. When a profile without a legacy digest marker is fully
// deleted and the savegame record identified by |savegame_record_id| (or
// base::GetApplicationKey() for |raw_url| when unset) is empty, writes the
// 4-byte "SAV1" header so a later upgrade reconciles as signed out. Returns the
// validated per-app Cobalt 27 cache directory when bulk entries remain for
// deferred removal via DeleteOrphanedC27CacheDirectory(), or an empty path.
base::FilePath DeleteOrphanedC27StorageAtStartup(
    const std::string& raw_url,
    const base::Optional<std::string>& savegame_record_id = base::nullopt);

// Removes a deferred per-app Cobalt 27 cache directory returned by
// DeleteOrphanedC27StorageAtStartup() after re-verifying all ancestors of its
// parent cache root without following symbolic links. Safe to run on a
// background thread concurrently with SavegameThread.
void DeleteOrphanedC27CacheDirectory(const base::FilePath& c27_cache_dir);

namespace internal {

constexpr int kMaxDeleteDepth = 32;
constexpr size_t kMaxManifestBytes = 8192;
constexpr size_t kMaxManifestEntries = 16;

enum class RemoveAttemptResult {
  kRemoved,
  kNotFound,
  kNotEmptyDir,
  kError,
};

struct DeleteOps {
  DeleteOps();
  DeleteOps(const DeleteOps& other);
  DeleteOps& operator=(const DeleteOps& other);
  ~DeleteOps();

  base::RepeatingCallback<RemoveAttemptResult(const std::string& path)>
      remove_entry;
  base::RepeatingCallback<RemoveAttemptResult(const std::string& path)>
      remove_empty_dir;
  base::RepeatingCallback<bool(const std::string& path,
                               std::vector<std::string>* names)>
      read_dir;
};

// Iterative post-order, depth-capped directory removal used with the Starboard
// 16+ POSIX filesystem callbacks.
// When |mark_root_markers| is true, depth-1 Cobalt 27 marker entries are popped
// last and skipped whenever any non-marker operation fails.
bool DeleteTreeWithOps(const std::string& root, bool mark_root_markers,
                       const DeleteOps& ops, int64_t* entries_deleted,
                       bool* existed);

// Causes DeleteTreeWithOps() to report RemoveAttemptResult::kError when
// attempting to remove |path| for the lifetime of this object.
class ScopedDeleteFailurePathForTesting {
 public:
  explicit ScopedDeleteFailurePathForTesting(const std::string& path);
  ~ScopedDeleteFailurePathForTesting();

 private:
  std::string previous_;

  DISALLOW_COPY_AND_ASSIGN(ScopedDeleteFailurePathForTesting);
};

// Runs the full startup cleanup flow (including the empty "SAV1" header write)
// using caller-supplied directories for hermetic unit tests. When
// |deferred_cache_dir| is non-null, unlinks legacy marker files inside the
// per-app cache directory synchronously and returns that directory instead of
// deleting its remaining entries inline.
CleanupResult DeleteOrphanedC27StorageAtStartupForTesting(
    const base::FilePath& storage_dir, const base::FilePath& cache_dir,
    const base::FilePath& explicit_files_dir, const std::string& raw_url,
    const base::Optional<std::string>& savegame_record_id,
    base::FilePath* deferred_cache_dir = nullptr);

}  // namespace internal

}  // namespace storage
}  // namespace cobalt

#endif  // COBALT_STORAGE_C27_STORAGE_CLEANUP_H_
