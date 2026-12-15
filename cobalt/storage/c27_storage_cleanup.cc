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

#include "cobalt/storage/c27_storage_cleanup.h"

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

#include "starboard/configuration.h"
#if !SB_IS(EVERGREEN)
#include <cstdlib>
#endif

#include "base/base64.h"
#include "base/bind.h"
#include "base/logging.h"
#include "base/strings/string_piece.h"
#include "base/strings/string_split.h"
#include "base/synchronization/lock.h"
#include "base/timer/elapsed_timer.h"
#include "cobalt/base/get_application_key.h"
#include "cobalt/storage/storage_constants.h"
#include "starboard/common/storage.h"
#include "starboard/configuration_constants.h"
#include "starboard/storage.h"
#include "starboard/system.h"
#include "url/gurl.h"

// Skip cleanup on platforms with different storage layouts and below Starboard
// 16, where the Starboard ABI lacks non-following symlink primitives.
#if !defined(COBALT_SKIP_C27_STORAGE_CLEANUP) &&                       \
    (defined(__ANDROID__) || defined(OS_ANDROID) || defined(OS_WIN) || \
     SB_IS(COMPILER_MSVC) || SB_API_VERSION < 16)
#define COBALT_SKIP_C27_STORAGE_CLEANUP 1
#endif

#if !defined(COBALT_SKIP_C27_STORAGE_CLEANUP)
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif  // !defined(COBALT_SKIP_C27_STORAGE_CLEANUP)

