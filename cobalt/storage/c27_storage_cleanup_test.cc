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

#include <stdlib.h>

#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "base/bind.h"
#include "base/command_line.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "base/macros.h"
#include "base/synchronization/lock.h"
#include "cobalt/base/get_application_key.h"
#include "cobalt/storage/savegame_fake.h"
#include "cobalt/storage/storage_manager.h"
#include "starboard/configuration.h"
#include "starboard/configuration_constants.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "url/gurl.h"

#if !defined(COBALT_SKIP_C27_STORAGE_CLEANUP) &&                       \
    (defined(__ANDROID__) || defined(OS_ANDROID) || defined(OS_WIN) || \
     SB_IS(COMPILER_MSVC) || SB_API_VERSION < 16)
#define COBALT_SKIP_C27_STORAGE_CLEANUP 1
#endif

#if !defined(COBALT_SKIP_C27_STORAGE_CLEANUP) && !SB_IS(EVERGREEN) && \
    !SB_IS(COMPILER_MSVC)
#include <unistd.h>
#endif

namespace cobalt {
namespace storage {

namespace {

// GetC27AppKey() values for https://www.youtube.com/tv and a sibling app.
const char kAppKey[] = "aHR0cHM6Ly93d3cueW91dHViZS5jb20vdHY=";
const char kInitialUrlSwitch[] = "url";
const char kDisableCleanupSwitch[] = "disable_c27_storage_cleanup";
#if !defined(COBALT_SKIP_C27_STORAGE_CLEANUP)
const char kOtherAppKey[] = "aHR0cHM6Ly9tdXNpYy55b3V0dWJlLmNvbS8=";
const char kNonce[] = "0123456789ABCDEF0123456789ABCDEF";
const char kOtherNonce[] = "FEDCBA9876543210FEDCBA9876543210";

std::string MakeManifestLine(const std::string& app_key,
                             const std::string& nonce,
                             const std::string& profile_dir,
                             const std::string& cache_dir = std::string()) {
  return app_key + "\t" + nonce + "\t" + profile_dir + "\t" + cache_dir + "\n";
}
#endif  // !defined(COBALT_SKIP_C27_STORAGE_CLEANUP)

// In-memory Starboard storage record fake modeling O_CREAT zero-byte reads when
// a named record does not yet exist.
class FakeStorageRecords {
 public:
  C27StorageRecordCallbacks Callbacks() {
    C27StorageRecordCallbacks cb;
    cb.read =
        base::BindRepeating(&FakeStorageRecords::Read, base::Unretained(this));
    cb.write =
        base::BindRepeating(&FakeStorageRecords::Write, base::Unretained(this));
    cb.remove = base::BindRepeating(&FakeStorageRecords::Remove,
                                    base::Unretained(this));
    return cb;
  }

  StorageRecordReadStatus Read(const std::string& name, size_t max_bytes,
                               std::string* out_data) {
    base::AutoLock lock(lock_);
    read_calls.push_back(name);
    if (on_read) {
      on_read.Run(name);
    }
    auto it = records.find(name);
    if (it == records.end()) {
      records[name] = std::string();
      return StorageRecordReadStatus::kEmpty;
    }
    if (it->second.empty()) {
      return StorageRecordReadStatus::kEmpty;
    }
    if (it->second.size() > max_bytes) {
      return StorageRecordReadStatus::kTooLarge;
    }
    *out_data = it->second;
    return StorageRecordReadStatus::kOk;
  }

  bool Write(const std::string& name, const std::string& data) {
    base::AutoLock lock(lock_);
    write_calls.push_back(name);
    if (fail_write) {
      return false;
    }
    records[name] = data;
    return true;
  }

  bool Remove(const std::string& name) {
    base::AutoLock lock(lock_);
    remove_calls.push_back(name);
    return records.erase(name) > 0;
  }

  bool Has(const std::string& name) {
    base::AutoLock lock(lock_);
    return records.find(name) != records.end();
  }

  std::string Get(const std::string& name) {
    base::AutoLock lock(lock_);
    auto it = records.find(name);
    return it == records.end() ? std::string() : it->second;
  }

  void Set(const std::string& name, const std::string& value) {
    base::AutoLock lock(lock_);
    records[name] = value;
  }

  base::Lock lock_;
  std::map<std::string, std::string> records;
  std::vector<std::string> read_calls;
  std::vector<std::string> write_calls;
  std::vector<std::string> remove_calls;
  bool fail_write = false;
  base::RepeatingCallback<void(const std::string&)> on_read;
};

#if !defined(COBALT_SKIP_C27_STORAGE_CLEANUP) && !SB_IS(EVERGREEN) && \
    !SB_IS(COMPILER_MSVC)
class ScopedCurrentDir {
 public:
  explicit ScopedCurrentDir(const base::FilePath& target_dir) {
    char buffer[4096];
    if (getcwd(buffer, sizeof(buffer)) != nullptr) {
      previous_dir_ = buffer;
      ok_ = chdir(target_dir.value().c_str()) == 0;
    }
  }

  ~ScopedCurrentDir() {
    if (ok_ && !previous_dir_.empty()) {
      const int rc = chdir(previous_dir_.c_str());
      EXPECT_EQ(0, rc);
    }
  }

  bool ok() const { return ok_; }

 private:
  std::string previous_dir_;
  bool ok_ = false;

  DISALLOW_COPY_AND_ASSIGN(ScopedCurrentDir);
};

class ScopedEnvVar {
 public:
  ScopedEnvVar(const char* name, const std::string& value) : name_(name) {
    const char* prev = getenv(name_);
    if (prev != nullptr) {
      had_previous_ = true;
      previous_ = prev;
    }
    ok_ = setenv(name_, value.c_str(), 1) == 0;
  }

  ~ScopedEnvVar() {
    if (had_previous_) {
      EXPECT_EQ(0, setenv(name_, previous_.c_str(), 1));
    } else {
      EXPECT_EQ(0, unsetenv(name_));
    }
  }

  bool ok() const { return ok_; }

 private:
  const char* name_;
  bool had_previous_ = false;
  std::string previous_;
  bool ok_ = false;

  DISALLOW_COPY_AND_ASSIGN(ScopedEnvVar);
};
#endif  // !defined(COBALT_SKIP_C27_STORAGE_CLEANUP) && !SB_IS(EVERGREEN) &&
        // !SB_IS(COMPILER_MSVC)

// Verifies rollback cleanup journeys after downgrading from Cobalt 27 to
// Cobalt 25 using isolated temporary directories and in-memory Starboard
// storage records (so tests stay hermetic on Evergreen and do not touch $HOME).
class C27StorageCleanupTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(home_.CreateUniqueTempDir());
    // Reference layout: $HOME/.cobalt_storage, $HOME/.cache/cobalt, and the
    // sibling fallback directory $HOME/.cobalt_files.
    storage_dir_ = home_.GetPath().Append(".cobalt_storage");
    cache_dir_ = home_.GetPath().Append(".cache").Append("cobalt");
    files_dir_ = home_.GetPath().Append(kC27FilesDirectoryName);
    ASSERT_TRUE(base::CreateDirectory(storage_dir_));
    ASSERT_TRUE(base::CreateDirectory(cache_dir_));
    scoped_storage_.reset(new ScopedC27StorageRecordCallbacksForTesting(
        fake_storage_.Callbacks()));
  }

  void WriteFile(const base::FilePath& path, const std::string& content) {
    ASSERT_TRUE(base::CreateDirectory(path.DirName()));
    ASSERT_EQ(static_cast<int>(content.size()),
              base::WriteFile(path, content.data(),
                              static_cast<int>(content.size())));
  }

  CleanupResult Cleanup(const std::string& app_key = kAppKey) {
    return DeleteOrphanedC27Storage(storage_dir_, cache_dir_, app_key);
  }

  base::ScopedTempDir home_;
  base::FilePath storage_dir_;
  base::FilePath cache_dir_;
  base::FilePath files_dir_;
  FakeStorageRecords fake_storage_;
  std::unique_ptr<ScopedC27StorageRecordCallbacksForTesting> scoped_storage_;
};

#if !defined(COBALT_SKIP_C27_STORAGE_CLEANUP)
// Shared recording state for StorageManager startup ordering verification
// because Savegame::Factory is a stateless function pointer.
struct LifecycleOrderLog {
  base::Lock lock;
  std::vector<std::string> events;
};

LifecycleOrderLog* g_lifecycle_log = nullptr;

std::unique_ptr<Savegame> RecordingFakeSavegameFactory(
    const Savegame::Options& options) {
  if (g_lifecycle_log != nullptr) {
    base::AutoLock lock(g_lifecycle_log->lock);
    g_lifecycle_log->events.push_back("savegame_create");
  }
  return SavegameFake::Create(options);
}
#endif  // !defined(COBALT_SKIP_C27_STORAGE_CLEANUP)

// Verifies that GetC27AppKey() matches Cobalt 27's raw URL key encoding across
// default URLs, credentials, queries, fragments, and web-safe base64.
TEST(C27AppKeyTest, MatchesCobalt27) {
  EXPECT_EQ(kAppKey, GetC27AppKey(""));
  EXPECT_EQ(kAppKey, GetC27AppKey("https://www.youtube.com/tv"));
  EXPECT_EQ("aHR0cHM6Ly8xMjcuMC4wLjE6ODQ2MS90di8=",
            GetC27AppKey("https://127.0.0.1:8461/tv/?mode=check&tag=a"));
  EXPECT_EQ("aHR0cDovL2ZvbzoyMS9iYXI7cGFy",
            GetC27AppKey("http://user:pass@foo:21/bar;par?b#c"));
  EXPECT_EQ("aHR0cDpmb28uY29t", GetC27AppKey("http:foo.com"));
  EXPECT_EQ("ZmlsZTovLy9mb28uaHRtbA==",
            GetC27AppKey("file:///foo.html?q=y#ref"));
  EXPECT_EQ("aHR0cHM6Ly9leGFtcGxlLmNvbQ==",
            GetC27AppKey("https://example.com"));
  EXPECT_EQ("aHR0cDovL2Evfn5-", GetC27AppKey("http://a/~~~"));
  EXPECT_EQ("-_A=", GetC27AppKey("\xFB\xF0"));
}

// Verifies that long URL keys keep only the trailing kSbFileMaxName - 24
// bytes, matching Cobalt 27's directory naming truncation.
TEST(C27AppKeyTest, KeepsOnlyTheEndOfLongKeys) {
  const std::string key =
      GetC27AppKey("https://www.youtube.com/tv/some/much/longer/path");
  EXPECT_EQ(static_cast<size_t>(kSbFileMaxName) - 24, key.size());
  if (kSbFileMaxName == 64) {
    EXPECT_EQ("ZS5jb20vdHYvc29tZS9tdWNoL2xvbmdlci9wYXRo", key);
  }
}

#if !defined(COBALT_SKIP_C27_STORAGE_CLEANUP)
// Verifies that a normal Cobalt 25 boot with no orphaned Cobalt 27 files is a
// no-op and preserves Cobalt 25 settings and storage directories.
TEST_F(C27StorageCleanupTest, NothingToDelete) {
  WriteFile(cache_dir_.Append("settings.json"), "{}");
  const CleanupResult result = Cleanup();
  EXPECT_EQ(ProfileStatus::kNotFound, result.profile_status);
  EXPECT_FALSE(result.cache_deleted);
  EXPECT_EQ(0, result.entries_deleted);
  EXPECT_TRUE(base::PathExists(cache_dir_.Append("settings.json")));
  EXPECT_TRUE(base::DirectoryExists(storage_dir_));
  EXPECT_FALSE(base::PathExists(files_dir_));
}

// Verifies that rollback deletes the app's Cobalt 27 profile tree, removes
// .cobalt_files once empty, and makes a second boot a no-op.
TEST_F(C27StorageCleanupTest, DeletesProfileAndEmptyFilesDirectory) {
  const base::FilePath profile = files_dir_.Append(kAppKey);
  WriteFile(profile.Append("Cookies"), std::string(100, 'c'));
  WriteFile(profile.Append("Local Storage").Append("leveldb").Append("1.log"),
            std::string(50, 'l'));
  ASSERT_TRUE(base::CreateDirectory(profile.Append("blob_storage")));

  const CleanupResult first = Cleanup();
  EXPECT_EQ(ProfileStatus::kDeleted, first.profile_status);
  EXPECT_EQ(6, first.entries_deleted);
  EXPECT_FALSE(base::PathExists(profile));
  EXPECT_FALSE(base::PathExists(files_dir_));
  EXPECT_TRUE(base::DirectoryExists(storage_dir_));

  const CleanupResult second = Cleanup();
  EXPECT_EQ(ProfileStatus::kNotFound, second.profile_status);
  EXPECT_EQ(0, second.entries_deleted);
}

// Verifies that rollback deletes an orphaned profile directory whose key was
// truncated from a long startup URL.
TEST_F(C27StorageCleanupTest, DeletesProfileOfLongUrl) {
  const std::string key =
      GetC27AppKey("https://www.youtube.com/tv/some/much/longer/path");
  WriteFile(files_dir_.Append(key).Append("Cookies"), "long");
  const CleanupResult result = Cleanup(key);
  EXPECT_EQ(ProfileStatus::kDeleted, result.profile_status);
  EXPECT_EQ(2, result.entries_deleted);
  EXPECT_FALSE(base::PathExists(files_dir_));
}

// Verifies that cleaning one app on rollback leaves sibling apps' Cobalt 27
// profile directories intact.
TEST_F(C27StorageCleanupTest, KeepsProfilesOfOtherApps) {
  WriteFile(files_dir_.Append(kAppKey).Append("Cookies"), "mine");
  const base::FilePath other =
      files_dir_.Append(kOtherAppKey).Append("Cookies");
  WriteFile(other, "theirs");

  const CleanupResult result = Cleanup();
  EXPECT_EQ(ProfileStatus::kDeleted, result.profile_status);
  EXPECT_EQ(2, result.entries_deleted);
  EXPECT_FALSE(base::PathExists(files_dir_.Append(kAppKey)));
  EXPECT_TRUE(base::PathExists(other));
}

// Verifies that rollback removes the per-app Cobalt 27 cache directory and
// markers while preserving Cobalt 25's own cache files and splash screen.
TEST_F(C27StorageCleanupTest, DeletesDeviceCacheDirectoryWithMarker) {
  const base::FilePath c27_cache = cache_dir_.Append(kAppKey);
  WriteFile(c27_cache.Append(kC27MigrationMarkerFileName), "0-0-0");
  WriteFile(c27_cache.Append(kC27LegacyRecordDigestFileName), "abcd");
  WriteFile(c27_cache.Append("Cache").Append("Cache_Data").Append("f_1"),
            std::string(1000, 'x'));
  WriteFile(cache_dir_.Append("settings.json"), "{}");
  WriteFile(cache_dir_.Append("compiled_js").Append("1"), "js");
  const base::FilePath splash =
      cache_dir_.Append("splash_screen").Append(kAppKey).Append("splash");
  WriteFile(splash, "html");

  const CleanupResult result = Cleanup();
  EXPECT_EQ(ProfileStatus::kNotFound, result.profile_status);
  EXPECT_TRUE(result.cache_deleted);
  EXPECT_EQ(6, result.entries_deleted);
  EXPECT_FALSE(base::PathExists(c27_cache));
  EXPECT_TRUE(base::PathExists(cache_dir_.Append("settings.json")));
  EXPECT_TRUE(base::PathExists(cache_dir_.Append("compiled_js").Append("1")));
  EXPECT_TRUE(base::PathExists(splash));
}

#if !SB_IS(EVERGREEN)
// Verifies that non-Evergreen desktop builds unlink only Cobalt 27 marker files
// in the shared parent cache directory without touching sibling directories.
TEST_F(C27StorageCleanupTest, DeletesLinuxDevBuildMarkerFilesOnly) {
  const base::FilePath xdg_cache = cache_dir_.DirName();
  WriteFile(xdg_cache.Append(kC27MigrationMarkerFileName), "0-0-0");
  WriteFile(xdg_cache.Append(kC27LegacyRecordDigestFileName), "abcd");
  WriteFile(xdg_cache.Append("Cache").Append("Cache_Data").Append("f_1"), "x");
  WriteFile(xdg_cache.Append("other_program").Append("data"), "keep");

  const CleanupResult result = Cleanup();
  EXPECT_EQ(ProfileStatus::kNotFound, result.profile_status);
  EXPECT_EQ(2, result.entries_deleted);
  EXPECT_FALSE(base::PathExists(xdg_cache.Append(kC27MigrationMarkerFileName)));
  EXPECT_FALSE(
      base::PathExists(xdg_cache.Append(kC27LegacyRecordDigestFileName)));
  EXPECT_TRUE(base::PathExists(xdg_cache.Append("Cache")));
  EXPECT_TRUE(base::PathExists(xdg_cache.Append("other_program")));
}

// Verifies that a directory sharing the migration marker name in the shared
// parent cache directory is left untouched.
TEST_F(C27StorageCleanupTest, KeepsDirectoryNamedLikeTheMarker) {
  const base::FilePath data =
      cache_dir_.DirName().Append(kC27MigrationMarkerFileName).Append("data");
  WriteFile(data, "keep");
  const CleanupResult result = Cleanup();
  EXPECT_EQ(ProfileStatus::kNotFound, result.profile_status);
  EXPECT_EQ(0, result.entries_deleted);
  EXPECT_TRUE(base::PathExists(data));
}
#endif  // !SB_IS(EVERGREEN)

// Verifies that malformed, traversal, or overlong app keys fail closed
// without touching any profiles or host files.
TEST_F(C27StorageCleanupTest, RejectsInvalidAppKeys) {
  WriteFile(files_dir_.Append(kAppKey).Append("Cookies"), "mine");
  WriteFile(home_.GetPath().Append("precious"), "keep");
  const std::string overlong(static_cast<size_t>(kSbFileMaxName - 24) + 1, 'a');
  for (const std::string& bad_key :
       {std::string(), std::string("."), std::string(".."),
        std::string("../precious"), std::string("a/b"), std::string("abc=def"),
        std::string("abc==="), std::string("="), std::string("=="), overlong}) {
    const CleanupResult result = Cleanup(bad_key);
    EXPECT_EQ(ProfileStatus::kInvalidAppKey, result.profile_status)
        << "key: " << bad_key;
    EXPECT_EQ(0, result.entries_deleted) << "key: " << bad_key;
  }
  EXPECT_TRUE(base::PathExists(files_dir_.Append(kAppKey).Append("Cookies")));
  EXPECT_TRUE(base::PathExists(home_.GetPath().Append("precious")));
  EXPECT_TRUE(base::DirectoryExists(storage_dir_));
  EXPECT_TRUE(base::DirectoryExists(cache_dir_));
}

// Verifies that missing Starboard storage or cache paths skip their respective
// cleanup phases and preserve cache markers when the profile path is unknown.
TEST_F(C27StorageCleanupTest, EmptyDirectoriesAreSkipped) {
  WriteFile(files_dir_.Append(kAppKey).Append("Cookies"), "mine");
  WriteFile(cache_dir_.Append(kAppKey).Append("f"), "cache");

  const CleanupResult both_empty =
      DeleteOrphanedC27Storage(base::FilePath(), base::FilePath(), kAppKey);
  EXPECT_EQ(ProfileStatus::kSkippedUnknownPath, both_empty.profile_status);
  EXPECT_FALSE(both_empty.cache_deleted);
  EXPECT_EQ(0, both_empty.entries_deleted);

  // Without a manifest or kSbSystemPathStorageDirectory, keep cache intact so
  // markers are not cleared while an unknown profile directory may survive.
  const CleanupResult no_storage =
      DeleteOrphanedC27Storage(base::FilePath(), cache_dir_, kAppKey);
  EXPECT_EQ(ProfileStatus::kSkippedUnknownPath, no_storage.profile_status);
  EXPECT_FALSE(no_storage.cache_deleted);
  EXPECT_EQ(0, no_storage.entries_deleted);
  EXPECT_TRUE(base::PathExists(cache_dir_.Append(kAppKey).Append("f")));
  EXPECT_TRUE(base::PathExists(files_dir_.Append(kAppKey)));

  // Without kSbSystemPathCacheDirectory, only the profile is cleaned.
  const CleanupResult no_cache =
      DeleteOrphanedC27Storage(storage_dir_, base::FilePath(), kAppKey);
  EXPECT_EQ(ProfileStatus::kDeleted, no_cache.profile_status);
  EXPECT_FALSE(no_cache.cache_deleted);
  EXPECT_EQ(2, no_cache.entries_deleted);
  EXPECT_FALSE(base::PathExists(files_dir_));
}

#if !SB_IS(EVERGREEN) && !SB_IS(COMPILER_MSVC)
// Verifies that relative Starboard storage and cache paths are rejected so
// cleanup cannot delete files relative to the current working directory.
TEST_F(C27StorageCleanupTest, RelativeDirectoriesAreSkipped) {
  WriteFile(files_dir_.Append(kAppKey).Append("Cookies"), "mine");
  WriteFile(cache_dir_.Append(kAppKey).Append("f"), "cache");
  WriteFile(cache_dir_.DirName().Append(kC27MigrationMarkerFileName), "0-0-0");

  ScopedCurrentDir scoped_cwd(home_.GetPath());
  ASSERT_TRUE(scoped_cwd.ok());
  const CleanupResult result = DeleteOrphanedC27Storage(
      base::FilePath(".cobalt_storage"),
      base::FilePath(".cache").Append("cobalt"), kAppKey);

  EXPECT_EQ(ProfileStatus::kSkippedUnknownPath, result.profile_status);
  EXPECT_EQ(0, result.entries_deleted);
  EXPECT_TRUE(base::PathExists(files_dir_.Append(kAppKey).Append("Cookies")));
  EXPECT_TRUE(base::PathExists(cache_dir_.Append(kAppKey).Append("f")));
  EXPECT_TRUE(base::PathExists(
      cache_dir_.DirName().Append(kC27MigrationMarkerFileName)));
}

// Verifies that a symlinked profile entry is unlinked directly without
// traversing or deleting its external target directory.
TEST_F(C27StorageCleanupTest, RemovesLinkedProfileWithoutFollowingIt) {
  const base::FilePath target = home_.GetPath().Append("elsewhere");
  WriteFile(target.Append("data"), "keep");
  ASSERT_TRUE(base::CreateDirectory(files_dir_));
  ASSERT_EQ(0, symlink(target.value().c_str(),
                       files_dir_.Append(kAppKey).value().c_str()));

  const CleanupResult result = Cleanup();
  EXPECT_EQ(ProfileStatus::kDeleted, result.profile_status);
  EXPECT_EQ(1, result.entries_deleted);
  EXPECT_FALSE(base::PathExists(files_dir_));
  EXPECT_TRUE(base::PathExists(target.Append("data")));
}

// Verifies that symlinks nested inside a Cobalt 27 profile are unlinked
// without following or deleting external target files or directories.
TEST_F(C27StorageCleanupTest, DoesNotFollowLinksInsideTheProfile) {
  const base::FilePath target_dir = home_.GetPath().Append("elsewhere");
  const base::FilePath target_file = home_.GetPath().Append("precious");
  WriteFile(target_dir.Append("sub").Append("data"), "keep");
  WriteFile(target_file, "keep too");
  const base::FilePath profile = files_dir_.Append(kAppKey);
  const base::FilePath nested = profile.Append("Local Storage");
  WriteFile(nested.Append("1.log"), "log");
  ASSERT_EQ(0, symlink(target_dir.value().c_str(),
                       nested.Append("dir_link").value().c_str()));
  ASSERT_EQ(0, symlink(target_file.value().c_str(),
                       profile.Append("file_link").value().c_str()));
  ASSERT_EQ(0, symlink("/nonexistent/target",
                       profile.Append("dangling_link").value().c_str()));

  const CleanupResult result = Cleanup();
  EXPECT_EQ(ProfileStatus::kDeleted, result.profile_status);
  EXPECT_EQ(6, result.entries_deleted);
  EXPECT_FALSE(base::PathExists(files_dir_));
  EXPECT_TRUE(base::PathExists(target_dir.Append("sub").Append("data")));
  EXPECT_TRUE(base::PathExists(target_file));
}
#endif  // !SB_IS(EVERGREEN) && !SB_IS(COMPILER_MSVC)

// Verifies that an unavailable storage directory skips cache marker deletion
// so an uncleaned profile cannot lose its migration markers.
TEST_F(C27StorageCleanupTest, EmptyStorageDirPreservesCacheMarkers) {
  const base::FilePath profile = files_dir_.Append(kAppKey);
  const base::FilePath c27_cache = cache_dir_.Append(kAppKey);
  const base::FilePath dev_cache = cache_dir_.DirName();
  WriteFile(profile.Append("Cookies"), "c27-profile");
  WriteFile(c27_cache.Append(kC27MigrationMarkerFileName), "0-0-0");
  WriteFile(c27_cache.Append(kC27LegacyRecordDigestFileName), "abcd");
  WriteFile(dev_cache.Append(kC27MigrationMarkerFileName), "0-0-0");
  WriteFile(dev_cache.Append(kC27LegacyRecordDigestFileName), "abcd");

  const CleanupResult result =
      DeleteOrphanedC27Storage(base::FilePath(), cache_dir_, kAppKey);
  EXPECT_EQ(ProfileStatus::kSkippedUnknownPath, result.profile_status);
  EXPECT_FALSE(result.cache_deleted);
  EXPECT_EQ(0, result.entries_deleted);

  EXPECT_TRUE(base::PathExists(profile.Append("Cookies")));
  EXPECT_TRUE(base::PathExists(c27_cache.Append(kC27MigrationMarkerFileName)));
  EXPECT_TRUE(
      base::PathExists(c27_cache.Append(kC27LegacyRecordDigestFileName)));
  EXPECT_TRUE(base::PathExists(dev_cache.Append(kC27MigrationMarkerFileName)));
  EXPECT_TRUE(
      base::PathExists(dev_cache.Append(kC27LegacyRecordDigestFileName)));
}

// Verifies that iterative post-order deletion removes a nested Cobalt 27
// profile tree and reports the deleted entry count.
TEST_F(C27StorageCleanupTest, DeletesNestedProfileAndReportsNonZeroBytes) {
  const base::FilePath profile = files_dir_.Append(kAppKey);
  WriteFile(profile.Append("Local Storage").Append("leveldb").Append("1.ldb"),
            std::string(256, 'l'));
  WriteFile(profile.Append("Cookies"), std::string(128, 'c'));
  WriteFile(profile.Append(kC27MigrationMarkerFileName), std::string(16, 'm'));

  const CleanupResult result = Cleanup();
  EXPECT_EQ(ProfileStatus::kDeleted, result.profile_status);
  EXPECT_EQ(6, result.entries_deleted);
  EXPECT_FALSE(base::PathExists(profile));
  EXPECT_FALSE(base::PathExists(files_dir_));
}

// Verifies that a partial profile deletion failure preserves per-app and
// shared cache migration markers so re-upgrade does not drop them prematurely.
TEST_F(C27StorageCleanupTest,
       PartialProfileDeleteFailurePreservesCacheMarkers) {
  const base::FilePath profile = files_dir_.Append(kAppKey);
  const base::FilePath leveldb = profile.Append("Local Storage").Append("db");
  const base::FilePath log_file = leveldb.Append("1.log");
  const base::FilePath c27_cache = cache_dir_.Append(kAppKey);
  const base::FilePath dev_cache = cache_dir_.DirName();
  WriteFile(log_file, "stale-user-a");
  WriteFile(c27_cache.Append(kC27MigrationMarkerFileName), "0-0-0");
  WriteFile(c27_cache.Append(kC27LegacyRecordDigestFileName), "abcd");
  WriteFile(dev_cache.Append(kC27MigrationMarkerFileName), "0-0-0");
  WriteFile(dev_cache.Append(kC27LegacyRecordDigestFileName), "abcd");

  CleanupResult result;
  {
    internal::ScopedDeleteFailurePathForTesting fail_delete(log_file.value());
    result = Cleanup();
  }

  EXPECT_EQ(ProfileStatus::kFailed, result.profile_status);
  EXPECT_FALSE(result.cache_deleted);
  EXPECT_TRUE(base::PathExists(log_file));
  EXPECT_TRUE(base::PathExists(c27_cache.Append(kC27MigrationMarkerFileName)));
  EXPECT_TRUE(
      base::PathExists(c27_cache.Append(kC27LegacyRecordDigestFileName)));
  EXPECT_TRUE(base::PathExists(dev_cache.Append(kC27MigrationMarkerFileName)));
  EXPECT_TRUE(
      base::PathExists(dev_cache.Append(kC27LegacyRecordDigestFileName)));
}

// Verifies that a partial profile deletion failure retains depth-1 profile
// markers and the manifest entry until all sibling data is removed.
TEST_F(C27StorageCleanupTest,
       PartialProfileDeleteFailurePreservesProfileMarkers) {
  const base::FilePath profile =
      home_.GetPath().Append("custom_c27").Append(kAppKey);
  const base::FilePath locked_dir = profile.Append("locked");
  const base::FilePath log_file = locked_dir.Append("1.log");
  WriteFile(log_file, "stale-user-a");
  WriteFile(profile.Append(kC27MigrationMarkerFileName), "0-0-0");
  WriteFile(profile.Append(kC27LegacyRecordDigestFileName),
            std::string(64, 'A'));
  WriteFile(profile.Append(kC27CleanupNonceFileName), kNonce);
  const std::string manifest =
      std::string("v1\n") + MakeManifestLine(kAppKey, kNonce, profile.value());
  fake_storage_.Set(kC27CleanupManifestRecordName, manifest);

  CleanupResult result;
  {
    internal::ScopedDeleteFailurePathForTesting fail_delete(log_file.value());
    result = Cleanup();
  }

  EXPECT_EQ(ProfileStatus::kFailed, result.profile_status);
  EXPECT_FALSE(result.cache_deleted);
  EXPECT_TRUE(base::PathExists(profile.Append(kC27MigrationMarkerFileName)));
  EXPECT_TRUE(base::PathExists(profile.Append(kC27LegacyRecordDigestFileName)));
  EXPECT_TRUE(base::PathExists(profile.Append(kC27CleanupNonceFileName)));
  EXPECT_EQ(manifest, fake_storage_.Get(kC27CleanupManifestRecordName));
}

// Verifies that runaway directory nesting past the depth cap fails closed
// without clearing cache migration markers.
TEST_F(C27StorageCleanupTest, DepthCapStopsRunawayNesting) {
  base::FilePath deep = files_dir_.Append(kAppKey);
  for (int i = 0; i < 35; ++i) {
    deep = deep.Append("d");
  }
  WriteFile(deep.Append("leaf"), "x");
  const base::FilePath dev_cache = cache_dir_.DirName();
  WriteFile(dev_cache.Append(kC27MigrationMarkerFileName), "0-0-0");

  const CleanupResult result = Cleanup();
  EXPECT_EQ(ProfileStatus::kFailed, result.profile_status);
  EXPECT_FALSE(result.cache_deleted);
  EXPECT_TRUE(base::PathExists(deep.Append("leaf")));
  EXPECT_TRUE(base::PathExists(dev_cache.Append(kC27MigrationMarkerFileName)));
}

// Verifies that root, top-level, and parent-referencing Starboard paths are
// rejected before stepping up to parent directories.
TEST_F(C27StorageCleanupTest, RejectsParentReferencingAndTopLevelPaths) {
  const base::FilePath profile_cookie =
      files_dir_.Append(kAppKey).Append("Cookies");
  const base::FilePath dev_marker =
      cache_dir_.DirName().Append(kC27MigrationMarkerFileName);
  WriteFile(profile_cookie, "mine");
  WriteFile(dev_marker, "0-0-0");
  ASSERT_TRUE(base::CreateDirectory(home_.GetPath().Append("a")));

  const CleanupResult root_result = DeleteOrphanedC27Storage(
      base::FilePath("/"), base::FilePath("/"), kAppKey);
  EXPECT_EQ(ProfileStatus::kSkippedUnknownPath, root_result.profile_status);
  EXPECT_EQ(0, root_result.entries_deleted);

  const CleanupResult top_level_result = DeleteOrphanedC27Storage(
      base::FilePath("/storage"), base::FilePath("/cache"), kAppKey);
  EXPECT_EQ(ProfileStatus::kSkippedUnknownPath,
            top_level_result.profile_status);
  EXPECT_EQ(0, top_level_result.entries_deleted);

  const base::FilePath parent_ref_storage =
      home_.GetPath().Append("a").Append("..").Append(".cobalt_storage");
  const base::FilePath parent_ref_cache =
      home_.GetPath().Append("a").Append("..").Append(".cache").Append(
          "cobalt");
  const CleanupResult parent_ref_result =
      DeleteOrphanedC27Storage(parent_ref_storage, parent_ref_cache, kAppKey);
  EXPECT_EQ(ProfileStatus::kSkippedUnknownPath,
            parent_ref_result.profile_status);
  EXPECT_EQ(0, parent_ref_result.entries_deleted);
  EXPECT_TRUE(base::PathExists(profile_cookie));
  EXPECT_TRUE(base::PathExists(dev_marker));
}

// Verifies that a malformed --url stripping to an empty app key skips cleanup
// instead of touching sibling profiles under .cobalt_files.
TEST_F(C27StorageCleanupTest, SkipsCleanupWhenUrlStripsToEmptyAppKey) {
  WriteFile(files_dir_.Append(kAppKey).Append("Cookies"), "mine");
  const std::string empty_key = GetC27AppKey("?only_query=1#frag");
  EXPECT_TRUE(empty_key.empty());
  const CleanupResult result = Cleanup(empty_key);
  EXPECT_EQ(ProfileStatus::kInvalidAppKey, result.profile_status);
  EXPECT_EQ(0, result.entries_deleted);
  EXPECT_TRUE(base::PathExists(files_dir_.Append(kAppKey).Append("Cookies")));
}

#if !SB_IS(EVERGREEN) && !SB_IS(COMPILER_MSVC)
// Verifies that cleaning a digestless Cobalt 27 profile against a real storage
// record writes the 4-byte SAV1 header and removes empty manifest records.
TEST_F(C27StorageCleanupTest, WritesEmptySav1WhenCleaningPreOptionBProfile) {
  // Exercise the production Starboard StorageRecord path against temp HOME.
  ScopedC27StorageRecordCallbacksForTesting use_real_storage(
      (C27StorageRecordCallbacks()));
  ScopedEnvVar scoped_home("HOME", home_.GetPath().value());
  ASSERT_TRUE(scoped_home.ok());

  const base::FilePath profile = files_dir_.Append(kAppKey);
  WriteFile(profile.Append("Cookies"), "pre-option-b-c27");

  DeleteOrphanedC27StorageAtStartup("https://www.youtube.com/tv");

  EXPECT_FALSE(base::PathExists(profile));
  const base::FilePath record_path =
      home_.GetPath().Append(std::string(".starboard.") + kAppKey + ".storage");
  std::string bytes;
  ASSERT_TRUE(base::ReadFileToString(record_path, &bytes));
  EXPECT_EQ("SAV1", bytes);
  const base::FilePath manifest_path = home_.GetPath().Append(
      std::string(".starboard.") + kC27CleanupManifestRecordName + ".storage");
  EXPECT_FALSE(base::PathExists(manifest_path));
}

// Verifies that unlinking a symlink counts only the removed link entry and
// leaves external symlink targets untouched.
TEST_F(C27StorageCleanupTest, DoesNotCountExternalSymlinkTargetBytes) {
  const base::FilePath target_file = home_.GetPath().Append("precious");
  WriteFile(target_file, std::string(1000, 'p'));
  const base::FilePath profile = files_dir_.Append(kAppKey);
  WriteFile(profile.Append("real.log"), "log");
  ASSERT_EQ(0, symlink(target_file.value().c_str(),
                       profile.Append("file_link").value().c_str()));

  const CleanupResult result = Cleanup();
  EXPECT_EQ(ProfileStatus::kDeleted, result.profile_status);
  EXPECT_EQ(3, result.entries_deleted);
  EXPECT_FALSE(base::PathExists(files_dir_));
  EXPECT_TRUE(base::PathExists(target_file));
}

// Verifies that manifest validation rejects symlinked nonce files and
// symlinked ancestor directories above the profile path.
TEST_F(C27StorageCleanupTest, ManifestRejectsSymlinkedNonceAndAncestors) {
  const base::FilePath nonce_target = home_.GetPath().Append("real_nonce.txt");
  WriteFile(nonce_target, kNonce);

  // Symlinked nonce file inside profile_dir.
  const base::FilePath profile =
      home_.GetPath().Append("custom_c27").Append(kAppKey);
  WriteFile(profile.Append("Cookies"), "keep");
  ASSERT_EQ(0,
            symlink(nonce_target.value().c_str(),
                    profile.Append(kC27CleanupNonceFileName).value().c_str()));
  fake_storage_.Set(
      kC27CleanupManifestRecordName,
      std::string("v1\n") + MakeManifestLine(kAppKey, kNonce, profile.value()));
  CleanupResult result = Cleanup();
  EXPECT_EQ(ProfileStatus::kSkippedUnknownPath, result.profile_status);
  EXPECT_TRUE(base::PathExists(profile.Append("Cookies")));

  // Symlinked ancestor directory between matched root and profile_dir.
  const base::FilePath real_parent = home_.GetPath().Append("real_parent");
  const base::FilePath real_profile = real_parent.Append(kAppKey);
  WriteFile(real_profile.Append("Cookies"), "keep");
  WriteFile(real_profile.Append(kC27CleanupNonceFileName), kNonce);
  const base::FilePath linked_parent = home_.GetPath().Append("linked_parent");
  ASSERT_EQ(
      0, symlink(real_parent.value().c_str(), linked_parent.value().c_str()));
  fake_storage_.Set(
      kC27CleanupManifestRecordName,
      std::string("v1\n") +
          MakeManifestLine(kAppKey, kNonce,
                           linked_parent.Append(kAppKey).value()));
  result = Cleanup();
  EXPECT_EQ(ProfileStatus::kSkippedUnknownPath, result.profile_status);
  EXPECT_TRUE(base::PathExists(real_profile.Append("Cookies")));

  // Unlink test symlinks so ScopedTempDir removes the temp tree cleanly on
  // Starboard's file enumerator.
  EXPECT_EQ(0,
            unlink(profile.Append(kC27CleanupNonceFileName).value().c_str()));
  EXPECT_EQ(0, unlink(linked_parent.value().c_str()));
}

// Verifies that fallback cleanup skips deletion when .cobalt_files itself is a
// symlink so external targets cannot be deleted.
TEST_F(C27StorageCleanupTest, FallbackRejectsSymlinkedFilesDirectory) {
  const base::FilePath real_files = home_.GetPath().Append("real_files");
  WriteFile(real_files.Append(kAppKey).Append("Cookies"), "keep");
  WriteFile(cache_dir_.Append(kAppKey).Append("f"), "keep-cache");
  ASSERT_EQ(0, symlink(real_files.value().c_str(), files_dir_.value().c_str()));

  const CleanupResult result = Cleanup();
  EXPECT_EQ(ProfileStatus::kSkippedUnknownPath, result.profile_status);
  EXPECT_FALSE(result.cache_deleted);
  EXPECT_TRUE(base::PathExists(real_files.Append(kAppKey).Append("Cookies")));
  EXPECT_TRUE(base::PathExists(cache_dir_.Append(kAppKey).Append("f")));
  EXPECT_EQ(0, unlink(files_dir_.value().c_str()));
}
#endif  // !SB_IS(EVERGREEN) && !SB_IS(COMPILER_MSVC)

// Verifies that a valid manifest entry deletes a custom-layout Cobalt 27
// profile and per-app cache directory and removes the manifest once empty.
TEST_F(C27StorageCleanupTest,
       ManifestDeletesAnchoredCustomProfileAndRemovesEmptyManifest) {
  const base::FilePath custom_root = home_.GetPath().Append("custom_c27");
  const base::FilePath profile = custom_root.Append(kAppKey);
  const base::FilePath c27_cache = cache_dir_.Append(kAppKey);
  WriteFile(profile.Append("Cookies"), "data");
  WriteFile(profile.Append(kC27CleanupNonceFileName), kNonce);
  WriteFile(c27_cache.Append("entry"), "cache");
  fake_storage_.Set(
      kC27CleanupManifestRecordName,
      std::string("v1\n") + MakeManifestLine(kAppKey, kNonce, profile.value(),
                                             c27_cache.value()));

  const CleanupResult result = Cleanup();
  EXPECT_EQ(ProfileStatus::kDeleted, result.profile_status);
  EXPECT_TRUE(result.cache_deleted);
  EXPECT_EQ(5, result.entries_deleted);
  EXPECT_FALSE(base::PathExists(custom_root));
  EXPECT_FALSE(base::PathExists(c27_cache));
  EXPECT_FALSE(fake_storage_.Has(kC27CleanupManifestRecordName));
}

// Verifies that an Evergreen-Lite rollback without
// kSbSystemPathStorageDirectory still deletes its Cobalt 27 profile using the
// manifest record and nonce.
TEST_F(C27StorageCleanupTest, ManifestDeletesUnanchoredEvergreenLiteProfile) {
  const base::FilePath custom_root = home_.GetPath().Append("lite_files");
  const base::FilePath profile = custom_root.Append(kAppKey);
  WriteFile(profile.Append("Cookies"), "data");
  WriteFile(profile.Append(kC27CleanupNonceFileName), kNonce);
  fake_storage_.Set(
      kC27CleanupManifestRecordName,
      std::string("v1\n") + MakeManifestLine(kAppKey, kNonce, profile.value()));

  const CleanupResult result =
      DeleteOrphanedC27Storage(base::FilePath(), cache_dir_, kAppKey);
  EXPECT_EQ(ProfileStatus::kDeleted, result.profile_status);
  EXPECT_EQ(3, result.entries_deleted);
  EXPECT_FALSE(base::PathExists(custom_root));
  EXPECT_FALSE(fake_storage_.Has(kC27CleanupManifestRecordName));
}

// Verifies that a manifest cache_dir outside kSbSystemPathCacheDirectory/<key>
// is ignored while the verified profile is still deleted.
TEST_F(C27StorageCleanupTest, ManifestIgnoresUnconfinedCacheDir) {
  const base::FilePath profile =
      home_.GetPath().Append("custom_c27").Append(kAppKey);
  const base::FilePath outside_cache =
      home_.GetPath().Append("other_cache").Append(kAppKey);
  WriteFile(profile.Append("Cookies"), "data");
  WriteFile(profile.Append(kC27CleanupNonceFileName), kNonce);
  WriteFile(outside_cache.Append("keep"), "stay");
  fake_storage_.Set(
      kC27CleanupManifestRecordName,
      std::string("v1\n") + MakeManifestLine(kAppKey, kNonce, profile.value(),
                                             outside_cache.value()));

  const CleanupResult result = Cleanup();
  EXPECT_EQ(ProfileStatus::kDeleted, result.profile_status);
  EXPECT_FALSE(result.cache_deleted);
  EXPECT_TRUE(base::PathExists(outside_cache.Append("keep")));
}

// Verifies that an empty zero-byte manifest record created on open is deleted
// immediately so it does not linger on persistent storage.
TEST_F(C27StorageCleanupTest, EmptyZeroByteManifestIsDeletedImmediately) {
  const CleanupResult result = Cleanup();
  EXPECT_EQ(ProfileStatus::kNotFound, result.profile_status);
  ASSERT_FALSE(fake_storage_.remove_calls.empty());
  EXPECT_EQ(kC27CleanupManifestRecordName, fake_storage_.remove_calls.back());
  EXPECT_FALSE(fake_storage_.Has(kC27CleanupManifestRecordName));
}

// Verifies that malformed manifest versions, framing, duplicate keys, and
// invalid nonces fail closed without deleting profile files.
TEST_F(C27StorageCleanupTest, ManifestRejectsMalformedPayloads) {
  const base::FilePath profile =
      home_.GetPath().Append("custom_c27").Append(kAppKey);
  WriteFile(profile.Append("Cookies"), "keep");
  WriteFile(profile.Append(kC27CleanupNonceFileName), kNonce);
  const std::string valid_line =
      MakeManifestLine(kAppKey, kNonce, profile.value());

  std::string embedded_nul = "v1\n" + valid_line;
  embedded_nul[4] = '\0';

  std::string too_many_lines = "v1\n" + valid_line;
  for (size_t i = 0; i < internal::kMaxManifestEntries; ++i) {
    too_many_lines +=
        MakeManifestLine(kOtherAppKey, kOtherNonce,
                         home_.GetPath().Append(kOtherAppKey).value());
  }

  const std::vector<std::string> bad_payloads = {
      "v2\n" + valid_line,
      "v1\n" + valid_line.substr(0, valid_line.size() - 1),
      embedded_nul,
      "v1\r\n" + valid_line,
      too_many_lines,
      std::string("v1\n") + kAppKey + "\t" + kNonce + "\t" + profile.value() +
          "\n",
      std::string("v1\n") + kAppKey + "\t" + kNonce + "\t" + profile.value() +
          "\t\textra\n",
      "v1\n" + valid_line + valid_line,
      std::string("v1\n") + MakeManifestLine(kAppKey,
                                             "0123456789abcdef0123456789abcdef",
                                             profile.value()),
  };
  for (const std::string& payload : bad_payloads) {
    fake_storage_.Set(kC27CleanupManifestRecordName, payload);
    const CleanupResult result = Cleanup();
    EXPECT_EQ(ProfileStatus::kSkippedUnknownPath, result.profile_status);
    EXPECT_EQ(0, result.entries_deleted);
  }
  EXPECT_TRUE(base::PathExists(profile.Append("Cookies")));
}

// Verifies that an oversized manifest record is ignored without modifying or
// deleting either the manifest or the profile directory.
TEST_F(C27StorageCleanupTest, OversizedManifestIsIgnoredWithoutDeletion) {
  const base::FilePath profile =
      home_.GetPath().Append("custom_c27").Append(kAppKey);
  WriteFile(profile.Append("Cookies"), "keep");
  WriteFile(profile.Append(kC27CleanupNonceFileName), kNonce);
  std::string oversized =
      "v1\n" + MakeManifestLine(kAppKey, kNonce, profile.value());
  oversized.resize(internal::kMaxManifestBytes + 1, 'x');
  fake_storage_.Set(kC27CleanupManifestRecordName, oversized);

  const CleanupResult result = Cleanup();
  EXPECT_EQ(ProfileStatus::kNotFound, result.profile_status);
  EXPECT_TRUE(base::PathExists(profile.Append("Cookies")));
  EXPECT_EQ(oversized, fake_storage_.Get(kC27CleanupManifestRecordName));
}

// Verifies that manifest entries clean profiles on separate mounts and on
// devices whose storage directory is too shallow for parent probing.
TEST_F(C27StorageCleanupTest,
       ManifestDeletesExternalMountAndShortStorageDirProfiles) {
  base::ScopedTempDir external_mount;
  ASSERT_TRUE(external_mount.CreateUniqueTempDir());
  const base::FilePath external_profile =
      external_mount.GetPath().Append(".cobalt_files").Append(kAppKey);
  WriteFile(external_profile.Append("Cookies"), "external");
  WriteFile(external_profile.Append(kC27CleanupNonceFileName), kNonce);
  fake_storage_.Set(
      kC27CleanupManifestRecordName,
      std::string("v1\n") +
          MakeManifestLine(kAppKey, kNonce, external_profile.value()));

  const CleanupResult external_result = Cleanup();
  EXPECT_EQ(ProfileStatus::kDeleted, external_result.profile_status);
  EXPECT_EQ(3, external_result.entries_deleted);
  EXPECT_FALSE(base::PathExists(external_profile));
  EXPECT_FALSE(fake_storage_.Has(kC27CleanupManifestRecordName));
  EXPECT_TRUE(base::DirectoryExists(storage_dir_));

  const base::FilePath short_storage_profile =
      external_mount.GetPath().Append("c27_files").Append(kAppKey);
  WriteFile(short_storage_profile.Append("Cookies"), "short-storage");
  WriteFile(short_storage_profile.Append(kC27CleanupNonceFileName), kNonce);
  fake_storage_.Set(
      kC27CleanupManifestRecordName,
      std::string("v1\n") +
          MakeManifestLine(kAppKey, kNonce, short_storage_profile.value()));

  const CleanupResult short_result = DeleteOrphanedC27Storage(
      base::FilePath("/data/.cobalt_storage"), cache_dir_, kAppKey);
  EXPECT_EQ(ProfileStatus::kDeleted, short_result.profile_status);
  EXPECT_EQ(3, short_result.entries_deleted);
  EXPECT_FALSE(base::PathExists(short_storage_profile));
  EXPECT_FALSE(fake_storage_.Has(kC27CleanupManifestRecordName));
}

// Verifies that manifest validation rejects non-canonical, system-root,
// sibling-key, and storage-overlapping profile paths.
TEST_F(C27StorageCleanupTest, ManifestRejectsUnsafePaths) {
  const base::FilePath sibling_profile =
      home_.GetPath().Append("custom_c27").Append(kOtherAppKey);
  WriteFile(sibling_profile.Append("Cookies"), "keep");
  WriteFile(sibling_profile.Append(kC27CleanupNonceFileName), kNonce);

  const std::string base_dir = home_.GetPath().Append("custom_c27").value();
  const std::vector<std::string> bad_paths = {
      std::string("relative/") + kAppKey,
      base_dir + "/../custom_c27/" + kAppKey,
      base_dir + "//" + kAppKey,
      base_dir + "/" + kAppKey + "/",
      std::string("/") + kAppKey,
      std::string("/etc/") + kAppKey,
      sibling_profile.value(),
  };
  for (const std::string& bad_path : bad_paths) {
    fake_storage_.Set(
        kC27CleanupManifestRecordName,
        std::string("v1\n") + MakeManifestLine(kAppKey, kNonce, bad_path));
    const CleanupResult result = Cleanup();
    EXPECT_EQ(ProfileStatus::kSkippedUnknownPath, result.profile_status)
        << "path: " << bad_path;
  }

  // Reject profile_dir equal to or an ancestor of storage_dir or cache_dir.
  const base::FilePath overlap_root = home_.GetPath().Append(kAppKey);
  WriteFile(overlap_root.Append(kC27CleanupNonceFileName), kNonce);
  fake_storage_.Set(
      kC27CleanupManifestRecordName,
      std::string("v1\n") +
          MakeManifestLine(kAppKey, kNonce, overlap_root.value()));
  EXPECT_EQ(ProfileStatus::kSkippedUnknownPath,
            DeleteOrphanedC27Storage(overlap_root, cache_dir_, kAppKey)
                .profile_status);
  EXPECT_EQ(
      ProfileStatus::kSkippedUnknownPath,
      DeleteOrphanedC27Storage(overlap_root.Append("sub"), cache_dir_, kAppKey)
          .profile_status);
  EXPECT_EQ(ProfileStatus::kSkippedUnknownPath,
            DeleteOrphanedC27Storage(storage_dir_, overlap_root, kAppKey)
                .profile_status);
  EXPECT_EQ(ProfileStatus::kSkippedUnknownPath,
            DeleteOrphanedC27Storage(storage_dir_, overlap_root.Append("sub"),
                                     kAppKey)
                .profile_status);

  EXPECT_TRUE(base::PathExists(sibling_profile.Append("Cookies")));
}

// Verifies that manifest validation rejects profile paths nested inside
// Cobalt 25's own storage or cache directories.
TEST_F(C27StorageCleanupTest,
       ManifestRejectsProfileNestedInsideProtectedRoots) {
  const base::FilePath inside_storage = storage_dir_.Append(kAppKey);
  const base::FilePath inside_cache = cache_dir_.Append(kAppKey);
  WriteFile(inside_storage.Append("Cookies"), "keep-storage");
  WriteFile(inside_storage.Append(kC27CleanupNonceFileName), kNonce);
  WriteFile(inside_cache.Append("Cookies"), "keep-cache");
  WriteFile(inside_cache.Append(kC27CleanupNonceFileName), kNonce);

  for (const base::FilePath& nested : {inside_storage, inside_cache}) {
    fake_storage_.Set(kC27CleanupManifestRecordName,
                      std::string("v1\n") +
                          MakeManifestLine(kAppKey, kNonce, nested.value()));
    const CleanupResult result = Cleanup();
    EXPECT_EQ(ProfileStatus::kSkippedUnknownPath, result.profile_status)
        << "path: " << nested.value();
    EXPECT_EQ(0, result.entries_deleted);
  }
  EXPECT_TRUE(base::PathExists(inside_storage.Append("Cookies")));
  EXPECT_TRUE(base::PathExists(inside_cache.Append("Cookies")));
}

// Verifies that manifest cleanup skips profiles whose nonce sentinel is
// missing, mismatched, or contains trailing bytes.
TEST_F(C27StorageCleanupTest, ManifestRejectsMissingWrongOrOverlongNonce) {
  const base::FilePath profile =
      home_.GetPath().Append("custom_c27").Append(kAppKey);
  WriteFile(profile.Append("Cookies"), "keep");
  fake_storage_.Set(
      kC27CleanupManifestRecordName,
      std::string("v1\n") + MakeManifestLine(kAppKey, kNonce, profile.value()));

  // Missing nonce file while profile exists.
  EXPECT_EQ(ProfileStatus::kSkippedUnknownPath, Cleanup().profile_status);

  // Wrong 32-hex nonce.
  WriteFile(profile.Append(kC27CleanupNonceFileName), kOtherNonce);
  EXPECT_EQ(ProfileStatus::kSkippedUnknownPath, Cleanup().profile_status);

  // 33-byte nonce file (trailing newline).
  WriteFile(profile.Append(kC27CleanupNonceFileName),
            std::string(kNonce) + "\n");
  EXPECT_EQ(ProfileStatus::kSkippedUnknownPath, Cleanup().profile_status);
  EXPECT_TRUE(base::PathExists(profile.Append("Cookies")));
}

// Verifies that an absent manifest profile prunes only the matching app's
// entry and deletes the manifest record once no entries remain.
TEST_F(C27StorageCleanupTest,
       ManifestAbsentProfilePrunesOnlyMatchingEntryAndDeletesWhenEmpty) {
  const base::FilePath missing_first =
      home_.GetPath().Append("custom_c27").Append(kAppKey);
  const base::FilePath missing_second =
      home_.GetPath().Append("custom_c27").Append(kOtherAppKey);
  const std::string second_line =
      MakeManifestLine(kOtherAppKey, kOtherNonce, missing_second.value());
  fake_storage_.Set(
      kC27CleanupManifestRecordName,
      "v1\n" + MakeManifestLine(kAppKey, kNonce, missing_first.value()) +
          second_line);

  const CleanupResult first = Cleanup(kAppKey);
  EXPECT_EQ(ProfileStatus::kNotFound, first.profile_status);
  EXPECT_EQ("v1\n" + second_line,
            fake_storage_.Get(kC27CleanupManifestRecordName));

  const CleanupResult second = Cleanup(kOtherAppKey);
  EXPECT_EQ(ProfileStatus::kNotFound, second.profile_status);
  EXPECT_FALSE(fake_storage_.Has(kC27CleanupManifestRecordName));
}

// Verifies that fallback sibling probing refuses to step up from a storage
// directory whose basename is not .cobalt_storage when no manifest exists.
TEST_F(C27StorageCleanupTest, RejectsCustomStorageDirBasenameWithoutManifest) {
  const base::FilePath custom_storage =
      home_.GetPath().Append("custom_storage");
  ASSERT_TRUE(base::CreateDirectory(custom_storage));
  WriteFile(files_dir_.Append(kAppKey).Append("Cookies"), "keep");

  const CleanupResult result =
      DeleteOrphanedC27Storage(custom_storage, cache_dir_, kAppKey);
  EXPECT_EQ(ProfileStatus::kSkippedUnknownPath, result.profile_status);
  EXPECT_EQ(0, result.entries_deleted);
  EXPECT_TRUE(base::PathExists(files_dir_.Append(kAppKey).Append("Cookies")));
}

// Verifies that removing a digestless long-URL profile writes the 4-byte SAV1
// marker under Cobalt 25's full savegame ID rather than the truncated C27 key.
TEST_F(C27StorageCleanupTest, LongUrlWritesSav1UnderFullSavegameRecordId) {
  const std::string long_url =
      "https://www.youtube.com/tv/some/much/longer/path";
  const std::string c27_key = GetC27AppKey(long_url);
  const base::Optional<std::string> full_id =
      base::GetApplicationKey(GURL(long_url));
  ASSERT_TRUE(full_id.has_value());
  ASSERT_NE(c27_key, *full_id);
  WriteFile(files_dir_.Append(c27_key).Append("Cookies"), "pre-option-b");

  const CleanupResult result =
      internal::DeleteOrphanedC27StorageAtStartupForTesting(
          storage_dir_, cache_dir_, base::FilePath(), long_url, full_id);
  EXPECT_EQ(ProfileStatus::kDeleted, result.profile_status);
  EXPECT_FALSE(result.had_digest_marker);
  EXPECT_EQ("SAV1", fake_storage_.Get(*full_id));
  EXPECT_FALSE(fake_storage_.Has(c27_key));
}

// Verifies that cleaning a digestless profile preserves an existing non-empty
// Cobalt 25 savegame record.
TEST_F(C27StorageCleanupTest, SkipsSav1WhenSavegameRecordIsNonEmpty) {
  fake_storage_.Set(kAppKey, "SAV1existing");
  WriteFile(files_dir_.Append(kAppKey).Append("Cookies"), "pre-option-b");

  const CleanupResult result =
      internal::DeleteOrphanedC27StorageAtStartupForTesting(
          storage_dir_, cache_dir_, base::FilePath(),
          "https://www.youtube.com/tv", std::string(kAppKey));
  EXPECT_EQ(ProfileStatus::kDeleted, result.profile_status);
  EXPECT_EQ("SAV1existing", fake_storage_.Get(kAppKey));
}

// Verifies that cleaning a profile that carried a legacy digest marker skips
// writing a synthetic 4-byte SAV1 record.
TEST_F(C27StorageCleanupTest, SkipsSav1WhenDigestMarkerExisted) {
  const base::FilePath profile = files_dir_.Append(kAppKey);
  WriteFile(profile.Append("Cookies"), "option-b");
  WriteFile(profile.Append(kC27LegacyRecordDigestFileName),
            std::string(64, 'A'));

  const CleanupResult result =
      internal::DeleteOrphanedC27StorageAtStartupForTesting(
          storage_dir_, cache_dir_, base::FilePath(),
          "https://www.youtube.com/tv", std::string(kAppKey));
  EXPECT_EQ(ProfileStatus::kDeleted, result.profile_status);
  EXPECT_TRUE(result.had_digest_marker);
  EXPECT_FALSE(fake_storage_.Has(kAppKey));
}

// Verifies that a failed 4-byte SAV1 write deletes the zero-byte storage
// record opened during the write attempt.
TEST_F(C27StorageCleanupTest, RemovesZeroByteRecordWhenSav1WriteFails) {
  fake_storage_.fail_write = true;
  WriteFile(files_dir_.Append(kAppKey).Append("Cookies"), "pre-option-b");

  const CleanupResult result =
      internal::DeleteOrphanedC27StorageAtStartupForTesting(
          storage_dir_, cache_dir_, base::FilePath(),
          "https://www.youtube.com/tv", std::string(kAppKey));
  EXPECT_EQ(ProfileStatus::kDeleted, result.profile_status);
  EXPECT_FALSE(result.had_digest_marker);
  ASSERT_FALSE(fake_storage_.write_calls.empty());
  EXPECT_EQ(kAppKey, fake_storage_.write_calls.back());
  ASSERT_FALSE(fake_storage_.remove_calls.empty());
  EXPECT_EQ(kAppKey, fake_storage_.remove_calls.back());
  EXPECT_FALSE(fake_storage_.Has(kAppKey));
}

#if !SB_IS(EVERGREEN) && !SB_IS(COMPILER_MSVC)
// Verifies that unlinking symlinked fallback profile and cache entries does
// not probe their external targets or write a synthetic SAV1 record.
TEST_F(C27StorageCleanupTest,
       SkipsSav1AndDigestProbeWhenFallbackUnlinksSymlinks) {
  const base::FilePath profile_target = home_.GetPath().Append("profile_ext");
  const base::FilePath cache_target = home_.GetPath().Append("cache_ext");
  WriteFile(profile_target.Append(kC27LegacyRecordDigestFileName),
            std::string(64, 'A'));
  WriteFile(cache_target.Append(kC27LegacyRecordDigestFileName),
            std::string(64, 'B'));
  ASSERT_TRUE(base::CreateDirectory(files_dir_));
  ASSERT_EQ(0, symlink(profile_target.value().c_str(),
                       files_dir_.Append(kAppKey).value().c_str()));
  ASSERT_EQ(0, symlink(cache_target.value().c_str(),
                       cache_dir_.Append(kAppKey).value().c_str()));

  const CleanupResult result =
      internal::DeleteOrphanedC27StorageAtStartupForTesting(
          storage_dir_, cache_dir_, base::FilePath(),
          "https://www.youtube.com/tv", std::string(kAppKey));
  EXPECT_EQ(ProfileStatus::kDeleted, result.profile_status);
  EXPECT_FALSE(result.had_digest_marker);
  EXPECT_EQ(2, result.entries_deleted);
  EXPECT_FALSE(fake_storage_.Has(kAppKey));
  EXPECT_TRUE(
      base::PathExists(profile_target.Append(kC27LegacyRecordDigestFileName)));
  EXPECT_TRUE(
      base::PathExists(cache_target.Append(kC27LegacyRecordDigestFileName)));
}
#endif  // !SB_IS(EVERGREEN) && !SB_IS(COMPILER_MSVC)
#else   // !defined(COBALT_SKIP_C27_STORAGE_CLEANUP)
// Verifies that platforms with cleanup disabled at compile time (such as
// Starboard < 16, Android, and Windows) leave orphaned profiles untouched.
TEST_F(C27StorageCleanupTest, SkippedOnUnsupportedPlatform) {
  const base::FilePath cookie = files_dir_.Append(kAppKey).Append("Cookies");
  WriteFile(cookie, "keep");
  const CleanupResult result = Cleanup();
  EXPECT_EQ(ProfileStatus::kSkippedUnknownPath, result.profile_status);
  EXPECT_FALSE(result.cache_deleted);
  EXPECT_EQ(0, result.entries_deleted);
  EXPECT_TRUE(base::PathExists(cookie));
}
#endif  // !defined(COBALT_SKIP_C27_STORAGE_CLEANUP)

// Verifies that startup cleanup URL resolution matches Cobalt 27's
// CommandLinePreprocessor precedence (first positional arg over --url) and
// skips cleanup under --null_savegame.
TEST_F(C27StorageCleanupTest, ResolveC27CleanupUrlMatchesC27Precedence) {
  base::CommandLine default_cmd(base::CommandLine::NO_PROGRAM);
  const base::Optional<std::string> default_url =
      StorageManager::ResolveC27CleanupUrl(default_cmd, kInitialUrlSwitch,
                                           kDisableCleanupSwitch,
                                           /*null_savegame=*/false);
  ASSERT_TRUE(default_url.has_value());
  EXPECT_EQ("", *default_url);

  EXPECT_FALSE(StorageManager::ResolveC27CleanupUrl(
                   default_cmd, kInitialUrlSwitch, kDisableCleanupSwitch,
                   /*null_savegame=*/true)
                   .has_value());

  base::CommandLine positional_cmd(base::CommandLine::NO_PROGRAM);
  positional_cmd.AppendArg("https://example.com/tv");
  const base::Optional<std::string> positional_url =
      StorageManager::ResolveC27CleanupUrl(positional_cmd, kInitialUrlSwitch,
                                           kDisableCleanupSwitch,
                                           /*null_savegame=*/false);
  ASSERT_TRUE(positional_url.has_value());
  EXPECT_EQ("https://example.com/tv", *positional_url);

  EXPECT_FALSE(StorageManager::ResolveC27CleanupUrl(
                   positional_cmd, kInitialUrlSwitch, kDisableCleanupSwitch,
                   /*null_savegame=*/true)
                   .has_value());

  base::CommandLine switch_only_cmd(base::CommandLine::NO_PROGRAM);
  switch_only_cmd.AppendSwitchASCII(kInitialUrlSwitch,
                                    "https://example.com/app");
  const base::Optional<std::string> switch_only_url =
      StorageManager::ResolveC27CleanupUrl(switch_only_cmd, kInitialUrlSwitch,
                                           kDisableCleanupSwitch,
                                           /*null_savegame=*/false);
  ASSERT_TRUE(switch_only_url.has_value());
  EXPECT_EQ("https://example.com/app", *switch_only_url);

  base::CommandLine both_cmd(base::CommandLine::NO_PROGRAM);
  both_cmd.AppendSwitchASCII(kInitialUrlSwitch, "https://example.com/app");
  both_cmd.AppendArg("https://override.example.com/");
  const base::Optional<std::string> both_url =
      StorageManager::ResolveC27CleanupUrl(both_cmd, kInitialUrlSwitch,
                                           kDisableCleanupSwitch,
                                           /*null_savegame=*/false);
  ASSERT_TRUE(both_url.has_value());
  EXPECT_EQ("https://override.example.com/", *both_url);

  EXPECT_FALSE(StorageManager::ResolveC27CleanupUrl(both_cmd, kInitialUrlSwitch,
                                                    kDisableCleanupSwitch,
                                                    /*null_savegame=*/true)
                   .has_value());
}

// Verifies that passing --disable_c27_storage_cleanup skips startup cleanup
// regardless of whether a default, --url, or positional URL is supplied.
TEST_F(C27StorageCleanupTest, ResolveC27CleanupUrlSkipsWhenDisableSwitchIsSet) {
  base::CommandLine default_cmd(base::CommandLine::NO_PROGRAM);
  default_cmd.AppendSwitch(kDisableCleanupSwitch);
  EXPECT_FALSE(StorageManager::ResolveC27CleanupUrl(
                   default_cmd, kInitialUrlSwitch, kDisableCleanupSwitch,
                   /*null_savegame=*/false)
                   .has_value());

  base::CommandLine url_and_arg_cmd(base::CommandLine::NO_PROGRAM);
  url_and_arg_cmd.AppendSwitch(kDisableCleanupSwitch);
  url_and_arg_cmd.AppendSwitchASCII(kInitialUrlSwitch,
                                    "https://example.com/app");
  url_and_arg_cmd.AppendArg("https://override.example.com/");
  EXPECT_FALSE(StorageManager::ResolveC27CleanupUrl(
                   url_and_arg_cmd, kInitialUrlSwitch, kDisableCleanupSwitch,
                   /*null_savegame=*/false)
                   .has_value());
}

#if !defined(COBALT_SKIP_C27_STORAGE_CLEANUP)
// Verifies that StorageManager runs Cobalt 27 cleanup on its storage thread
// before SavegameThread opens Cobalt 25's savegame record.
TEST_F(C27StorageCleanupTest, StorageManagerRunsCleanupBeforeOpeningSavegame) {
  // Seed a malformed manifest so startup cleanup reads the manifest record and
  // exits immediately with kSkippedUnknownPath without touching host files.
  fake_storage_.Set(kC27CleanupManifestRecordName, "v2\n");
  struct ScopedLifecycleLog {
    explicit ScopedLifecycleLog(LifecycleOrderLog* log) {
      g_lifecycle_log = log;
    }
    ~ScopedLifecycleLog() { g_lifecycle_log = nullptr; }
  };
  LifecycleOrderLog order;
  ScopedLifecycleLog scoped_log(&order);
  fake_storage_.on_read = base::BindRepeating(
      [](LifecycleOrderLog* log, const std::string& name) {
        base::AutoLock lock(log->lock);
        log->events.push_back("cleanup_read:" + name);
      },
      base::Unretained(&order));

  {
    StorageManager::Options options;
    options.savegame_options.factory = &RecordingFakeSavegameFactory;
    options.c27_cleanup_url = std::string("https://www.youtube.com/tv");
    StorageManager manager(options);
    manager.EnsureStarted();
  }
  {
    base::AutoLock lock(order.lock);
    EXPECT_EQ(std::vector<std::string>(
                  {std::string("cleanup_read:") + kC27CleanupManifestRecordName,
                   "savegame_create"}),
              order.events);
  }

  order.events.clear();
  {
    StorageManager::Options options;
    options.savegame_options.factory = &RecordingFakeSavegameFactory;
    StorageManager manager(options);
    manager.EnsureStarted();
  }
  EXPECT_EQ(std::vector<std::string>({"savegame_create"}), order.events);
}

// Verifies that startup cleanup synchronously removes the profile and cache
// markers while deferring non-empty bulk cache deletion to the background step.
TEST_F(C27StorageCleanupTest, StartupCleanupDefersBulkCacheRemoval) {
  base::ScopedTempDir temp_dir;
  ASSERT_TRUE(temp_dir.CreateUniqueTempDir());
  const base::FilePath home = temp_dir.GetPath().Append("home");
  const base::FilePath storage_dir = home.Append(".cobalt_storage");
  const base::FilePath profile_dir =
      home.Append(kC27FilesDirectoryName).Append(kAppKey);
  const base::FilePath cache_dir = home.Append(".cache").Append("cobalt");
  const base::FilePath app_cache_dir = cache_dir.Append(kAppKey);
  const base::FilePath cache_blob = app_cache_dir.Append("Cache").Append("f_0");
  ASSERT_TRUE(base::CreateDirectory(storage_dir));
  ASSERT_TRUE(base::CreateDirectory(profile_dir));
  ASSERT_TRUE(base::CreateDirectory(cache_blob.DirName()));
  ASSERT_EQ(1, base::WriteFile(profile_dir.Append("state"), "x", 1));
  ASSERT_EQ(1, base::WriteFile(
                   profile_dir.Append(kC27LegacyRecordDigestFileName), "d", 1));
  ASSERT_EQ(1, base::WriteFile(
                   app_cache_dir.Append(kC27MigrationMarkerFileName), "m", 1));
  ASSERT_EQ(
      1, base::WriteFile(app_cache_dir.Append(kC27LegacyRecordDigestFileName),
                         "d", 1));
  ASSERT_EQ(4, base::WriteFile(cache_blob, "bulk", 4));

  base::FilePath deferred_cache_dir;
  const CleanupResult result =
      internal::DeleteOrphanedC27StorageAtStartupForTesting(
          storage_dir, cache_dir, base::FilePath(),
          "https://www.youtube.com/tv", base::nullopt, &deferred_cache_dir);
  EXPECT_EQ(ProfileStatus::kDeleted, result.profile_status);
  EXPECT_FALSE(base::PathExists(profile_dir));
  EXPECT_FALSE(
      base::PathExists(app_cache_dir.Append(kC27MigrationMarkerFileName)));
  EXPECT_FALSE(
      base::PathExists(app_cache_dir.Append(kC27LegacyRecordDigestFileName)));
  EXPECT_EQ(app_cache_dir, deferred_cache_dir);
  EXPECT_TRUE(base::PathExists(cache_blob));

  DeleteOrphanedC27CacheDirectory(deferred_cache_dir);
  EXPECT_FALSE(base::PathExists(app_cache_dir));
}

// Verifies that an empty per-app cache directory is removed synchronously
// during startup cleanup without spawning a deferred background task.
TEST_F(C27StorageCleanupTest,
       StartupCleanupRemovesEmptyCacheDirSynchronouslyWhenDeferring) {
  base::ScopedTempDir temp_dir;
  ASSERT_TRUE(temp_dir.CreateUniqueTempDir());
  const base::FilePath home = temp_dir.GetPath().Append("home");
  const base::FilePath storage_dir = home.Append(".cobalt_storage");
  const base::FilePath profile_dir =
      home.Append(kC27FilesDirectoryName).Append(kAppKey);
  const base::FilePath cache_dir = home.Append(".cache").Append("cobalt");
  const base::FilePath app_cache_dir = cache_dir.Append(kAppKey);
  ASSERT_TRUE(base::CreateDirectory(storage_dir));
  ASSERT_TRUE(base::CreateDirectory(profile_dir));
  ASSERT_TRUE(base::CreateDirectory(app_cache_dir));
  ASSERT_EQ(1, base::WriteFile(
                   app_cache_dir.Append(kC27MigrationMarkerFileName), "m", 1));

  base::FilePath deferred_cache_dir;
  const CleanupResult result =
      internal::DeleteOrphanedC27StorageAtStartupForTesting(
          storage_dir, cache_dir, base::FilePath(),
          "https://www.youtube.com/tv", base::nullopt, &deferred_cache_dir);
  EXPECT_EQ(ProfileStatus::kDeleted, result.profile_status);
  EXPECT_TRUE(result.cache_deleted);
  EXPECT_TRUE(deferred_cache_dir.empty());
  EXPECT_FALSE(base::PathExists(app_cache_dir));
}

#if !SB_IS(EVERGREEN) && !SB_IS(COMPILER_MSVC)
// Verifies that fallback cleanup aborts when any ancestor directory above
// .cobalt_files is a symlink.
TEST_F(C27StorageCleanupTest, FallbackSkipsSymlinkAncestorAboveFilesDir) {
  base::ScopedTempDir temp_dir;
  ASSERT_TRUE(temp_dir.CreateUniqueTempDir());
  const base::FilePath real_home = temp_dir.GetPath().Append("real_home");
  const base::FilePath link_home = temp_dir.GetPath().Append("link_home");
  const base::FilePath real_profile =
      real_home.Append(kC27FilesDirectoryName).Append(kAppKey);
  ASSERT_TRUE(base::CreateDirectory(real_home.Append(".cobalt_storage")));
  ASSERT_TRUE(base::CreateDirectory(real_profile));
  ASSERT_EQ(1, base::WriteFile(real_profile.Append("keep"), "k", 1));
  ASSERT_EQ(0, symlink(real_home.value().c_str(), link_home.value().c_str()));

  const CleanupResult result = DeleteOrphanedC27Storage(
      link_home.Append(".cobalt_storage"), base::FilePath(), kAppKey);
  EXPECT_EQ(ProfileStatus::kSkippedUnknownPath, result.profile_status);
  EXPECT_TRUE(base::PathExists(real_profile.Append("keep")));
  EXPECT_EQ(0, unlink(link_home.value().c_str()));
}

// Verifies that both synchronous and deferred cache cleanup abort when any
// ancestor directory above the cache directory is a symlink.
TEST_F(C27StorageCleanupTest, CacheCleanupSkipsSymlinkAncestorAboveCacheDir) {
  base::ScopedTempDir temp_dir;
  ASSERT_TRUE(temp_dir.CreateUniqueTempDir());
  const base::FilePath home = temp_dir.GetPath().Append("home");
  const base::FilePath real_cache_parent =
      temp_dir.GetPath().Append("real_cache_parent");
  const base::FilePath link_cache_parent = home.Append(".cache");
  const base::FilePath real_app_cache =
      real_cache_parent.Append("cobalt").Append(kAppKey);
  ASSERT_TRUE(base::CreateDirectory(home.Append(".cobalt_storage")));
  ASSERT_TRUE(base::CreateDirectory(real_app_cache));
  ASSERT_EQ(1, base::WriteFile(real_app_cache.Append("keep"), "k", 1));
  ASSERT_EQ(0, symlink(real_cache_parent.value().c_str(),
                       link_cache_parent.value().c_str()));

  const base::FilePath linked_cache_dir = link_cache_parent.Append("cobalt");
  const CleanupResult result = DeleteOrphanedC27Storage(
      home.Append(".cobalt_storage"), linked_cache_dir, kAppKey);
  EXPECT_EQ(ProfileStatus::kNotFound, result.profile_status);
  EXPECT_FALSE(result.cache_deleted);
  EXPECT_TRUE(base::PathExists(real_app_cache.Append("keep")));

  DeleteOrphanedC27CacheDirectory(linked_cache_dir.Append(kAppKey));
  EXPECT_TRUE(base::PathExists(real_app_cache.Append("keep")));
  EXPECT_EQ(0, unlink(link_cache_parent.value().c_str()));
}

// Verifies that COBALT_FILES_DIR overrides the sibling .cobalt_files lookup on
// non-Evergreen platforms and deletes the overridden Cobalt 27 profile.
TEST_F(C27StorageCleanupTest, StartupCleanupUsesValidCobaltFilesDirOverride) {
  ScopedEnvVar scoped_home("HOME", home_.GetPath().value());
  ASSERT_TRUE(scoped_home.ok());

  const base::FilePath explicit_files =
      home_.GetPath().Append("explicit_c27_files");
  WriteFile(explicit_files.Append(kAppKey).Append("Cookies"), "override");
  WriteFile(files_dir_.Append(kAppKey).Append("Cookies"), "fallback");

  {
    ScopedEnvVar scoped_files_dir("COBALT_FILES_DIR",
                                  explicit_files.value() + "/");
    ASSERT_TRUE(scoped_files_dir.ok());
    DeleteOrphanedC27StorageAtStartup("https://www.youtube.com/tv");
  }

  EXPECT_FALSE(base::PathExists(explicit_files.Append(kAppKey)));
  EXPECT_FALSE(base::PathExists(explicit_files));
  EXPECT_TRUE(base::PathExists(files_dir_.Append(kAppKey).Append("Cookies")));

  const base::FilePath direct_override =
      home_.GetPath().Append("direct_c27_files");
  WriteFile(direct_override.Append(kAppKey).Append("Cookies"), "direct");
  const CleanupResult result =
      internal::DeleteOrphanedC27StorageAtStartupForTesting(
          base::FilePath(), cache_dir_, direct_override,
          "https://www.youtube.com/tv", base::nullopt);
  EXPECT_EQ(ProfileStatus::kDeleted, result.profile_status);
  EXPECT_EQ(2, result.entries_deleted);
  EXPECT_FALSE(base::PathExists(direct_override));
}

// Verifies that COBALT_FILES_DIR rejects OS-denied paths, relative paths, and
// paths overlapping Cobalt 25's protected storage or cache roots.
TEST_F(C27StorageCleanupTest, StartupCleanupRejectsUnsafeCobaltFilesDirInputs) {
  ScopedEnvVar scoped_home("HOME", home_.GetPath().value());
  ASSERT_TRUE(scoped_home.ok());
  ScopedCurrentDir scoped_cwd(home_.GetPath());
  ASSERT_TRUE(scoped_cwd.ok());

  const base::FilePath relative_files =
      home_.GetPath().Append("relative_c27_files");
  const base::FilePath relative_cookie =
      relative_files.Append(kAppKey).Append("Cookies");
  const base::FilePath storage_cookie =
      storage_dir_.Append(kAppKey).Append("Cookies");
  const base::FilePath cache_cookie =
      cache_dir_.Append(kAppKey).Append("Cookies");
  WriteFile(relative_cookie, "keep-relative");
  WriteFile(storage_cookie, "keep-storage");
  WriteFile(cache_cookie, "keep-cache");

  // Direct explicit_files_dir validation rejects /etc and relative paths.
  const CleanupResult etc_result =
      internal::DeleteOrphanedC27StorageAtStartupForTesting(
          base::FilePath(), cache_dir_, base::FilePath("/etc"),
          "https://www.youtube.com/tv", base::nullopt);
  EXPECT_EQ(ProfileStatus::kSkippedUnknownPath, etc_result.profile_status);
  EXPECT_EQ(0, etc_result.entries_deleted);

  const CleanupResult relative_result =
      internal::DeleteOrphanedC27StorageAtStartupForTesting(
          base::FilePath(), cache_dir_, base::FilePath("relative_c27_files"),
          "https://www.youtube.com/tv", base::nullopt);
  EXPECT_EQ(ProfileStatus::kSkippedUnknownPath, relative_result.profile_status);
  EXPECT_EQ(0, relative_result.entries_deleted);
  EXPECT_TRUE(base::PathExists(relative_cookie));

  // Direct explicit_files_dir validation rejects protected storage/cache roots
  // via OverlapsProtectedRoot().
  const CleanupResult storage_overlap =
      internal::DeleteOrphanedC27StorageAtStartupForTesting(
          storage_dir_, cache_dir_, storage_dir_, "https://www.youtube.com/tv",
          base::nullopt);
  EXPECT_EQ(ProfileStatus::kSkippedUnknownPath, storage_overlap.profile_status);
  EXPECT_EQ(0, storage_overlap.entries_deleted);
  EXPECT_TRUE(base::PathExists(storage_cookie));

  const CleanupResult cache_overlap =
      internal::DeleteOrphanedC27StorageAtStartupForTesting(
          storage_dir_, cache_dir_, cache_dir_, "https://www.youtube.com/tv",
          base::nullopt);
  EXPECT_EQ(ProfileStatus::kSkippedUnknownPath, cache_overlap.profile_status);
  EXPECT_EQ(0, cache_overlap.entries_deleted);
  EXPECT_TRUE(base::PathExists(cache_cookie));

  // End-to-end COBALT_FILES_DIR=storage_dir fails closed without touching
  // storage_dir, .cobalt_files, or cache_dir.
  const base::FilePath fallback_cookie =
      files_dir_.Append(kAppKey).Append("Cookies");
  WriteFile(fallback_cookie, "fallback");
  {
    ScopedEnvVar scoped_files_dir("COBALT_FILES_DIR", storage_dir_.value());
    ASSERT_TRUE(scoped_files_dir.ok());
    const base::FilePath deferred =
        DeleteOrphanedC27StorageAtStartup("https://www.youtube.com/tv");
    EXPECT_TRUE(deferred.empty());
  }
  EXPECT_TRUE(base::PathExists(storage_cookie));
  EXPECT_TRUE(base::PathExists(fallback_cookie));
  EXPECT_TRUE(base::PathExists(cache_cookie));

  // End-to-end relative and OS-denied COBALT_FILES_DIR values are ignored by
  // IsSafeExplicitFilesDir(), leaving relative_c27_files untouched and falling
  // back to the sibling .cobalt_files directory.
  {
    ScopedEnvVar scoped_files_dir("COBALT_FILES_DIR", "relative_c27_files");
    ASSERT_TRUE(scoped_files_dir.ok());
    DeleteOrphanedC27StorageAtStartup("https://www.youtube.com/tv");
  }
  EXPECT_TRUE(base::PathExists(relative_cookie));
  EXPECT_FALSE(base::PathExists(files_dir_.Append(kAppKey)));

  WriteFile(fallback_cookie, "fallback-again");
  {
    ScopedEnvVar scoped_files_dir("COBALT_FILES_DIR", "/etc");
    ASSERT_TRUE(scoped_files_dir.ok());
    DeleteOrphanedC27StorageAtStartup("https://www.youtube.com/tv");
  }
  EXPECT_FALSE(base::PathExists(files_dir_.Append(kAppKey)));
}
#endif  // !SB_IS(EVERGREEN) && !SB_IS(COMPILER_MSVC)
#endif  // !defined(COBALT_SKIP_C27_STORAGE_CLEANUP)

}  // namespace
}  // namespace storage
}  // namespace cobalt