namespace cobalt {
namespace storage {

const char kC27FilesDirectoryName[] = ".cobalt_files";
const char kC27MigrationMarkerFileName[] = "migration_completed.txt";
const char kC27LegacyRecordDigestFileName[] = "legacy_record_sha256.txt";
const char kC27CleanupNonceFileName[] = "c27_cleanup_nonce.txt";
const char kC27CleanupManifestRecordName[] = "c27_cleanup_manifest";

C27StorageRecordCallbacks::C27StorageRecordCallbacks() = default;
C27StorageRecordCallbacks::C27StorageRecordCallbacks(
    const C27StorageRecordCallbacks& other) = default;
C27StorageRecordCallbacks& C27StorageRecordCallbacks::operator=(
    const C27StorageRecordCallbacks& other) = default;
C27StorageRecordCallbacks::~C27StorageRecordCallbacks() = default;

namespace internal {
DeleteOps::DeleteOps() = default;
DeleteOps::DeleteOps(const DeleteOps& other) = default;
DeleteOps& DeleteOps::operator=(const DeleteOps& other) = default;
DeleteOps::~DeleteOps() = default;
}  // namespace internal

namespace {

// Matches starboard::kCobaltDefaultUrl in Cobalt 27.
const char kC27DefaultUrl[] = "https://www.youtube.com/tv";

struct CallbackOverrideState {
  base::Lock lock;
  bool active = false;
  C27StorageRecordCallbacks callbacks;
};

CallbackOverrideState* GetCallbackOverrideState() {
  static CallbackOverrideState* state = new CallbackOverrideState();
  return state;
}

struct DeleteFailureOverrideState {
  base::Lock lock;
  std::string path;
};

DeleteFailureOverrideState* GetDeleteFailureOverrideState() {
  static DeleteFailureOverrideState* state = new DeleteFailureOverrideState();
  return state;
}

std::string GetDeleteFailurePathForTesting() {
  DeleteFailureOverrideState* state = GetDeleteFailureOverrideState();
  base::AutoLock lock(state->lock);
  return state->path;
}

bool IsC27MarkerFileName(const std::string& name) {
  return name == kC27MigrationMarkerFileName ||
         name == kC27LegacyRecordDigestFileName ||
         name == kC27CleanupNonceFileName;
}

#if !defined(COBALT_SKIP_C27_STORAGE_CLEANUP)

const char kC25StorageDirectoryBasename[] = ".cobalt_storage";
const char kManifestHeader[] = "v1\n";
constexpr size_t kManifestHeaderLength = 3;
constexpr size_t kNonceLength = 32;

const char* const kOsDeniedFirstSegments[] = {
    "bin",  "boot", "dev",  "etc", "lib", "lib64",
    "proc", "run",  "sbin", "sys", "usr",
};

struct ManifestEntry {
  std::string app_key;
  std::string nonce;
  std::string profile_dir;
  std::string cache_dir;
};

enum class ManifestLookupStatus {
  kFound,
  kAbsent,
  kInvalid,
};

size_t GetMaxManifestPathBytes() {
  if (kSbFileMaxPath <= 1) {
    return 0;
  }
  return std::min<size_t>(static_cast<size_t>(kSbFileMaxPath - 1), 1024);
}

size_t GetMaxStarboardPathBytes() {
  if (kSbFileMaxPath <= 1) {
    return 0;
  }
  return static_cast<size_t>(kSbFileMaxPath - 1);
}

bool IsAsciiUpperHex(char c) {
  return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'F');
}

bool IsBase64UrlBodyChar(char c) {
  return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
         (c >= '0' && c <= '9') || c == '-' || c == '_';
}

bool IsValidAppKey(const std::string& app_key) {
  if (kSbFileMaxName <= 24) {
    return false;
  }
  const size_t max_len = static_cast<size_t>(kSbFileMaxName - 24);
  if (app_key.empty() || app_key.size() > max_len) {
    return false;
  }
  size_t padding = 0;
  while (padding < app_key.size() &&
         app_key[app_key.size() - 1 - padding] == '=') {
    ++padding;
  }
  if (padding > 2 || padding == app_key.size()) {
    return false;
  }
  const size_t body_len = app_key.size() - padding;
  for (size_t i = 0; i < body_len; ++i) {
    if (!IsBase64UrlBodyChar(app_key[i])) {
      return false;
    }
  }
  return true;
}

bool IsValidNonce(const std::string& nonce) {
  if (nonce.size() != kNonceLength) {
    return false;
  }
  for (char c : nonce) {
    if (!IsAsciiUpperHex(c)) {
      return false;
    }
  }
  return true;
}

bool ContainsForbiddenControlChars(const std::string& value) {
  return value.find('\0') != std::string::npos ||
         value.find_first_of("\r\n\t") != std::string::npos;
}

bool IsValidManifestPathField(const std::string& field, bool allow_empty) {
  if (field.empty()) {
    return allow_empty;
  }
  return field.size() <= GetMaxManifestPathBytes() &&
         !ContainsForbiddenControlChars(field);
}

bool SplitCanonicalAbsolutePosixSegments(const std::string& raw,
                                         size_t max_bytes,
                                         std::vector<std::string>* segments) {
  segments->clear();
  if (raw.empty() || raw.size() > max_bytes || raw[0] != '/' ||
      raw.size() == 1 || raw.back() == '/' ||
      ContainsForbiddenControlChars(raw) ||
      raw.find("//") != std::string::npos) {
    return false;
  }
  std::vector<std::string> parts =
      base::SplitString(base::StringPiece(raw).substr(1), "/",
                        base::KEEP_WHITESPACE, base::SPLIT_WANT_ALL);
  if (parts.empty()) {
    return false;
  }
  for (const std::string& part : parts) {
    if (part.empty() || part == "." || part == "..") {
      return false;
    }
  }
  if (base::FilePath(raw).ReferencesParent()) {
    return false;
  }
  *segments = std::move(parts);
  return true;
}

bool IsOsDeniedFirstSegment(const std::string& segment) {
  for (const char* denied : kOsDeniedFirstSegments) {
    if (segment == denied) {
      return true;
    }
  }
  return false;
}

bool IsCanonicalSafePath(const std::string& raw, const std::string& c27_app_key,
                         std::vector<std::string>* out_segments = nullptr) {
  std::vector<std::string> segments;
  if (!SplitCanonicalAbsolutePosixSegments(raw, GetMaxManifestPathBytes(),
                                           &segments)) {
    return false;
  }
  if (segments.size() < 2 || IsOsDeniedFirstSegment(segments[0])) {
    return false;
  }
  if (base::FilePath(raw).BaseName().value() != c27_app_key) {
    return false;
  }
  if (out_segments) {
    *out_segments = std::move(segments);
  }
  return true;
}

bool IsSafeSubdirectoryPath(const base::FilePath& path) {
  std::vector<std::string> segments;
  return SplitCanonicalAbsolutePosixSegments(
             path.value(), GetMaxStarboardPathBytes(), &segments) &&
         segments.size() >= 3;
}

#if !SB_IS(EVERGREEN)
bool IsSafeExplicitFilesDir(const base::FilePath& path) {
  std::vector<std::string> segments;
  return SplitCanonicalAbsolutePosixSegments(
             path.value(), GetMaxStarboardPathBytes(), &segments) &&
         !segments.empty() && !IsOsDeniedFirstSegment(segments[0]);
}
#endif  // !SB_IS(EVERGREEN)

bool OverlapsProtectedRoot(const base::FilePath& candidate,
                           const base::FilePath& storage_dir,
                           const base::FilePath& cache_dir) {
  if (!storage_dir.empty() &&
      (candidate == storage_dir || candidate.IsParent(storage_dir) ||
       storage_dir.IsParent(candidate))) {
    return true;
  }
  if (!cache_dir.empty() &&
      (candidate == cache_dir || candidate.IsParent(cache_dir) ||
       cache_dir.IsParent(candidate))) {
    return true;
  }
  return false;
}

bool ConstantTimeEquals(const char* a, const char* b, size_t len) {
  unsigned char diff = 0;
  for (size_t i = 0; i < len; ++i) {
    diff |= static_cast<unsigned char>(a[i] ^ b[i]);
  }
  return diff == 0;
}

StorageRecordReadStatus DefaultReadStorageRecord(const std::string& name,
                                                 size_t max_bytes,
                                                 std::string* out_data) {
  out_data->clear();
  starboard::StorageRecord record(name.c_str());
  if (!record.IsValid()) {
    return StorageRecordReadStatus::kNotFound;
  }
  const int64_t size = record.GetSize();
  if (size < 0) {
    return StorageRecordReadStatus::kNotFound;
  }
  if (size == 0) {
    return StorageRecordReadStatus::kEmpty;
  }
  if (static_cast<uint64_t>(size) > max_bytes) {
    return StorageRecordReadStatus::kTooLarge;
  }
  std::string buffer(static_cast<size_t>(size), '\0');
  const int64_t bytes_read = record.Read(&buffer[0], size);
  if (bytes_read != size) {
    return StorageRecordReadStatus::kError;
  }
  *out_data = std::move(buffer);
  return StorageRecordReadStatus::kOk;
}

bool DefaultWriteStorageRecord(const std::string& name,
                               const std::string& data) {
  starboard::StorageRecord record(name.c_str());
  if (!record.IsValid()) {
    return false;
  }
  return record.Write(data.data(), static_cast<int64_t>(data.size())) &&
         record.Close();
}

bool DefaultDeleteStorageRecord(const std::string& name) {
  const char* record_name = name.empty() ? nullptr : name.c_str();
  return SbStorageDeleteRecord(record_name);
}

C27StorageRecordCallbacks GetActiveStorageCallbacks() {
  CallbackOverrideState* state = GetCallbackOverrideState();
  base::AutoLock lock(state->lock);
  if (state->active) {
    return state->callbacks;
  }
  C27StorageRecordCallbacks defaults;
  defaults.read = base::BindRepeating(&DefaultReadStorageRecord);
  defaults.write = base::BindRepeating(&DefaultWriteStorageRecord);
  defaults.remove = base::BindRepeating(&DefaultDeleteStorageRecord);
  return defaults;
}

ManifestLookupStatus ReadManifestForApp(
    const C27StorageRecordCallbacks& callbacks, const std::string& c27_app_key,
    ManifestEntry* matched_entry,
    std::vector<ManifestEntry>* other_valid_entries) {
  other_valid_entries->clear();
  std::string payload;
  const StorageRecordReadStatus status = callbacks.read.Run(
      kC27CleanupManifestRecordName, internal::kMaxManifestBytes, &payload);
  switch (status) {
    case StorageRecordReadStatus::kEmpty:
      // Opening an absent Starboard storage record creates a 0-byte file via
      // O_CREAT; delete it immediately so pure-Cobalt 25 devices stay clean.
      callbacks.remove.Run(kC27CleanupManifestRecordName);
      return ManifestLookupStatus::kAbsent;
    case StorageRecordReadStatus::kTooLarge:
      LOG(WARNING) << "C27 storage cleanup: ignoring oversized cleanup "
                      "manifest record.";
      return ManifestLookupStatus::kAbsent;
    case StorageRecordReadStatus::kNotFound:
    case StorageRecordReadStatus::kError:
      return ManifestLookupStatus::kAbsent;
    case StorageRecordReadStatus::kOk:
      break;
  }

  if (payload.size() < kManifestHeaderLength ||
      payload.compare(0, kManifestHeaderLength, kManifestHeader) != 0 ||
      payload.back() != '\n' || payload.find('\0') != std::string::npos ||
      payload.find('\r') != std::string::npos) {
    LOG(WARNING) << "C27 storage cleanup: rejecting malformed cleanup "
                    "manifest header or framing.";
    return ManifestLookupStatus::kInvalid;
  }
  if (payload.size() == kManifestHeaderLength) {
    return ManifestLookupStatus::kAbsent;
  }

  const base::StringPiece body(payload.data() + kManifestHeaderLength,
                               payload.size() - kManifestHeaderLength - 1);
  const std::vector<std::string> lines = base::SplitString(
      body, "\n", base::KEEP_WHITESPACE, base::SPLIT_WANT_ALL);
  if (lines.size() > internal::kMaxManifestEntries) {
    LOG(WARNING) << "C27 storage cleanup: rejecting cleanup manifest with too "
                    "many entries.";
    return ManifestLookupStatus::kInvalid;
  }

  size_t match_count = 0;
  for (const std::string& line : lines) {
    const std::vector<std::string> fields = base::SplitString(
        line, "\t", base::KEEP_WHITESPACE, base::SPLIT_WANT_ALL);
    const bool is_target = !fields.empty() && fields[0] == c27_app_key;
    if (is_target) {
      ++match_count;
      if (match_count > 1) {
        LOG(WARNING) << "C27 storage cleanup: rejecting duplicate manifest "
                        "entry for current app.";
        return ManifestLookupStatus::kInvalid;
      }
    }
    const bool valid_line =
        fields.size() == 4 && IsValidAppKey(fields[0]) &&
        IsValidNonce(fields[1]) &&
        IsValidManifestPathField(fields[2], /*allow_empty=*/false) &&
        IsValidManifestPathField(fields[3], /*allow_empty=*/true);
    if (!valid_line) {
      if (is_target) {
        LOG(WARNING) << "C27 storage cleanup: rejecting malformed manifest "
                        "entry for current app.";
        return ManifestLookupStatus::kInvalid;
      }
      continue;
    }
    ManifestEntry entry{fields[0], fields[1], fields[2], fields[3]};
    if (is_target) {
      *matched_entry = std::move(entry);
    } else {
      other_valid_entries->push_back(std::move(entry));
    }
  }
  return match_count == 1 ? ManifestLookupStatus::kFound
                          : ManifestLookupStatus::kAbsent;
}

void PruneManifestEntry(const C27StorageRecordCallbacks& callbacks,
                        const std::vector<ManifestEntry>& remaining_entries) {
  if (remaining_entries.empty()) {
    if (!callbacks.remove.Run(kC27CleanupManifestRecordName)) {
      LOG(WARNING) << "C27 storage cleanup: failed to delete empty cleanup "
                      "manifest record.";
    }
    return;
  }
  std::string serialized(kManifestHeader);
  for (const ManifestEntry& entry : remaining_entries) {
    serialized.append(entry.app_key);
    serialized.push_back('\t');
    serialized.append(entry.nonce);
    serialized.push_back('\t');
    serialized.append(entry.profile_dir);
    serialized.push_back('\t');
    serialized.append(entry.cache_dir);
    serialized.push_back('\n');
  }
  if (!callbacks.write.Run(kC27CleanupManifestRecordName, serialized)) {
    LOG(WARNING) << "C27 storage cleanup: failed to update cleanup manifest "
                    "record.";
  }
}

int OpenNoFollow(const std::string& path, int flags) {
  int fd = -1;
  do {
    fd = open(path.c_str(), flags);
  } while (fd < 0 && errno == EINTR);
  return fd;
}

ProfileStatus VerifyDirectoryNoFollow(const std::string& path) {
  const int fd =
      OpenNoFollow(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_NONBLOCK);
  if (fd < 0) {
    return errno == ENOENT ? ProfileStatus::kNotFound
                           : ProfileStatus::kSkippedUnknownPath;
  }
  close(fd);
  return ProfileStatus::kDeleted;
}

ProfileStatus VerifyAllAncestorsNoFollow(
    const std::vector<std::string>& segments) {
  std::string prefix;
  for (const std::string& segment : segments) {
    prefix.push_back('/');
    prefix.append(segment);
    const ProfileStatus dir_status = VerifyDirectoryNoFollow(prefix);
    if (dir_status != ProfileStatus::kDeleted) {
      return dir_status;
    }
  }
  return ProfileStatus::kDeleted;
}

ProfileStatus VerifyPathAncestorsNoFollow(const base::FilePath& path) {
  std::vector<std::string> segments;
  if (!SplitCanonicalAbsolutePosixSegments(
          path.value(), GetMaxStarboardPathBytes(), &segments)) {
    return ProfileStatus::kSkippedUnknownPath;
  }
  return VerifyAllAncestorsNoFollow(segments);
}

ProfileStatus VerifyManifestAncestorsAndNonce(
    const base::FilePath& profile_path,
    const std::vector<std::string>& profile_segments,
    const std::string& expected_nonce) {
  const ProfileStatus ancestor_status =
      VerifyAllAncestorsNoFollow(profile_segments);
  if (ancestor_status != ProfileStatus::kDeleted) {
    return ancestor_status;
  }

  const base::FilePath nonce_path =
      profile_path.Append(kC27CleanupNonceFileName);
  const int fd =
      OpenNoFollow(nonce_path.value(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
  if (fd < 0) {
    return ProfileStatus::kSkippedUnknownPath;
  }
  struct stat st;
  if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) ||
      st.st_size != static_cast<off_t>(kNonceLength)) {
    close(fd);
    return ProfileStatus::kSkippedUnknownPath;
  }
  char buffer[kNonceLength + 1];
  size_t total_read = 0;
  while (total_read < sizeof(buffer)) {
    const ssize_t n =
        read(fd, buffer + total_read, sizeof(buffer) - total_read);
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      close(fd);
      return ProfileStatus::kSkippedUnknownPath;
    }
    if (n == 0) {
      break;
    }
    total_read += static_cast<size_t>(n);
  }
  close(fd);
  if (total_read != kNonceLength ||
      !ConstantTimeEquals(buffer, expected_nonce.data(), kNonceLength)) {
    return ProfileStatus::kSkippedUnknownPath;
  }
  return ProfileStatus::kDeleted;
}

bool RegularFileExistsNoFollow(const std::string& path) {
  const int fd = OpenNoFollow(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
  if (fd < 0) {
    return false;
  }
  struct stat st;
  const bool is_reg = fstat(fd, &st) == 0 && S_ISREG(st.st_mode);
  close(fd);
  return is_reg;
}

// Traversal stays path-based because Cobalt 25's Evergreen ELF loader
// (starboard/elf_loader/exported_symbols.cc) does not export openat,
// fdopendir, unlinkat, fstatat, lstat, or readlink on Starboard 16.
internal::RemoveAttemptResult RemoveEntryPosix(const std::string& path) {
  if (rmdir(path.c_str()) == 0) {
    return internal::RemoveAttemptResult::kRemoved;
  }
  const int err = errno;
  if (err == ENOENT) {
    return internal::RemoveAttemptResult::kNotFound;
  }
  if (err == ENOTDIR) {
    if (unlink(path.c_str()) == 0) {
      return internal::RemoveAttemptResult::kRemoved;
    }
    return errno == ENOENT ? internal::RemoveAttemptResult::kNotFound
                           : internal::RemoveAttemptResult::kError;
  }
  if (err == ENOTEMPTY || err == EEXIST) {
    return internal::RemoveAttemptResult::kNotEmptyDir;
  }
  return internal::RemoveAttemptResult::kError;
}

internal::RemoveAttemptResult RemoveEmptyDirPosix(const std::string& path) {
  if (rmdir(path.c_str()) == 0) {
    return internal::RemoveAttemptResult::kRemoved;
  }
  return errno == ENOENT ? internal::RemoveAttemptResult::kNotFound
                         : internal::RemoveAttemptResult::kError;
}

// Kept out of DeleteTreeWithOps() so struct dirent is released before pushing
// child frames onto the traversal stack.
bool ReadDirectoryNamesPosix(const std::string& path,
                             std::vector<std::string>* names) {
  DIR* directory = opendir(path.c_str());
  if (!directory) {
    return false;
  }
  struct dirent buffer;
  struct dirent* entry = nullptr;
  int rc = 0;
  while ((rc = readdir_r(directory, &buffer, &entry)) == 0 &&
         entry != nullptr) {
    const std::string name(entry->d_name);
    if (name != "." && name != "..") {
      names->push_back(name);
    }
  }
  closedir(directory);
  return rc == 0;
}

void RemoveEmptyParentDir(const std::string& path) { rmdir(path.c_str()); }

bool DeleteLegacyMarkerFile(const std::string& path, int64_t* entries_deleted) {
  if (unlink(path.c_str()) == 0) {
    ++(*entries_deleted);
    return true;
  }
  const int err = errno;
  if (err == ENOENT || err == ENOTDIR || err == EISDIR) {
    return true;
  }
  if (err == EPERM) {
    const int fd =
        OpenNoFollow(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_NONBLOCK);
    if (fd >= 0) {
      close(fd);
      return true;
    }
  }
  return false;
}

internal::DeleteOps MakePlatformDeleteOps() {
  internal::DeleteOps ops;
  ops.remove_entry = base::BindRepeating(&RemoveEntryPosix);
  ops.remove_empty_dir = base::BindRepeating(&RemoveEmptyDirPosix);
  ops.read_dir = base::BindRepeating(&ReadDirectoryNamesPosix);
  return ops;
}

void LogIfFailed(bool success, const base::FilePath& path) {
  if (!success) {
    LOG(WARNING) << "C27 storage cleanup: could not delete " << path.value();
  }
}

base::FilePath GetStarboardPath(SbSystemPathId id) {
  std::vector<char> path(static_cast<size_t>(kSbFileMaxPath) + 1, '\0');
  if (!SbSystemGetPath(id, path.data(), static_cast<int>(kSbFileMaxPath))) {
    return base::FilePath();
  }
  path[static_cast<size_t>(kSbFileMaxPath)] = '\0';
  return base::FilePath(path.data()).StripTrailingSeparators();
}

CleanupResult DeleteOrphanedC27StorageInternal(
    const base::FilePath& storage_dir, const base::FilePath& cache_dir,
    const base::FilePath& explicit_files_dir, const std::string& c27_app_key,
    bool* deleted_real_profile_dir = nullptr,
    base::FilePath* deferred_cache_dir = nullptr) {
  if (deleted_real_profile_dir != nullptr) {
    *deleted_real_profile_dir = false;
  }
  if (deferred_cache_dir != nullptr) {
    *deferred_cache_dir = base::FilePath();
  }
  CleanupResult result;
  if (!IsValidAppKey(c27_app_key)) {
    result.profile_status = ProfileStatus::kInvalidAppKey;
    return result;
  }

  const C27StorageRecordCallbacks callbacks = GetActiveStorageCallbacks();
  ManifestEntry manifest_entry;
  std::vector<ManifestEntry> other_manifest_entries;
  const ManifestLookupStatus manifest_status = ReadManifestForApp(
      callbacks, c27_app_key, &manifest_entry, &other_manifest_entries);
  if (manifest_status == ManifestLookupStatus::kInvalid) {
    result.profile_status = ProfileStatus::kSkippedUnknownPath;
    return result;
  }

  const bool safe_cache_dir = IsSafeSubdirectoryPath(cache_dir);
  base::FilePath c27_cache_dir;
  base::FilePath profile_path;
  bool should_delete_profile = false;
  const bool manifest_matched = manifest_status == ManifestLookupStatus::kFound;

  if (manifest_matched) {
    std::vector<std::string> profile_segments;
    if (!IsCanonicalSafePath(manifest_entry.profile_dir, c27_app_key,
                             &profile_segments)) {
      result.profile_status = ProfileStatus::kSkippedUnknownPath;
      return result;
    }
    const base::FilePath candidate_profile(manifest_entry.profile_dir);
    if (OverlapsProtectedRoot(candidate_profile, storage_dir, cache_dir)) {
      result.profile_status = ProfileStatus::kSkippedUnknownPath;
      return result;
    }

    const ProfileStatus verify_status = VerifyManifestAncestorsAndNonce(
        candidate_profile, profile_segments, manifest_entry.nonce);
    if (verify_status == ProfileStatus::kSkippedUnknownPath) {
      result.profile_status = ProfileStatus::kSkippedUnknownPath;
      return result;
    }
    if (verify_status == ProfileStatus::kNotFound) {
      result.profile_status = ProfileStatus::kNotFound;
    } else {
      profile_path = candidate_profile;
      should_delete_profile = true;
    }

    if (!manifest_entry.cache_dir.empty()) {
      if (safe_cache_dir &&
          IsCanonicalSafePath(manifest_entry.cache_dir, c27_app_key) &&
          base::FilePath(manifest_entry.cache_dir) ==
              cache_dir.Append(c27_app_key)) {
        c27_cache_dir = base::FilePath(manifest_entry.cache_dir);
      } else {
        LOG(WARNING) << "C27 storage cleanup: ignoring unconfined manifest "
                        "cache directory.";
      }
    }
  } else {
    base::FilePath files_dir;
#if !SB_IS(EVERGREEN)
    if (IsSafeExplicitFilesDir(explicit_files_dir)) {
      files_dir = explicit_files_dir;
    }
#else
    (void)explicit_files_dir;
#endif  // !SB_IS(EVERGREEN)
    if (files_dir.empty() && IsSafeSubdirectoryPath(storage_dir) &&
        storage_dir.BaseName().value() == kC25StorageDirectoryBasename) {
      files_dir = storage_dir.DirName().Append(kC27FilesDirectoryName);
    }
    if (files_dir.empty()) {
      result.profile_status = ProfileStatus::kSkippedUnknownPath;
      return result;
    }
    const base::FilePath candidate_profile = files_dir.Append(c27_app_key);
    if (OverlapsProtectedRoot(candidate_profile, storage_dir, cache_dir)) {
      result.profile_status = ProfileStatus::kSkippedUnknownPath;
      return result;
    }
    const ProfileStatus files_dir_status =
        VerifyPathAncestorsNoFollow(files_dir);
    if (files_dir_status == ProfileStatus::kSkippedUnknownPath) {
      result.profile_status = ProfileStatus::kSkippedUnknownPath;
      return result;
    }
    if (files_dir_status == ProfileStatus::kNotFound) {
      result.profile_status = ProfileStatus::kNotFound;
    } else {
      // Leave a symlink directly at files_dir/<c27_app_key> to DeleteTree() so
      // the link itself is unlinked without following its target.
      profile_path = candidate_profile;
      should_delete_profile = true;
    }
  }

  if (c27_cache_dir.empty() && safe_cache_dir) {
    c27_cache_dir = cache_dir.Append(c27_app_key);
  }

  const bool profile_is_real_dir =
      should_delete_profile &&
      (manifest_matched || VerifyDirectoryNoFollow(profile_path.value()) ==
                               ProfileStatus::kDeleted);
  const ProfileStatus cache_root_status =
      c27_cache_dir.empty() ? ProfileStatus::kNotFound
                            : VerifyPathAncestorsNoFollow(cache_dir);
  const ProfileStatus c27_cache_status =
      cache_root_status == ProfileStatus::kDeleted
          ? VerifyDirectoryNoFollow(c27_cache_dir.value())
          : ProfileStatus::kNotFound;
  const bool c27_cache_is_real_dir =
      c27_cache_status == ProfileStatus::kDeleted;
#if !SB_IS(EVERGREEN)
  const bool cache_parent_is_real_dir =
      safe_cache_dir && VerifyPathAncestorsNoFollow(cache_dir.DirName()) ==
                            ProfileStatus::kDeleted;
#endif  // !SB_IS(EVERGREEN)

  // Probe for the legacy record digest marker before deleting profile or cache
  // contents so the caller can distinguish pre-Option-B Cobalt 27 profiles,
  // skipping symlinked profile or cache roots instead of traversing them.
  if (profile_is_real_dir &&
      RegularFileExistsNoFollow(
          profile_path.Append(kC27LegacyRecordDigestFileName).value())) {
    result.had_digest_marker = true;
  } else if (c27_cache_is_real_dir &&
             RegularFileExistsNoFollow(
                 c27_cache_dir.Append(kC27LegacyRecordDigestFileName)
                     .value())) {
    result.had_digest_marker = true;
  }
#if !SB_IS(EVERGREEN)
  else if (cache_parent_is_real_dir &&
           RegularFileExistsNoFollow(cache_dir.DirName()
                                         .Append(kC27LegacyRecordDigestFileName)
                                         .value())) {
    result.had_digest_marker = true;
  }
#endif  // !SB_IS(EVERGREEN)

  const internal::DeleteOps ops = MakePlatformDeleteOps();
  if (should_delete_profile) {
    bool profile_existed = false;
    const bool profile_ok = internal::DeleteTreeWithOps(
        profile_path.value(), /*mark_root_markers=*/true, ops,
        &result.entries_deleted, &profile_existed);
    LogIfFailed(profile_ok, profile_path);
    if (!profile_ok) {
      result.profile_status = ProfileStatus::kFailed;
    } else if (profile_existed) {
      result.profile_status = ProfileStatus::kDeleted;
      if (deleted_real_profile_dir != nullptr) {
        *deleted_real_profile_dir = profile_is_real_dir;
      }
      // Best-effort removal of the now-empty parent directory; fails cleanly
      // when sibling profiles remain.
      RemoveEmptyParentDir(profile_path.DirName().value());
    } else {
      result.profile_status = ProfileStatus::kNotFound;
    }
  }

  if (result.profile_status != ProfileStatus::kDeleted &&
      result.profile_status != ProfileStatus::kNotFound) {
    return result;
  }

  if (!c27_cache_dir.empty()) {
    if (cache_root_status == ProfileStatus::kDeleted) {
      if (deferred_cache_dir != nullptr && c27_cache_is_real_dir) {
        // Unlink legacy marker files synchronously before returning so a kill
        // during background bulk cache deletion cannot strand them on disk.
        for (const char* name :
             {kC27MigrationMarkerFileName, kC27LegacyRecordDigestFileName}) {
          const base::FilePath marker = c27_cache_dir.Append(name);
          LogIfFailed(
              DeleteLegacyMarkerFile(marker.value(), &result.entries_deleted),
              marker);
        }
        const internal::RemoveAttemptResult rmdir_result =
            RemoveEmptyDirPosix(c27_cache_dir.value());
        if (rmdir_result == internal::RemoveAttemptResult::kRemoved) {
          ++result.entries_deleted;
          result.cache_deleted = true;
        } else if (rmdir_result == internal::RemoveAttemptResult::kError) {
          *deferred_cache_dir = c27_cache_dir;
        }
      } else if (deferred_cache_dir == nullptr ||
                 c27_cache_status != ProfileStatus::kNotFound) {
        int64_t cache_entries_deleted = 0;
        bool cache_existed = false;
        const bool cache_ok = internal::DeleteTreeWithOps(
            c27_cache_dir.value(), /*mark_root_markers=*/false, ops,
            &cache_entries_deleted, &cache_existed);
        LogIfFailed(cache_ok, c27_cache_dir);
        result.entries_deleted += cache_entries_deleted;
        result.cache_deleted = cache_ok && cache_entries_deleted > 0;
      }
    } else if (cache_root_status == ProfileStatus::kSkippedUnknownPath) {
      LOG(WARNING) << "C27 storage cleanup: skipping cache cleanup because "
                      "cache directory is unsafe or a symbolic link.";
    }
  }

#if !SB_IS(EVERGREEN)
  if (cache_parent_is_real_dir) {
    for (const char* name :
         {kC27MigrationMarkerFileName, kC27LegacyRecordDigestFileName}) {
      const base::FilePath marker = cache_dir.DirName().Append(name);
      LogIfFailed(
          DeleteLegacyMarkerFile(marker.value(), &result.entries_deleted),
          marker);
    }
  }
#endif  // !SB_IS(EVERGREEN)

  if (manifest_matched) {
    PruneManifestEntry(callbacks, other_manifest_entries);
  }
  return result;
}

CleanupResult RunStartupCleanup(
    const base::FilePath& storage_dir, const base::FilePath& cache_dir,
    const base::FilePath& explicit_files_dir, const std::string& raw_url,
    const base::Optional<std::string>& savegame_record_id,
    base::FilePath* deferred_cache_dir = nullptr) {
  base::ElapsedTimer timer;
  bool deleted_real_profile_dir = false;
  const CleanupResult result = DeleteOrphanedC27StorageInternal(
      storage_dir, cache_dir, explicit_files_dir, GetC27AppKey(raw_url),
      &deleted_real_profile_dir, deferred_cache_dir);

  if (result.profile_status == ProfileStatus::kDeleted &&
      deleted_real_profile_dir && !result.had_digest_marker) {
    base::Optional<std::string> resolved_id = savegame_record_id;
    if (!resolved_id) {
      resolved_id = base::GetApplicationKey(
          GURL(raw_url.empty() ? kC27DefaultUrl : raw_url));
    }
    if (resolved_id && !resolved_id->empty()) {
      const C27StorageRecordCallbacks callbacks = GetActiveStorageCallbacks();
      std::string probe;
      if (callbacks.read.Run(*resolved_id, 1, &probe) ==
          StorageRecordReadStatus::kEmpty) {
        LOG(WARNING) << "C27 storage cleanup: removed a profile without a "
                        "legacy digest marker; recording an empty savegame "
                        "header.";
        if (!callbacks.write.Run(
                *resolved_id,
                std::string(kStorageHeader, kStorageHeaderSize))) {
          LOG(WARNING) << "C27 storage cleanup: failed to write empty savegame "
                          "header.";
          callbacks.remove.Run(*resolved_id);
        }
      }
    }
  }

  if (result.profile_status == ProfileStatus::kInvalidAppKey) {
    LOG(WARNING) << "C27 storage cleanup: skipped, unusable app key.";
  } else if (result.entries_deleted > 0) {
    LOG(INFO) << "C27 storage cleanup: deleted " << result.entries_deleted
              << " entries in " << timer.Elapsed().InMilliseconds() << " ms.";
  }
  return result;
}

#endif  // !defined(COBALT_SKIP_C27_STORAGE_CLEANUP)

}  // namespace

ScopedC27StorageRecordCallbacksForTesting::
    ScopedC27StorageRecordCallbacksForTesting(
        const C27StorageRecordCallbacks& callbacks) {
  CallbackOverrideState* state = GetCallbackOverrideState();
  base::AutoLock lock(state->lock);
  had_previous_ = state->active;
  previous_ = state->callbacks;
  if (callbacks.read.is_null() && callbacks.write.is_null() &&
      callbacks.remove.is_null()) {
    state->active = false;
    state->callbacks = C27StorageRecordCallbacks();
  } else {
    state->active = true;
    state->callbacks = callbacks;
  }
}

ScopedC27StorageRecordCallbacksForTesting::
    ~ScopedC27StorageRecordCallbacksForTesting() {
  CallbackOverrideState* state = GetCallbackOverrideState();
  base::AutoLock lock(state->lock);
  state->active = had_previous_;
  state->callbacks = previous_;
}

namespace internal {

ScopedDeleteFailurePathForTesting::ScopedDeleteFailurePathForTesting(
    const std::string& path) {
  DeleteFailureOverrideState* state = GetDeleteFailureOverrideState();
  base::AutoLock lock(state->lock);
  previous_ = state->path;
  state->path = path;
}

ScopedDeleteFailurePathForTesting::~ScopedDeleteFailurePathForTesting() {
  DeleteFailureOverrideState* state = GetDeleteFailureOverrideState();
  base::AutoLock lock(state->lock);
  state->path = previous_;
}

bool DeleteTreeWithOps(const std::string& root, bool mark_root_markers,
                       const DeleteOps& ops, int64_t* entries_deleted,
                       bool* existed) {
  struct Frame {
    std::string path;
    int depth = 0;
    bool visited = false;
    bool is_marker = false;
  };

  const std::string fail_path = GetDeleteFailurePathForTesting();
  *existed = false;
  bool all_ok = true;
  std::vector<Frame> stack;
  stack.push_back(Frame{root, 0, false, false});

  while (!stack.empty()) {
    Frame frame = std::move(stack.back());
    stack.pop_back();

    // Preserve depth-1 Cobalt 27 marker files if any sibling removal or depth
    // check failed so Cobalt 27 keeps reconciling and future retries retain the
    // cleanup nonce.
    if (frame.is_marker && !all_ok) {
      continue;
    }

    const bool inject_failure = !fail_path.empty() && frame.path == fail_path;
    if (frame.visited) {
      const RemoveAttemptResult remove_result =
          inject_failure ? RemoveAttemptResult::kError
                         : ops.remove_empty_dir.Run(frame.path);
      if (remove_result == RemoveAttemptResult::kRemoved) {
        ++(*entries_deleted);
      } else if (remove_result != RemoveAttemptResult::kNotFound) {
        all_ok = false;
      }
      continue;
    }

    const RemoveAttemptResult remove_result =
        inject_failure ? RemoveAttemptResult::kError
                       : ops.remove_entry.Run(frame.path);
    if (remove_result == RemoveAttemptResult::kRemoved) {
      *existed = true;
      ++(*entries_deleted);
      continue;
    }
    if (remove_result == RemoveAttemptResult::kNotFound) {
      continue;
    }
    *existed = true;
    if (remove_result != RemoveAttemptResult::kNotEmptyDir) {
      all_ok = false;
      continue;
    }
    if (frame.depth >= kMaxDeleteDepth) {
      all_ok = false;
      continue;
    }

    std::vector<std::string> names;
    if (!ops.read_dir.Run(frame.path, &names)) {
      all_ok = false;
      continue;
    }

    stack.push_back(Frame{frame.path, frame.depth, true, frame.is_marker});

    const bool defer_markers = mark_root_markers && frame.depth == 0;
    std::vector<std::string> marker_names;
    std::vector<std::string> regular_names;
    for (std::string& name : names) {
      if (defer_markers && IsC27MarkerFileName(name)) {
        marker_names.push_back(std::move(name));
      } else {
        regular_names.push_back(std::move(name));
      }
    }
    for (const std::string& name : marker_names) {
      stack.push_back(Frame{frame.path + kSbFileSepString + name,
                            frame.depth + 1, false, true});
    }
    for (const std::string& name : regular_names) {
      stack.push_back(Frame{frame.path + kSbFileSepString + name,
                            frame.depth + 1, false, false});
    }
  }
  return all_ok;
}

CleanupResult DeleteOrphanedC27StorageAtStartupForTesting(
    const base::FilePath& storage_dir, const base::FilePath& cache_dir,
    const base::FilePath& explicit_files_dir, const std::string& raw_url,
    const base::Optional<std::string>& savegame_record_id,
    base::FilePath* deferred_cache_dir) {
  if (deferred_cache_dir != nullptr) {
    *deferred_cache_dir = base::FilePath();
  }
#if defined(COBALT_SKIP_C27_STORAGE_CLEANUP)
  CleanupResult result;
  result.profile_status = ProfileStatus::kSkippedUnknownPath;
  return result;
#else
  return RunStartupCleanup(storage_dir, cache_dir, explicit_files_dir, raw_url,
                           savegame_record_id, deferred_cache_dir);
#endif
}

}  // namespace internal

std::string GetC27AppKey(const std::string& url) {
  if (kSbFileMaxName <= 24) {
    return std::string();
  }
  std::string key = url.empty() ? kC27DefaultUrl : url;

  // Strip user info between "://" and the first '@'.
  const size_t scheme_end = key.find("://");
  const size_t at = key.find('@');
  if (scheme_end != std::string::npos && at != std::string::npos &&
      scheme_end < at) {
    key.erase(scheme_end + 3, at - (scheme_end + 2));
  }
  const size_t query = key.find('?');
  if (query != std::string::npos) {
    key.erase(query);
  }
  const size_t fragment = key.find('#');
  if (fragment != std::string::npos) {
    key.erase(fragment);
  }
  if (key.empty()) {
    return std::string();
  }

  std::string encoded;
  base::Base64Encode(key, &encoded);
  std::replace(encoded.begin(), encoded.end(), '+', '-');
  std::replace(encoded.begin(), encoded.end(), '/', '_');

  const size_t max_size = static_cast<size_t>(kSbFileMaxName - 24);
  if (encoded.size() > max_size) {
    encoded = encoded.substr(encoded.size() - max_size);
  }
  return encoded;
}

CleanupResult DeleteOrphanedC27Storage(const base::FilePath& storage_dir,
                                       const base::FilePath& cache_dir,
                                       const std::string& c27_app_key) {
#if defined(COBALT_SKIP_C27_STORAGE_CLEANUP)
  CleanupResult result;
  result.profile_status = ProfileStatus::kSkippedUnknownPath;
  return result;
#else
  return DeleteOrphanedC27StorageInternal(storage_dir, cache_dir,
                                          base::FilePath(), c27_app_key);
#endif
}

base::FilePath DeleteOrphanedC27StorageAtStartup(
    const std::string& raw_url,
    const base::Optional<std::string>& savegame_record_id) {
#if defined(COBALT_SKIP_C27_STORAGE_CLEANUP)
  return base::FilePath();
#else
  base::FilePath explicit_files_dir;
#if !SB_IS(EVERGREEN)
  const char* env_files_dir = std::getenv("COBALT_FILES_DIR");
  if (env_files_dir != nullptr) {
    const base::FilePath candidate =
        base::FilePath(env_files_dir).StripTrailingSeparators();
    if (IsSafeExplicitFilesDir(candidate)) {
      explicit_files_dir = candidate;
    }
  }
#endif  // !SB_IS(EVERGREEN)
  base::FilePath deferred_cache_dir;
  RunStartupCleanup(GetStarboardPath(kSbSystemPathStorageDirectory),
                    GetStarboardPath(kSbSystemPathCacheDirectory),
                    explicit_files_dir, raw_url, savegame_record_id,
                    &deferred_cache_dir);
  return deferred_cache_dir;
#endif  // defined(COBALT_SKIP_C27_STORAGE_CLEANUP)
}

void DeleteOrphanedC27CacheDirectory(const base::FilePath& c27_cache_dir) {
#if defined(COBALT_SKIP_C27_STORAGE_CLEANUP)
  (void)c27_cache_dir;
  return;
#else
  if (c27_cache_dir.empty()) {
    return;
  }
  const base::FilePath cache_dir = c27_cache_dir.DirName();
  const std::string app_key = c27_cache_dir.BaseName().value();
  if (!IsSafeSubdirectoryPath(cache_dir) || !IsValidAppKey(app_key) ||
      cache_dir.Append(app_key) != c27_cache_dir) {
    LOG(WARNING) << "C27 storage cleanup: skipping unsafe deferred cache path.";
    return;
  }
  const ProfileStatus cache_root_status =
      VerifyPathAncestorsNoFollow(cache_dir);
  if (cache_root_status != ProfileStatus::kDeleted) {
    if (cache_root_status == ProfileStatus::kSkippedUnknownPath) {
      LOG(WARNING) << "C27 storage cleanup: skipping deferred cache cleanup "
                      "because cache directory is unsafe or a symbolic link.";
    }
    return;
  }
  base::ElapsedTimer timer;
  int64_t entries_deleted = 0;
  bool existed = false;
  const bool ok = internal::DeleteTreeWithOps(
      c27_cache_dir.value(), /*mark_root_markers=*/false,
      MakePlatformDeleteOps(), &entries_deleted, &existed);
  LogIfFailed(ok, c27_cache_dir);
  if (entries_deleted > 0) {
    LOG(INFO) << "C27 storage cleanup: deleted " << entries_deleted
              << " deferred cache entries in "
              << timer.Elapsed().InMilliseconds() << " ms.";
  }
#endif  // defined(COBALT_SKIP_C27_STORAGE_CLEANUP)
}

}  // namespace storage
}  // namespace cobalt
