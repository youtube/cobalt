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

#include "cobalt/shell/browser/migrate_storage_record/legacy_storage_writer.h"

#include <sys/stat.h>

#include <algorithm>
#include <cstring>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "base/base_paths.h"
#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "base/functional/bind.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/run_loop.h"
#include "base/scoped_environment_variable_override.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_split.h"
#include "base/synchronization/lock.h"
#include "base/synchronization/waitable_event.h"
#include "base/task/sequenced_task_runner.h"
#include "base/test/metrics/histogram_tester.h"
#include "base/test/scoped_command_line.h"
#include "base/test/scoped_feature_list.h"
#include "base/test/scoped_path_override.h"
#include "base/test/task_environment.h"
#include "base/thread_annotations.h"
#include "base/threading/thread_restrictions.h"
#include "build/build_config.h"
#include "cobalt/browser/features.h"
#include "cobalt/browser/switches.h"
#include "cobalt/shell/browser/migrate_storage_record/migration_manager.h"
#include "cobalt/shell/browser/migrate_storage_record/storage.pb.h"
#include "cobalt/shell/common/shell_paths.h"
#include "components/services/storage/public/mojom/local_storage_control.mojom.h"
#include "content/public/browser/storage_partition.h"
#include "content/public/test/test_storage_partition.h"
#include "mojo/public/cpp/bindings/receiver.h"
#include "mojo/public/cpp/bindings/remote.h"
#include "services/network/public/mojom/cookie_manager.mojom.h"
#include "services/network/public/mojom/network_context.mojom.h"
#include "services/network/test/test_network_context.h"
#include "starboard/common/app_key.h"
#include "testing/gmock/include/gmock/gmock.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "third_party/blink/public/common/storage_key/storage_key.h"
#include "third_party/blink/public/mojom/dom_storage/storage_area.mojom.h"
#include "url/gurl.h"
#include "url/origin.h"

namespace cobalt {
namespace migrate_storage_record {
namespace {

StoragePartitionGetter PartitionGetter(content::StoragePartition* partition) {
  return base::BindRepeating([](content::StoragePartition* p) { return p; },
                             base::Unretained(partition));
}

constexpr char kIds[] = "yt.leanback.default::available-identities";
constexpr char kLast[] = "yt.leanback.default::last-identity-used";
constexpr char kOther[] = "yt.leanback.default::some-preference";

// Blink kLocalStorageDetectFormat encoding of a Latin-1 string.
std::vector<uint8_t> Latin1(const std::string& s) {
  std::vector<uint8_t> v{1};
  v.insert(v.end(), s.begin(), s.end());
  return v;
}

// Blink kLocalStorageDetectFormat encoding of a non-Latin-1 string.
std::vector<uint8_t> Utf16(const std::u16string& s) {
  std::vector<uint8_t> v(1 + s.size() * sizeof(char16_t));
  v[0] = 0;
  std::memcpy(v.data() + 1, s.data(), s.size() * sizeof(char16_t));
  return v;
}

// In-memory StorageArea that broadcasts mutations to its observer, like
// storage::StorageAreaImpl does for renderer Put()/Delete() calls.
class FakeStorageArea : public blink::mojom::StorageArea {
 public:
  void BindReceiver(mojo::PendingReceiver<blink::mojom::StorageArea> r) {
    receiver_.reset();
    receiver_.Bind(std::move(r));
  }
  mojo::PendingRemote<blink::mojom::StorageArea> BindNewRemote() {
    receiver_.reset();
    return receiver_.BindNewPipeAndPassRemote();
  }

  void AddObserver(
      mojo::PendingRemote<blink::mojom::StorageAreaObserver> o) override {
    observer_.reset();
    observer_.Bind(std::move(o));
  }
  void Put(const std::vector<uint8_t>& key,
           const std::vector<uint8_t>& value,
           const std::optional<std::vector<uint8_t>>& client_old_value,
           const std::string& source,
           PutCallback callback) override {
    ++write_ops_;
    write_sources_.push_back(source);
    if (fail_writes_) {
      std::move(callback).Run(false);
      return;
    }
    data_[key] = value;
    std::move(callback).Run(true);
  }
  void Delete(const std::vector<uint8_t>& key,
              const std::optional<std::vector<uint8_t>>& client_old_value,
              const std::string& source,
              DeleteCallback callback) override {
    ++write_ops_;
    write_sources_.push_back(source);
    if (fail_writes_) {
      std::move(callback).Run(false);
      return;
    }
    data_.erase(key);
    std::move(callback).Run(true);
  }
  void DeleteAll(
      const std::string& source,
      mojo::PendingRemote<blink::mojom::StorageAreaObserver> new_observer,
      DeleteAllCallback callback) override {
    std::move(callback).Run(true);
  }
  void Get(const std::vector<uint8_t>& key, GetCallback callback) override {
    std::move(callback).Run(false, {});
  }
  void GetAll(mojo::PendingRemote<blink::mojom::StorageAreaObserver> o,
              GetAllCallback callback) override {
    ++get_all_count_;
    if (o) {
      observer_.reset();
      observer_.Bind(std::move(o));
    }
    if (defer_get_all_) {
      pending_get_all_callbacks_.push_back(std::move(callback));
      return;
    }
    std::vector<blink::mojom::KeyValuePtr> all;
    for (const auto& [k, v] : data_) {
      all.push_back(blink::mojom::KeyValue::New(k, v));
    }
    std::move(callback).Run(std::move(all));
  }
  void Checkpoint() override {}

  void SimulateDisconnect() {
    receiver_.reset();
    observer_.reset();
  }
  bool has_observer() const { return observer_.is_bound(); }

  void SimulatePut(const std::vector<uint8_t>& k,
                   const std::vector<uint8_t>& v) {
    data_[k] = v;
    if (observer_.is_bound()) {
      observer_->KeyChanged(k, v, std::nullopt, "test");
    }
  }
  void SimulatePut(const std::string& k, const std::string& v) {
    SimulatePut(Latin1(k), Latin1(v));
  }
  void SimulateDelete(const std::string& k) {
    data_.erase(Latin1(k));
    if (observer_.is_bound()) {
      observer_->KeyDeleted(Latin1(k), std::nullopt, "test");
    }
  }
  void SimulateDeleteAll() {
    data_.clear();
    if (observer_.is_bound()) {
      observer_->AllDeleted(true, "test");
    }
  }

  std::map<std::vector<uint8_t>, std::vector<uint8_t>> data_;
  std::vector<std::string> write_sources_;
  int get_all_count_ = 0;
  int write_ops_ = 0;  // Put() + Delete() calls from the code under test.
  bool defer_get_all_ = false;
  bool fail_writes_ = false;
  std::vector<GetAllCallback> pending_get_all_callbacks_;

 private:
  mojo::Receiver<blink::mojom::StorageArea> receiver_{this};
  mojo::Remote<blink::mojom::StorageAreaObserver> observer_;
};

class FakeLocalStorageControl : public ::storage::mojom::LocalStorageControl {
 public:
  explicit FakeLocalStorageControl(FakeStorageArea* area) : area_(area) {}

  void BindStorageArea(
      const blink::StorageKey& storage_key,
      mojo::PendingReceiver<blink::mojom::StorageArea> receiver) override {
    ++bind_count_;
    bound_key_ = storage_key;
    area_->BindReceiver(std::move(receiver));
  }
  void GetUsage(GetUsageCallback callback) override {}
  void DeleteStorage(const blink::StorageKey& storage_key,
                     DeleteStorageCallback callback) override {}
  void CleanUpStorage(CleanUpStorageCallback callback) override {}
  void Flush() override { ++flush_count_; }
  void FlushWithStatus(FlushWithStatusCallback callback) override {
    ++flush_count_;
    ++flush_with_status_count_;
    if (defer_flush_with_status_) {
      pending_flush_callbacks_.push_back(std::move(callback));
      return;
    }
    std::move(callback).Run(flush_with_status_result_);
  }
  void PurgeMemory() override {}
  void ApplyPolicyUpdates(std::vector<::storage::mojom::StoragePolicyUpdatePtr>
                              policy_updates) override {}
  void ForceKeepSessionState() override {}
  void NeedsFlushForTesting(NeedsFlushForTestingCallback callback) override {}

  int bind_count_ = 0;
  int flush_count_ = 0;
  int flush_with_status_count_ = 0;
  bool flush_with_status_result_ = true;
  bool defer_flush_with_status_ = false;
  std::vector<FlushWithStatusCallback> pending_flush_callbacks_;
  std::optional<blink::StorageKey> bound_key_;

 private:
  raw_ptr<FakeStorageArea> area_;
};

class FakeNetworkContext : public network::TestNetworkContext {
 public:
  void ClearHttpCache(base::Time start_time,
                      base::Time end_time,
                      network::mojom::ClearDataFilterPtr filter,
                      ClearHttpCacheCallback callback) override {
    ++clear_http_cache_count_;
    last_filter_ = std::move(filter);
    if (callback) {
      std::move(callback).Run();
    }
  }

  int clear_http_cache_count_ = 0;
  network::mojom::ClearDataFilterPtr last_filter_;
};

class FakeStoragePartition : public content::TestStoragePartition {
 public:
  explicit FakeStoragePartition(FakeStorageArea* area)
      : area_(area), control_(area) {}
  ::storage::mojom::LocalStorageControl* GetLocalStorageControl() override {
    return &control_;
  }
  network::mojom::NetworkContext* GetNetworkContext() override {
    return &network_context_;
  }
  void ClearDataForOrigin(uint32_t remove_mask,
                          uint32_t quota_storage_remove_mask,
                          const GURL& storage_origin,
                          base::OnceClosure callback) override {
    ++clear_data_for_origin_call_count_;
    last_remove_mask_ = remove_mask;
    if (remove_mask &
        content::StoragePartition::REMOVE_DATA_MASK_LOCAL_STORAGE) {
      area_->data_.clear();
    }
    if (callback) {
      std::move(callback).Run();
    }
  }
  void ClearData(uint32_t remove_mask,
                 uint32_t quota_storage_remove_mask,
                 content::BrowsingDataFilterBuilder* filter_builder,
                 StorageKeyPolicyMatcherFunction storage_key_policy_matcher,
                 network::mojom::CookieDeletionFilterPtr cookie_deletion_filter,
                 bool perform_storage_cleanup,
                 const base::Time begin,
                 const base::Time end,
                 base::OnceClosure callback) override {
    ++clear_data_call_count_;
    last_remove_mask_ = remove_mask;
    last_cookie_filter_ = std::move(cookie_deletion_filter);
    if (remove_mask &
        content::StoragePartition::REMOVE_DATA_MASK_LOCAL_STORAGE) {
      area_->data_.clear();
    }
    if (defer_clear_data_) {
      pending_clear_callbacks_.push_back(std::move(callback));
      return;
    }
    if (callback) {
      std::move(callback).Run();
    }
  }

  raw_ptr<FakeStorageArea> area_;
  FakeLocalStorageControl control_;
  FakeNetworkContext network_context_;
  int clear_data_call_count_ = 0;
  int clear_data_for_origin_call_count_ = 0;
  uint32_t last_remove_mask_ = 0;
  bool defer_clear_data_ = false;
  std::vector<base::OnceClosure> pending_clear_callbacks_;
  network::mojom::CookieDeletionFilterPtr last_cookie_filter_;
};

// Thread-safe in-memory Starboard storage backend for Evergreen-safe tests,
// sequence/thread-placement assertions, and deterministic failure injection.
class FakeStorageBackend {
 public:
  explicit FakeStorageBackend(
      scoped_refptr<base::SequencedTaskRunner> ui_runner)
      : ui_runner_(std::move(ui_runner)) {}

  StorageRecordCallbacks AsCallbacks() {
    StorageRecordCallbacks cb;
    cb.read = base::BindRepeating(&FakeStorageBackend::ReadRecord,
                                  base::Unretained(this));
    cb.write = base::BindRepeating(&FakeStorageBackend::WriteRecord,
                                   base::Unretained(this));
    cb.remove = base::BindRepeating(&FakeStorageBackend::RemoveRecord,
                                    base::Unretained(this));
    return cb;
  }

  void Seed(const std::string& name, const std::string& bytes) {
    base::AutoLock lock(lock_);
    records_[name] = bytes;
  }

  std::optional<std::string> Get(const std::string& name) const {
    base::AutoLock lock(lock_);
    auto it = records_.find(name);
    if (it == records_.end()) {
      return std::nullopt;
    }
    return it->second;
  }

  void set_fail_writes(bool fail) {
    base::AutoLock lock(lock_);
    fail_writes_ = fail;
  }

  void set_fail_next_writes(int count) {
    base::AutoLock lock(lock_);
    fail_next_writes_ = count;
  }

  void set_forced_read_error(std::optional<StorageRecordReadError> error) {
    base::AutoLock lock(lock_);
    forced_read_error_ = error;
  }

  void set_respect_max_bytes(bool respect) {
    base::AutoLock lock(lock_);
    respect_max_bytes_ = respect;
  }

  void set_on_write_observer(
      base::RepeatingCallback<void(const std::string&)> observer) {
    base::AutoLock lock(lock_);
    on_write_observer_ = std::move(observer);
  }

  void BlockNextWrite(base::WaitableEvent* started,
                      base::WaitableEvent* release) {
    base::AutoLock lock(lock_);
    next_write_started_ = started;
    next_write_release_ = release;
  }

  int write_calls() const {
    base::AutoLock lock(lock_);
    return write_calls_;
  }

  bool any_read_on_ui_sequence() const {
    base::AutoLock lock(lock_);
    return any_read_on_ui_sequence_;
  }

  bool any_op_on_ui_sequence() const {
    base::AutoLock lock(lock_);
    return any_op_on_ui_sequence_;
  }

  int op_count() const {
    base::AutoLock lock(lock_);
    return op_count_;
  }

  bool any_unsequenced_op() const {
    base::AutoLock lock(lock_);
    return any_unsequenced_op_;
  }

  bool all_ops_on_same_background_sequence() const {
    base::AutoLock lock(lock_);
    return op_count_ > 0 && !any_op_on_ui_sequence_ && !any_unsequenced_op_ &&
           !saw_different_storage_sequence_;
  }

 private:
  void RecordCallLocked(bool is_read) EXCLUSIVE_LOCKS_REQUIRED(lock_) {
    ++op_count_;
    const bool on_ui = ui_runner_->RunsTasksInCurrentSequence();
    if (is_read && on_ui) {
      any_read_on_ui_sequence_ = true;
    }
    if (on_ui) {
      any_op_on_ui_sequence_ = true;
      return;
    }
    if (!base::SequencedTaskRunner::HasCurrentDefault()) {
      any_unsequenced_op_ = true;
      return;
    }
    if (!first_storage_runner_) {
      first_storage_runner_ = base::SequencedTaskRunner::GetCurrentDefault();
    } else if (!first_storage_runner_->RunsTasksInCurrentSequence()) {
      saw_different_storage_sequence_ = true;
    }
  }

  base::expected<std::string, StorageRecordReadError> ReadRecord(
      const std::string& name,
      size_t max_bytes) {
    base::AutoLock lock(lock_);
    RecordCallLocked(/*is_read=*/true);
    if (forced_read_error_.has_value()) {
      return base::unexpected(*forced_read_error_);
    }
    auto it = records_.find(name);
    if (it == records_.end() || it->second.empty()) {
      return base::unexpected(StorageRecordReadError::kAbsentOrEmpty);
    }
    if (respect_max_bytes_ && it->second.size() > max_bytes) {
      return base::unexpected(StorageRecordReadError::kTooLarge);
    }
    return it->second;
  }

  bool WriteRecord(const std::string& name, const std::string& bytes) {
    base::WaitableEvent* started = nullptr;
    base::WaitableEvent* release = nullptr;
    base::RepeatingCallback<void(const std::string&)> observer;
    {
      base::AutoLock lock(lock_);
      started = next_write_started_;
      release = next_write_release_;
      next_write_started_ = nullptr;
      next_write_release_ = nullptr;
      observer = on_write_observer_;
    }
    if (started && release) {
      base::ScopedAllowBaseSyncPrimitivesForTesting allow_wait;
      started->Signal();
      release->Wait();
    }
    if (observer) {
      observer.Run(name);
    }
    base::AutoLock lock(lock_);
    RecordCallLocked(/*is_read=*/false);
    ++write_calls_;
    if (fail_next_writes_ > 0) {
      --fail_next_writes_;
      return false;
    }
    if (fail_writes_) {
      return false;
    }
    records_[name] = bytes;
    return true;
  }

  bool RemoveRecord(const std::string& name) {
    base::AutoLock lock(lock_);
    RecordCallLocked(/*is_read=*/false);
    return records_.erase(name) > 0;
  }

  scoped_refptr<base::SequencedTaskRunner> ui_runner_;
  mutable base::Lock lock_;
  std::map<std::string, std::string> records_ GUARDED_BY(lock_);
  bool fail_writes_ GUARDED_BY(lock_) = false;
  int fail_next_writes_ GUARDED_BY(lock_) = 0;
  std::optional<StorageRecordReadError> forced_read_error_ GUARDED_BY(lock_);
  bool respect_max_bytes_ GUARDED_BY(lock_) = true;
  base::RepeatingCallback<void(const std::string&)> on_write_observer_
      GUARDED_BY(lock_);
  raw_ptr<base::WaitableEvent> next_write_started_ GUARDED_BY(lock_) = nullptr;
  raw_ptr<base::WaitableEvent> next_write_release_ GUARDED_BY(lock_) = nullptr;
  int write_calls_ GUARDED_BY(lock_) = 0;
  int op_count_ GUARDED_BY(lock_) = 0;
  bool any_read_on_ui_sequence_ GUARDED_BY(lock_) = false;
  bool any_op_on_ui_sequence_ GUARDED_BY(lock_) = false;
  bool any_unsequenced_op_ GUARDED_BY(lock_) = false;
  bool saw_different_storage_sequence_ GUARDED_BY(lock_) = false;
  scoped_refptr<base::SequencedTaskRunner> first_storage_runner_
      GUARDED_BY(lock_);
};

}  // namespace

class LegacyStorageWriterTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(cache_dir_.CreateUniqueTempDir());
    ASSERT_TRUE(user_data_dir_.CreateUniqueTempDir());
    cache_override_.emplace(base::DIR_CACHE, cache_dir_.GetPath());
    user_data_override_.emplace(content::SHELL_DIR_USER_DATA,
                                user_data_dir_.GetPath());
    backend_ = std::make_unique<FakeStorageBackend>(
        base::SequencedTaskRunner::GetCurrentDefault());
    scoped_callbacks_.emplace(backend_->AsCallbacks());
  }

  void TearDown() override {
    env_.RunUntilIdle();
    scoped_callbacks_.reset();
    backend_.reset();
    user_data_override_.reset();
    cache_override_.reset();
  }

  // Reads a record from the active in-memory backend ("" if absent).
  std::string ReadRecordFile(const std::string& name) {
    return backend_->Get(name).value_or(std::string());
  }

  // Parses a record the way C25's MemoryStore::Initialize does: "SAV1" magic,
  // then cobalt.storage.Storage. Returns origin -> {key -> value}.
  std::map<std::string, std::map<std::string, std::string>> ParseRecord(
      const std::string& bytes,
      int* cookies = nullptr) {
    EXPECT_GE(bytes.size(), 4u);
    EXPECT_EQ("SAV1", bytes.substr(0, 4));
    cobalt::storage::Storage storage;
    EXPECT_TRUE(storage.ParseFromString(bytes.substr(4)));
    if (cookies) {
      *cookies = storage.cookies_size();
    }
    std::map<std::string, std::map<std::string, std::string>> out;
    for (const auto& ls : storage.local_storages()) {
      for (const auto& e : ls.local_storage_entries()) {
        out[ls.serialized_origin()][e.key()] = e.value();
      }
    }
    return out;
  }

  void WriteRecordFile(const std::string& name, const std::string& bytes) {
    backend_->Seed(name, bytes);
  }

  void BlockStorageWrites(const std::string& /*name*/) {
    backend_->set_fail_writes(true);
  }

  void UnblockStorageWrites(const std::string& /*name*/) {
    backend_->set_fail_writes(false);
  }

  base::FilePath DigestPath() {
    return user_data_dir_.GetPath().Append(kLegacyRecordDigestFileName);
  }

  // Runs reconcile and returns whether |done| ran before any timeout.
  bool Reconcile(FakeStorageArea* area,
                 const base::FilePath& digest_path,
                 ReconcileResult* out_result = nullptr) {
    FakeStoragePartition partition(area);
    bool done = false;
    ReconcileCredentialsFromLegacyRecord(
        PartitionGetter(&partition), kOrigin, "test", digest_path,
        base::BindOnce(
            [](bool* d, ReconcileResult* out, ReconcileResult result) {
              *d = true;
              if (out) {
                *out = std::move(result);
              }
            },
            &done, out_result));
    env_.RunUntilIdle();
    return done;
  }

  // Area as C27 has it before the re-upgrade: signed in, plus a cached access
  // token and an unrelated preference.
  void FillSignedInArea(FakeStorageArea* area) {
    area->data_[Latin1(kIds)] = Latin1("ids-c27");
    area->data_[Latin1(kLast)] = Latin1("last-c27");
    area->data_[Latin1(kCachedAccessTokensKey)] = Latin1("tokens");
    area->data_[Latin1(kOther)] = Latin1("pref");
  }

  std::optional<std::string> AreaValue(FakeStorageArea& area,
                                       const std::string& key) {
    auto it = area.data_.find(Latin1(key));
    if (it == area.data_.end()) {
      return std::nullopt;
    }
    return DecodeLocalStorageString(it->second);
  }

  const url::Origin kOrigin =
      url::Origin::Create(GURL("https://127.0.0.1:8443/tv/"));

  base::test::TaskEnvironment env_{
      base::test::TaskEnvironment::TimeSource::MOCK_TIME};
  base::ScopedTempDir cache_dir_;
  base::ScopedTempDir user_data_dir_;
  std::optional<base::ScopedPathOverride> cache_override_;
  std::optional<base::ScopedPathOverride> user_data_override_;
  std::unique_ptr<FakeStorageBackend> backend_;
  std::optional<ScopedStorageRecordCallbacksForTesting> scoped_callbacks_;
};

TEST_F(LegacyStorageWriterTest, DecodeLatin1) {
  EXPECT_EQ("ab", DecodeLocalStorageString({1, 'a', 'b'}));
  // Latin-1 bytes >= 0x80 must become valid UTF-8, not raw bytes.
  EXPECT_EQ("\xC3\xA9", DecodeLocalStorageString({1, 0xE9}));
  EXPECT_EQ("", DecodeLocalStorageString({1}));
}

TEST_F(LegacyStorageWriterTest, DecodeUtf16) {
  // U+20AC EURO SIGN, host (little) endian on x64.
  EXPECT_EQ("\xE2\x82\xAC", DecodeLocalStorageString({0, 0xAC, 0x20}));
  EXPECT_EQ("a\xE2\x82\xAC", DecodeLocalStorageString(Utf16(u"a\u20AC")));
}

TEST_F(LegacyStorageWriterTest, DecodeEmptyAndCorrupt) {
  EXPECT_EQ("", DecodeLocalStorageString({}));
  EXPECT_EQ(std::nullopt, DecodeLocalStorageString({0, 0x41}));  // Odd size.
  EXPECT_EQ(std::nullopt, DecodeLocalStorageString({7, 'x'}));   // Bad format.
}

TEST_F(LegacyStorageWriterTest, DecodeUnpairedSurrogateGivesValidUtf8) {
  std::optional<std::string> s =
      DecodeLocalStorageString(Utf16(std::u16string(1, char16_t{0xD800})));
  ASSERT_TRUE(s.has_value());
  EXPECT_EQ("\xEF\xBF\xBD", *s);  // U+FFFD replacement character.
}

TEST_F(LegacyStorageWriterTest, SerializeEmptyIsHeaderOnly) {
  EXPECT_EQ("SAV1", SerializeLegacyStorageRecord(kOrigin, {}));
}

TEST_F(LegacyStorageWriterTest, SerializeRoundTripsLikeC25) {
  std::map<std::string, std::string> entries = {{kIds, "{\"data\":1}"},
                                                {kLast, "{\"data\":2}"}};
  for (const char* url :
       {"https://www.youtube.com/tv", "https://127.0.0.1:8443/tv/"}) {
    url::Origin origin = url::Origin::Create(GURL(url));
    int cookies = -1;
    auto parsed =
        ParseRecord(SerializeLegacyStorageRecord(origin, entries), &cookies);
    EXPECT_EQ(0, cookies);
    ASSERT_EQ(1u, parsed.size());
    EXPECT_EQ(origin.Serialize(), parsed.begin()->first);
    EXPECT_EQ(entries, parsed.begin()->second);
  }
  EXPECT_EQ(
      "https://www.youtube.com",
      url::Origin::Create(GURL("https://www.youtube.com/tv")).Serialize());
  EXPECT_EQ("https://127.0.0.1:8443", kOrigin.Serialize());
}

TEST_F(LegacyStorageWriterTest, InitialSnapshotWritesOnlyAllowlistedKeys) {
  FakeStorageArea area;
  area.data_[Latin1(kIds)] = Latin1("ids-v1");
  area.data_[Latin1(kLast)] = Latin1("last-v1");
  area.data_[Latin1(kOther)] = Latin1("must-not-be-copied");
  area.data_[Latin1("unrelated")] = Latin1("x");

  LegacyStorageWriter writer(kOrigin, "test");
  writer.Start(area.BindNewRemote());
  env_.RunUntilIdle();

  auto parsed = ParseRecord(ReadRecordFile("test"));
  ASSERT_EQ(1u, parsed.size());
  EXPECT_EQ((std::map<std::string, std::string>{{kIds, "ids-v1"},
                                                {kLast, "last-v1"}}),
            parsed["https://127.0.0.1:8443"]);
}

TEST_F(LegacyStorageWriterTest, InitialSnapshotWithoutCredentialIsHeaderOnly) {
  FakeStorageArea area;
  area.data_[Latin1(kOther)] = Latin1("pref");

  LegacyStorageWriter writer(kOrigin, "test");
  writer.Start(area.BindNewRemote());
  env_.RunUntilIdle();

  EXPECT_EQ("SAV1", ReadRecordFile("test"));
}

TEST_F(LegacyStorageWriterTest, RewritesRecordOnCredentialChange) {
  FakeStorageArea area;
  area.data_[Latin1(kIds)] = Latin1("ids-v1");
  area.data_[Latin1(kLast)] = Latin1("last-v1");
  LegacyStorageWriter writer(kOrigin, "test");
  writer.Start(area.BindNewRemote());
  env_.RunUntilIdle();

  // A credential change is written after the coalescing delay, not before.
  area.SimulatePut(kIds, "ids-v2");
  env_.RunUntilIdle();
  EXPECT_EQ(
      "ids-v1",
      ParseRecord(ReadRecordFile("test"))["https://127.0.0.1:8443"][kIds]);
  env_.FastForwardBy(LegacyStorageWriter::kWriteDelay);
  env_.RunUntilIdle();
  EXPECT_EQ(
      "ids-v2",
      ParseRecord(ReadRecordFile("test"))["https://127.0.0.1:8443"][kIds]);

  // Non-Latin-1 values are converted to UTF-8.
  area.SimulatePut(Latin1(kLast), Utf16(u"last-\u20AC"));
  env_.FastForwardBy(LegacyStorageWriter::kWriteDelay);
  env_.RunUntilIdle();
  EXPECT_EQ(
      "last-\xE2\x82\xAC",
      ParseRecord(ReadRecordFile("test"))["https://127.0.0.1:8443"][kLast]);
}

TEST_F(LegacyStorageWriterTest, NonCredentialChangeDoesNotRewrite) {
  FakeStorageArea area;
  area.data_[Latin1(kIds)] = Latin1("ids-v1");
  LegacyStorageWriter writer(kOrigin, "test");
  writer.Start(area.BindNewRemote());
  env_.RunUntilIdle();
  const int get_all_after_start = area.get_all_count_;

  area.SimulatePut(kOther, "pref");
  env_.FastForwardBy(LegacyStorageWriter::kWriteDelay * 2);
  env_.RunUntilIdle();
  EXPECT_EQ(get_all_after_start, area.get_all_count_);
  auto parsed = ParseRecord(ReadRecordFile("test"));
  EXPECT_EQ((std::map<std::string, std::string>{{kIds, "ids-v1"}}),
            parsed["https://127.0.0.1:8443"]);
}

TEST_F(LegacyStorageWriterTest, SignOutWritesHeaderOnlyRecord) {
  FakeStorageArea area;
  area.data_[Latin1(kIds)] = Latin1("ids-v1");
  area.data_[Latin1(kLast)] = Latin1("last-v1");
  area.data_[Latin1(kOther)] = Latin1("pref");
  LegacyStorageWriter writer(kOrigin, "test");
  writer.Start(area.BindNewRemote());
  env_.RunUntilIdle();

  area.SimulateDelete(kIds);
  area.SimulateDelete(kLast);
  env_.FastForwardBy(LegacyStorageWriter::kWriteDelay);
  env_.RunUntilIdle();
  // Not deleted: a 0-byte/missing record would make C25 fall back to
  // ~/.starboard.storage.
  EXPECT_EQ("SAV1", ReadRecordFile("test"));
}

TEST_F(LegacyStorageWriterTest, ClearAllWritesHeaderOnlyRecord) {
  FakeStorageArea area;
  area.data_[Latin1(kIds)] = Latin1("ids-v1");
  LegacyStorageWriter writer(kOrigin, "test");
  writer.Start(area.BindNewRemote());
  env_.RunUntilIdle();

  area.SimulateDeleteAll();
  env_.FastForwardBy(LegacyStorageWriter::kWriteDelay);
  env_.RunUntilIdle();
  EXPECT_EQ("SAV1", ReadRecordFile("test"));
}

TEST_F(LegacyStorageWriterTest, DestructorFlushesPendingChange) {
  FakeStorageArea area;
  area.data_[Latin1(kIds)] = Latin1("ids-v1");
  auto writer = std::make_unique<LegacyStorageWriter>(kOrigin, "test");
  writer->Start(area.BindNewRemote());
  env_.RunUntilIdle();

  area.SimulatePut(kIds, "ids-v2");
  env_.RunUntilIdle();  // Event delivered; the write timer is still pending.
  writer.reset();
  env_.RunUntilIdle();
  EXPECT_EQ(
      "ids-v2",
      ParseRecord(ReadRecordFile("test"))["https://127.0.0.1:8443"][kIds]);
}

TEST_F(LegacyStorageWriterTest, CreateForInitialUrlDerivesOriginAndRecordName) {
  base::test::ScopedCommandLine command_line;
  command_line.GetProcessCommandLine()->AppendSwitchASCII(
      switches::kInitialURL, "https://127.0.0.1:8443/tv/?mode=check#frag");
  FakeStorageArea area;
  area.data_[Latin1(kIds)] = Latin1("ids-v1");
  area.data_[Latin1(kLast)] = Latin1("last-v1");
  FakeStoragePartition partition(&area);

  auto writer = LegacyStorageWriter::CreateForInitialUrl(&partition);
  ASSERT_TRUE(writer);
  env_.RunUntilIdle();

  ASSERT_TRUE(partition.control_.bound_key_.has_value());
  EXPECT_EQ(blink::StorageKey::CreateFirstParty(kOrigin),
            *partition.control_.bound_key_);
  // Record name = C25 GetApplicationKey:
  // base64url("https://127.0.0.1:8443/tv/") with query and ref stripped.
  const std::string name = "aHR0cHM6Ly8xMjcuMC4wLjE6ODQ0My90di8=";
  EXPECT_EQ(name, GetApplicationKey(GURL("https://127.0.0.1:8443/tv/?x=1#y")));
  auto parsed = ParseRecord(ReadRecordFile(name));
  EXPECT_EQ((std::map<std::string, std::string>{{kIds, "ids-v1"},
                                                {kLast, "last-v1"}}),
            parsed["https://127.0.0.1:8443"]);
}

TEST_F(LegacyStorageWriterTest, CreateForInitialUrlRejectsInvalidUrl) {
  base::test::ScopedCommandLine command_line;
  command_line.GetProcessCommandLine()->AppendSwitchASCII(switches::kInitialURL,
                                                          "not a url");
  FakeStorageArea area;
  FakeStoragePartition partition(&area);
  EXPECT_FALSE(LegacyStorageWriter::CreateForInitialUrl(&partition));
  EXPECT_FALSE(LegacyStorageWriter::CreateForInitialUrl(nullptr));
}

TEST_F(LegacyStorageWriterTest, EncodeRoundTripsThroughDecode) {
  for (const std::string s : {"", "ab", "\xC3\xA9", "a\xE2\x82\xAC"}) {
    EXPECT_EQ(s, DecodeLocalStorageString(EncodeLocalStorageString(s)));
  }
  EXPECT_EQ(Latin1("ab"), EncodeLocalStorageString("ab"));
  EXPECT_EQ(Utf16(u"a\u20AC"), EncodeLocalStorageString("a\xE2\x82\xAC"));
}

TEST_F(LegacyStorageWriterTest, ExtractCredentialEntriesFiltersOriginAndKeys) {
  cobalt::storage::Storage storage;
  auto add = [&](const std::string& origin, const std::string& key,
                 const std::string& value) {
    auto* ls = storage.add_local_storages();
    ls->set_serialized_origin(origin);
    auto* e = ls->add_local_storage_entries();
    e->set_key(key);
    e->set_value(value);
  };
  add("https://127.0.0.1:8443", kIds, "ids");
  add("https://127.0.0.1:8443", kOther, "pref");
  add("http://127.0.0.1:8443", kLast, "insecure");
  add("https://other.example", kLast, "other-origin");
  EXPECT_EQ((std::map<std::string, std::string>{{kIds, "ids"}}),
            ExtractLegacyCredentialEntries(kOrigin, storage));
}

TEST_F(LegacyStorageWriterTest, WriterStoresDigestOfEachRecord) {
  FakeStorageArea area;
  area.data_[Latin1(kIds)] = Latin1("ids-v1");
  LegacyStorageWriter writer(kOrigin, "test", DigestPath());
  writer.Start(area.BindNewRemote());
  env_.RunUntilIdle();

  std::string digest;
  ASSERT_TRUE(base::ReadFileToString(DigestPath(), &digest));
  EXPECT_EQ(ComputeLegacyRecordDigest(ReadRecordFile("test")), digest);
  EXPECT_EQ(64u, digest.size());

  area.SimulateDelete(kIds);
  env_.FastForwardBy(LegacyStorageWriter::kWriteDelay);
  env_.RunUntilIdle();
  ASSERT_TRUE(base::ReadFileToString(DigestPath(), &digest));
  EXPECT_EQ(ComputeLegacyRecordDigest("SAV1"), digest);
}

TEST_F(LegacyStorageWriterTest, ReconcileNoRecordLeavesStorageAlone) {
  FakeStorageArea area;
  FillSignedInArea(&area);
  EXPECT_TRUE(Reconcile(&area, DigestPath()));
  EXPECT_EQ(0, area.write_ops_);
}

TEST_F(LegacyStorageWriterTest, ReconcileUnchangedRecordLeavesStorageAlone) {
  // C27 relaunch with no C25 run in between: the record is C27's own.
  const std::string record = SerializeLegacyStorageRecord(
      kOrigin, {{kIds, "ids-c27"}, {kLast, "last-c27"}});
  WriteRecordFile("test", record);
  ASSERT_TRUE(base::CreateDirectory(DigestPath().DirName()));
  ASSERT_TRUE(base::WriteFile(DigestPath(), ComputeLegacyRecordDigest(record)));
  FakeStorageArea area;
  FillSignedInArea(&area);
  EXPECT_TRUE(Reconcile(&area, DigestPath()));
  EXPECT_EQ(0, area.write_ops_);
}

TEST_F(LegacyStorageWriterTest, ReconcileAdoptsC25SignOut) {
  // C27 wrote a signed-in record; C25 then signed out and rewrote it with
  // its full store (here: a cookie-free store without the credential keys).
  const std::string c27_record = SerializeLegacyStorageRecord(
      kOrigin, {{kIds, "ids-c27"}, {kLast, "last-c27"}});
  ASSERT_TRUE(base::CreateDirectory(DigestPath().DirName()));
  ASSERT_TRUE(
      base::WriteFile(DigestPath(), ComputeLegacyRecordDigest(c27_record)));
  WriteRecordFile("test",
                  SerializeLegacyStorageRecord(kOrigin, {{kOther, "c25"}}));
  FakeStorageArea area;
  FillSignedInArea(&area);

  EXPECT_TRUE(Reconcile(&area, DigestPath()));
  EXPECT_EQ(std::nullopt, AreaValue(area, kIds));
  EXPECT_EQ(std::nullopt, AreaValue(area, kLast));
  EXPECT_EQ(std::nullopt, AreaValue(area, kCachedAccessTokensKey));
  // Reconcile clears localStorage for the origin on identity removal.
  EXPECT_EQ(std::nullopt, AreaValue(area, kOther));
}

TEST_F(LegacyStorageWriterTest, ReconcileAdoptsC25HeaderOnlyRecord) {
  ASSERT_TRUE(base::CreateDirectory(DigestPath().DirName()));
  ASSERT_TRUE(base::WriteFile(DigestPath(), ComputeLegacyRecordDigest("x")));
  WriteRecordFile("test", "SAV1");
  FakeStorageArea area;
  FillSignedInArea(&area);
  EXPECT_TRUE(Reconcile(&area, DigestPath()));
  EXPECT_EQ(std::nullopt, AreaValue(area, kIds));
  EXPECT_EQ(std::nullopt, AreaValue(area, kLast));
}

TEST_F(LegacyStorageWriterTest, ReconcileAdoptsC25CredentialChange) {
  ASSERT_TRUE(base::CreateDirectory(DigestPath().DirName()));
  ASSERT_TRUE(base::WriteFile(DigestPath(), ComputeLegacyRecordDigest("x")));
  WriteRecordFile("test", SerializeLegacyStorageRecord(
                              kOrigin, {{kIds, "ids-c25-\xE2\x82\xAC"},
                                        {kLast, "last-c25"}}));
  FakeStorageArea area;
  FillSignedInArea(&area);
  EXPECT_TRUE(Reconcile(&area, DigestPath()));
  EXPECT_EQ("ids-c25-\xE2\x82\xAC", AreaValue(area, kIds));
  EXPECT_EQ("last-c25", AreaValue(area, kLast));
  EXPECT_EQ(std::nullopt, AreaValue(area, kCachedAccessTokensKey));
}

TEST_F(LegacyStorageWriterTest, ReconcileWithoutStoredDigestAdoptsRecord) {
  // E.g. the first C27 run died before its first record write.
  WriteRecordFile("test", SerializeLegacyStorageRecord(
                              kOrigin, {{kIds, "ids-c25"}, {kLast, "last"}}));
  FakeStorageArea area;
  FillSignedInArea(&area);
  EXPECT_TRUE(Reconcile(&area, DigestPath()));
  EXPECT_EQ("ids-c25", AreaValue(area, kIds));
}

TEST_F(LegacyStorageWriterTest, ReconcileCorruptRecordKeepsCredentials) {
  WriteRecordFile("test", "SAV1\xFF\xFF\xFF");
  FakeStorageArea area;
  FillSignedInArea(&area);
  EXPECT_TRUE(Reconcile(&area, DigestPath()));
  EXPECT_EQ(0, area.write_ops_);
  WriteRecordFile("test", "NOPE");
  EXPECT_TRUE(Reconcile(&area, DigestPath()));
  EXPECT_EQ(0, area.write_ops_);
}

// --- TDD tests for High & Medium rollback security findings ---

// Client-local Account Lock PIN, Parent Code,
// Restricted Mode, Advisory Ratings, and Kids safety keys must survive
// rollback so PIN-protected adult accounts do not unlock.
TEST_F(LegacyStorageWriterTest, MirrorsPinAndParentalControlKeys) {
  const std::map<std::string, std::string> security_keys = {
      {kIds, R"({"data":{"account-a":{"refreshToken":"tok-a"}}})"},
      {kLast, R"({"data":{"accountId":"account-a"}})"},
      {"yt.leanback.default::ACCOUNT_CODE", R"({"data":{"account-a":"1234"}})"},
      {"yt.leanback.default::PARENT_CODE", R"({"data":"5678"})"},
      {"yt.leanback.default::pin_code_rate_limit", R"({"data":{"c":2}})"},
      {"yt.leanback.default::safe-mode-enabled", R"({"data":true})"},
      {"yt.leanback.default::ADVISORY_RATING_RESTRICTIONS", R"({"data":"PG"})"},
      {"yt.leanback.default::PRE_APP_USER_SETTING_FOR_LIVING_ROOM",
       R"({"data":false})"},
      {"yt.leanback.default::sandboxed-visitor-id", R"({"data":"vis-kids"})"},
      {"yt.leanback.default::kids-signed-out-experience-enabled",
       R"({"data":true})"},
      {"yt.leanback.default::KIDS_CORPUS_PREFERENCE", R"({"data":"older"})"},
      {"yt.leanback.default::KIDS_SEARCH", R"({"data":false})"},
      {"yt.leanback.default::KIDS_PROFILE_PIN", R"({"data":"9012"})"},
  };
  FakeStorageArea area;
  for (const auto& [k, v] : security_keys) {
    area.data_[Latin1(k)] = Latin1(v);
  }
  area.data_[Latin1(kOther)] = Latin1("must-not-be-copied");

  LegacyStorageWriter writer(kOrigin, "test");
  writer.Start(area.BindNewRemote());
  env_.RunUntilIdle();

  auto parsed = ParseRecord(ReadRecordFile("test"));
  EXPECT_EQ(security_keys, parsed[kOrigin.Serialize()]);
}

// Reconcile must adopt PIN updates and delete cleared
// PIN/parental keys (e.g. after C25 Reset App or PIN change) so stale C27
// PARENT_CODE does not lock out a different user.
TEST_F(LegacyStorageWriterTest, ReconcileUpdatesAndDeletesPinKeys) {
  constexpr char kAccountCode[] = "yt.leanback.default::ACCOUNT_CODE";
  constexpr char kParentCode[] = "yt.leanback.default::PARENT_CODE";

  ASSERT_TRUE(base::CreateDirectory(DigestPath().DirName()));
  ASSERT_TRUE(base::WriteFile(DigestPath(), ComputeLegacyRecordDigest("old")));
  WriteRecordFile(
      "test",
      SerializeLegacyStorageRecord(
          kOrigin, {{kIds, "ids-c25"},
                    {kLast, "last-c25"},
                    {kAccountCode, R"({"data":{"account-a":"9999"}})"}}));

  FakeStorageArea area;
  FillSignedInArea(&area);
  area.data_[Latin1(kAccountCode)] = Latin1(R"({"data":{"account-a":"1111"}})");
  area.data_[Latin1(kParentCode)] = Latin1(R"({"data":"2222"})");

  EXPECT_TRUE(Reconcile(&area, DigestPath()));
  EXPECT_EQ(R"({"data":{"account-a":"9999"}})", AreaValue(area, kAccountCode));
  EXPECT_EQ(std::nullopt, AreaValue(area, kParentCode));
}

// Sibling Cobalt Living Room apps (YouTube TV, Kids, Music,
// Preview) use distinct namespaces and must be mirrored while untrusted
// namespaces stay excluded.
TEST_F(LegacyStorageWriterTest, MirrorsSiblingLivingRoomAppNamespaces) {
  const std::map<std::string, std::string> expected = {
      {"yt.tv.upg::available-identities", "upg-ids"},
      {"yt.tv.upg::last-identity-used", "upg-last"},
      {"yt.tv.upg::family_gate_toggle", "true"},
      {"yt.tv.upg::client-settings", R"({"UNPLUGGED_FILTER_MODE_MENU":1})"},
      {"yt.tv.simply::available-identities", "kids-ids"},
      {"yt.tv.simply::last-identity-used", "kids-last"},
      {"yt.tv.audio::available-identities", "music-ids"},
      {"yt.tv.audio::last-identity-used", "music-last"},
      {"yt.tv.preview::available-identities", "preview-ids"},
  };
  FakeStorageArea area;
  for (const auto& [k, v] : expected) {
    area.data_[Latin1(k)] = Latin1(v);
  }
  area.data_[Latin1("evil.other::available-identities")] = Latin1("untrusted");
  area.data_[Latin1("yt.tv.simply::client-settings")] = Latin1("not-upg");

  LegacyStorageWriter writer(kOrigin, "test");
  writer.Start(area.BindNewRemote());
  env_.RunUntilIdle();

  auto parsed = ParseRecord(ReadRecordFile("test"));
  EXPECT_EQ(expected, parsed[kOrigin.Serialize()]);
}

// Reconcile on C25 sign-out must delete sibling-app credentials
// and cached access tokens so signed-out accounts do not resurrect.
TEST_F(LegacyStorageWriterTest, ReconcileAdoptsSiblingAppSignOut) {
  ASSERT_TRUE(base::CreateDirectory(DigestPath().DirName()));
  ASSERT_TRUE(base::WriteFile(DigestPath(), ComputeLegacyRecordDigest("old")));
  WriteRecordFile("test", "SAV1");

  FakeStorageArea area;
  area.data_[Latin1("yt.tv.upg::available-identities")] = Latin1("upg-ids");
  area.data_[Latin1("yt.tv.upg::last-identity-used")] = Latin1("upg-last");
  area.data_[Latin1("yt.tv.upg::cached-access-tokens")] = Latin1("upg-tok");
  area.data_[Latin1("yt.tv.simply::available-identities")] = Latin1("kids-ids");

  EXPECT_TRUE(Reconcile(&area, DigestPath()));
  EXPECT_EQ(std::nullopt, AreaValue(area, "yt.tv.upg::available-identities"));
  EXPECT_EQ(std::nullopt, AreaValue(area, "yt.tv.upg::last-identity-used"));
  EXPECT_EQ(std::nullopt, AreaValue(area, "yt.tv.upg::cached-access-tokens"));
  EXPECT_EQ(std::nullopt,
            AreaValue(area, "yt.tv.simply::available-identities"));
}

// Removing or switching an identity in C25 must
// clear C27 cookies (including .youtube.com domain cookies, not host-only),
// caches, Service Workers, IndexedDB, localStorage, and the HTTP cache.
TEST_F(LegacyStorageWriterTest,
       ReconcileClearsOriginDataAndHttpCacheOnIdentityRemoval) {
  const url::Origin yt_origin =
      url::Origin::Create(GURL("https://www.youtube.com/tv"));
  ASSERT_TRUE(base::CreateDirectory(DigestPath().DirName()));
  ASSERT_TRUE(base::WriteFile(DigestPath(), ComputeLegacyRecordDigest("old")));
  WriteRecordFile("test", "SAV1");

  FakeStorageArea area;
  area.data_[Latin1(kIds)] =
      Latin1(R"({"data":{"account-a":{"refreshToken":"tok-a"}}})");
  area.data_[Latin1(kLast)] = Latin1(R"({"data":{"accountId":"account-a"}})");
  area.data_[Latin1("yt.leanback.default::recent-searches")] =
      Latin1(R"(["private query"])");
  area.data_[Latin1(kOther)] = Latin1("stale-pref");

  FakeStoragePartition partition(&area);
  bool done = false;
  ReconcileCredentialsFromLegacyRecord(
      PartitionGetter(&partition), yt_origin, "test", DigestPath(),
      base::BindOnce([](bool* d, ReconcileResult) { *d = true; }, &done));
  env_.RunUntilIdle();

  ASSERT_TRUE(done);
  // Must use the 9-arg ClearData overload with including_domains rather than
  // host-only ClearDataForOrigin (which skips .youtube.com domain cookies).
  EXPECT_EQ(0, partition.clear_data_for_origin_call_count_);
  EXPECT_EQ(1, partition.clear_data_call_count_);
  constexpr uint32_t kRequiredMask =
      content::StoragePartition::REMOVE_DATA_MASK_COOKIES |
      content::StoragePartition::REMOVE_DATA_MASK_LOCAL_STORAGE |
      content::StoragePartition::REMOVE_DATA_MASK_INDEXEDDB |
      content::StoragePartition::REMOVE_DATA_MASK_SERVICE_WORKERS |
      content::StoragePartition::REMOVE_DATA_MASK_CACHE_STORAGE;
  EXPECT_EQ(kRequiredMask, partition.last_remove_mask_ & kRequiredMask);
  ASSERT_TRUE(partition.last_cookie_filter_);
  ASSERT_TRUE(partition.last_cookie_filter_->including_domains.has_value());
  EXPECT_THAT(*partition.last_cookie_filter_->including_domains,
              testing::Contains("youtube.com"));
  EXPECT_EQ(1, partition.network_context_.clear_http_cache_count_);
  EXPECT_EQ(std::nullopt,
            AreaValue(area, "yt.leanback.default::recent-searches"));
}

// Keep warm C27 caches when C25 kept the exact same
// account identity (e.g., digest changed only due to C25 cookies/prefs).
TEST_F(LegacyStorageWriterTest,
       ReconcileSkipsOriginClearWhenSameIdentityUnchanged) {
  const url::Origin yt_origin =
      url::Origin::Create(GURL("https://www.youtube.com/tv"));
  const std::string ids_json =
      R"({"data":{"account-a":{"refreshToken":"tok-a"}}})";
  const std::string last_json = R"({"data":{"accountId":"account-a"}})";

  ASSERT_TRUE(base::CreateDirectory(DigestPath().DirName()));
  ASSERT_TRUE(base::WriteFile(DigestPath(), ComputeLegacyRecordDigest("old")));
  WriteRecordFile(
      "test",
      SerializeLegacyStorageRecord(
          yt_origin, {{kIds, ids_json}, {kLast, last_json}, {kOther, "c25"}}));

  FakeStorageArea area;
  area.data_[Latin1(kIds)] = Latin1(ids_json);
  area.data_[Latin1(kLast)] = Latin1(last_json);
  area.data_[Latin1(kOther)] = Latin1("keep-pref");

  FakeStoragePartition partition(&area);
  bool done = false;
  ReconcileCredentialsFromLegacyRecord(
      PartitionGetter(&partition), yt_origin, "test", DigestPath(),
      base::BindOnce([](bool* d, ReconcileResult) { *d = true; }, &done));
  env_.RunUntilIdle();

  ASSERT_TRUE(done);
  EXPECT_EQ(0, partition.clear_data_call_count_);
  EXPECT_EQ(0, partition.clear_data_for_origin_call_count_);
  EXPECT_EQ(0, partition.network_context_.clear_http_cache_count_);
  EXPECT_EQ("keep-pref", AreaValue(area, kOther));
}

// Colocate legacy_record_sha256.txt inside
// SHELL_DIR_USER_DATA (.cobalt_files/<key>/) rather than volatile DIR_CACHE so
// marker lifetime stays atomically tied to the C27 profile.
TEST_F(LegacyStorageWriterTest, DigestPathLivesInShellUserDataNotCache) {
  base::ScopedTempDir cache_dir;
  base::ScopedTempDir user_data_dir;
  ASSERT_TRUE(cache_dir.CreateUniqueTempDir());
  ASSERT_TRUE(user_data_dir.CreateUniqueTempDir());
  base::ScopedPathOverride cache_override(base::DIR_CACHE, cache_dir.GetPath());
  base::ScopedPathOverride user_data_override(content::SHELL_DIR_USER_DATA,
                                              user_data_dir.GetPath());

  const base::FilePath digest_path = GetLegacyRecordDigestPath();
  EXPECT_EQ(user_data_dir.GetPath(), digest_path.DirName());
  EXPECT_NE(cache_dir.GetPath(), digest_path.DirName());
  EXPECT_EQ(kLegacyRecordDigestFileName, digest_path.BaseName().value());
}

// Destructor must flush a pending sign-out even after the
// debounce timer has fired and the re-snapshot GetAll IPC is still in flight.
TEST_F(LegacyStorageWriterTest,
       DestructorFlushesPendingSignOutWhileGetAllIsInFlight) {
  FakeStorageArea area;
  area.data_[Latin1(kIds)] = Latin1("ids-v1");
  auto writer = std::make_unique<LegacyStorageWriter>(kOrigin, "test");
  writer->Start(area.BindNewRemote());
  env_.RunUntilIdle();
  ASSERT_EQ("ids-v1",
            ParseRecord(ReadRecordFile("test"))[kOrigin.Serialize()][kIds]);

  // Next GetAll stays in flight when the debounce timer expires.
  area.defer_get_all_ = true;
  area.SimulateDelete(kIds);
  env_.FastForwardBy(LegacyStorageWriter::kWriteDelay);
  env_.RunUntilIdle();
  ASSERT_EQ(1u, area.pending_get_all_callbacks_.size());

  // Shutdown arrives before the Storage Service replies to GetAll.
  writer.reset();
  env_.RunUntilIdle();
  EXPECT_EQ("SAV1", ReadRecordFile("test"));
}

// After a StorageArea / observer Mojo disconnect (such as
// LevelDB DeleteAndRecreateDatabase on ENOSPC), LegacyStorageWriter must
// rebind via LocalStorageControl and mirror subsequent sign-outs.
TEST_F(LegacyStorageWriterTest,
       RebindsAndMirrorsSignOutAfterStorageAreaDisconnect) {
  base::test::ScopedCommandLine command_line;
  const std::string url = "https://127.0.0.1:8443/tv/";
  command_line.GetProcessCommandLine()->AppendSwitchASCII(switches::kInitialURL,
                                                          url);
  const std::string name = GetApplicationKey(GURL(url));

  FakeStorageArea area;
  area.data_[Latin1(kIds)] = Latin1("ids-v1");
  FakeStoragePartition partition(&area);
  auto writer = LegacyStorageWriter::CreateForInitialUrl(&partition);
  ASSERT_TRUE(writer);
  env_.RunUntilIdle();
  ASSERT_EQ(1, partition.control_.bind_count_);
  ASSERT_EQ("ids-v1",
            ParseRecord(ReadRecordFile(name))[kOrigin.Serialize()][kIds]);

  // Simulate LocalStorageImpl::PurgeAllStorageAreas() severing both pipes.
  area.SimulateDisconnect();
  env_.FastForwardBy(base::Seconds(1));
  env_.RunUntilIdle();

  EXPECT_GE(partition.control_.bind_count_, 2);
  ASSERT_TRUE(area.has_observer());

  area.SimulateDelete(kIds);
  env_.FastForwardBy(LegacyStorageWriter::kWriteDelay);
  env_.RunUntilIdle();
  EXPECT_EQ("SAV1", ReadRecordFile(name));
}

// A failed disk write during sign-out must NOT mark
// last_written_ as committed; retries must persist "SAV1" once writes recover.
TEST_F(LegacyStorageWriterTest, RetriesSignOutAfterTransientWriteFailure) {
  FakeStorageArea area;
  area.data_[Latin1(kIds)] = Latin1("ids-v1");
  auto writer = std::make_unique<LegacyStorageWriter>(kOrigin, "test");
  writer->Start(area.BindNewRemote());
  env_.RunUntilIdle();
  ASSERT_EQ("ids-v1",
            ParseRecord(ReadRecordFile("test"))[kOrigin.Serialize()][kIds]);

  // Transient failure blocks .storage.temp creation during first sign-out.
  BlockStorageWrites("test");
  area.SimulateDelete(kIds);
  env_.FastForwardBy(LegacyStorageWriter::kWriteDelay);
  env_.RunUntilIdle();

  // Disk recovers; a subsequent Reset App / shutdown must retry and succeed.
  UnblockStorageWrites("test");
  area.SimulateDeleteAll();
  env_.FastForwardBy(LegacyStorageWriter::kWriteDelay * 4);
  writer.reset();
  env_.RunUntilIdle();

  EXPECT_EQ("SAV1", ReadRecordFile("test"));
}

// Payload size must be capped for 1 MB flash partitions, and
// capping must never write unlocked credentials without their PIN keys.
TEST_F(LegacyStorageWriterTest,
       CapsOversizedPayloadAndNeverWritesUnlockedTokensWithoutPin) {
  constexpr char kAccountCode[] = "yt.leanback.default::ACCOUNT_CODE";
  FakeStorageArea area;
  area.data_[Latin1(kIds)] = Latin1(std::string(64 * 1024, 'a'));
  area.data_[Latin1(kAccountCode)] = Latin1(R"({"data":{"account-a":"1234"}})");

  LegacyStorageWriter writer(kOrigin, "test");
  writer.Start(area.BindNewRemote());
  env_.RunUntilIdle();

  const std::string bytes = ReadRecordFile("test");
  EXPECT_LE(bytes.size(), 32u * 1024u);
  if (bytes.size() > 4u) {
    auto parsed = ParseRecord(bytes);
    const auto& origin_entries = parsed[kOrigin.Serialize()];
    if (origin_entries.count(kIds)) {
      EXPECT_TRUE(origin_entries.count(kAccountCode))
          << "Must never write unlocked credentials when PIN key was dropped.";
    }
  }
}

// When 0 free blocks prevent creating .storage.temp during
// sign-out, LegacyStorageWriter must unlink/clear the old .storage record so
// User A's refresh tokens do not remain stranded on disk.
TEST_F(LegacyStorageWriterTest,
       SignOutClearsOnDiskTokensWhenTempFileCannotBeCreated) {
  FakeStorageArea area;
  area.data_[Latin1(kIds)] = Latin1("ids-v1");
  LegacyStorageWriter writer(kOrigin, "test", DigestPath());
  writer.Start(area.BindNewRemote());
  env_.RunUntilIdle();
  ASSERT_EQ("ids-v1",
            ParseRecord(ReadRecordFile("test"))[kOrigin.Serialize()][kIds]);

  BlockStorageWrites("test");
  area.SimulateDelete(kIds);
  env_.FastForwardBy(LegacyStorageWriter::kWriteDelay);
  env_.RunUntilIdle();
  UnblockStorageWrites("test");

  const std::string remaining = ReadRecordFile("test");
  EXPECT_EQ(std::string::npos, remaining.find("ids-v1"))
      << "Old refresh tokens remained on disk after ENOSPC sign-out.";
}

// When digest_path exists (proving rollback mirroring previously managed
// .storage) and .storage is missing/empty, Reconcile must fail closed and clear
// C27 credentials rather than resurrecting User A.
TEST_F(LegacyStorageWriterTest,
       DigestPresentWithMissingRecordFailsClosedAndClearsC27) {
  ASSERT_TRUE(base::CreateDirectory(DigestPath().DirName()));
  ASSERT_TRUE(
      base::WriteFile(DigestPath(), ComputeLegacyRecordDigest("prior-c27")));
  // .starboard.test.storage is absent (e.g., deleted by ENOSPC fallback).
  FakeStorageArea area;
  FillSignedInArea(&area);

  EXPECT_TRUE(Reconcile(&area, DigestPath()));
  EXPECT_EQ(std::nullopt, AreaValue(area, kIds));
  EXPECT_EQ(std::nullopt, AreaValue(area, kLast));
  EXPECT_EQ(std::nullopt, AreaValue(area, kCachedAccessTokensKey));
}

// Pure in-place upgrade from a prior C27 build (no digest file AND no .storage
// record) must keep C27's signed-in user intact.
TEST_F(LegacyStorageWriterTest,
       InPlaceUpgradeWithoutDigestOrRecordKeepsC27User) {
  FakeStorageArea area;
  FillSignedInArea(&area);

  EXPECT_TRUE(Reconcile(&area, DigestPath()));
  EXPECT_EQ(0, area.write_ops_);
  EXPECT_EQ("ids-c27", AreaValue(area, kIds));
  EXPECT_EQ("last-c27", AreaValue(area, kLast));
}

#if !BUILDFLAG(IS_COBALT_HERMETIC_BUILD)
// .starboard.<key>.storage must be created with
// owner-only 0600 permissions and leave no lingering .temp file.
TEST_F(LegacyStorageWriterTest, RecordFileUsesOwnerOnlyPermissions) {
  base::ScopedTempDir home;
  ASSERT_TRUE(home.CreateUniqueTempDir());
  base::ScopedEnvironmentVariableOverride home_override("HOME",
                                                        home.GetPath().value());
  scoped_callbacks_.reset();

  FakeStorageArea area;
  area.data_[Latin1(kIds)] = Latin1("ids-v1");
  LegacyStorageWriter writer(kOrigin, "test");
  writer.Start(area.BindNewRemote());
  env_.RunUntilIdle();

  const base::FilePath record_path =
      home.GetPath().Append(".starboard.test.storage");
  const base::FilePath temp_path =
      home.GetPath().Append(".starboard.test.storage.temp");
  struct stat st = {};
  ASSERT_EQ(0, stat(record_path.value().c_str(), &st));
  EXPECT_EQ(static_cast<mode_t>(0600), st.st_mode & 0777);
  EXPECT_FALSE(base::PathExists(temp_path));
}

// Real-storage smoke check: blocking .storage.temp creation on sign-out
// removes the prior record file instead of leaving old refresh tokens on disk.
TEST_F(LegacyStorageWriterTest,
       RealStorageSignOutClearsOnDiskTokensWhenTempFileCannotBeCreated) {
  base::ScopedTempDir home;
  ASSERT_TRUE(home.CreateUniqueTempDir());
  base::ScopedEnvironmentVariableOverride home_override("HOME",
                                                        home.GetPath().value());
  scoped_callbacks_.reset();

  FakeStorageArea area;
  area.data_[Latin1(kIds)] = Latin1("ids-v1");
  LegacyStorageWriter writer(kOrigin, "test", DigestPath());
  writer.Start(area.BindNewRemote());
  env_.RunUntilIdle();

  const base::FilePath record_path =
      home.GetPath().Append(".starboard.test.storage");
  const base::FilePath temp_path =
      home.GetPath().Append(".starboard.test.storage.temp");
  ASSERT_TRUE(base::CreateDirectory(temp_path));
  ASSERT_TRUE(base::WriteFile(temp_path.Append("blocker"), "x"));

  area.SimulateDelete(kIds);
  env_.FastForwardBy(LegacyStorageWriter::kWriteDelay);
  env_.RunUntilIdle();
  ASSERT_TRUE(base::DeletePathRecursively(temp_path));

  std::string remaining;
  base::ReadFileToString(record_path, &remaining);
  EXPECT_EQ(std::string::npos, remaining.find("ids-v1"));
  std::string digest;
  ASSERT_TRUE(base::ReadFileToString(DigestPath(), &digest));
  EXPECT_EQ(kDeletedRecordDigestSentinel, digest);
}
#endif  // !BUILDFLAG(IS_COBALT_HERMETIC_BUILD)

// blink::CachedStorageArea::UnpackSource() splits
// StorageArea Put()/Delete() source strings on "\n" and indexes result[1]
// with a release CHECK_LT. Every reconcile source string must contain "\n".
TEST_F(LegacyStorageWriterTest, ReconcileSourceContainsNewlineForBlinkUnpack) {
  ASSERT_TRUE(base::CreateDirectory(DigestPath().DirName()));
  ASSERT_TRUE(base::WriteFile(DigestPath(), ComputeLegacyRecordDigest("old")));
  WriteRecordFile("test", SerializeLegacyStorageRecord(
                              kOrigin, {{kIds, "ids-c25"}, {kLast, "last"}}));

  FakeStorageArea area;
  FillSignedInArea(&area);
  ASSERT_TRUE(Reconcile(&area, DigestPath()));
  ASSERT_FALSE(area.write_sources_.empty());
  for (const std::string& source : area.write_sources_) {
    EXPECT_EQ(1, std::count(source.begin(), source.end(), '\n'))
        << "Invalid StorageArea source for Blink UnpackSource: " << source;
  }
}

// Reconcile must flush LocalStorageControl before
// completing so a crash within LevelDB's ~5 s commit delay does not resurrect
// a signed-out account when LegacyStorageWriter updates the digest.
TEST_F(LegacyStorageWriterTest, ReconcileFlushesLocalStorageBeforeCompleting) {
  ASSERT_TRUE(base::CreateDirectory(DigestPath().DirName()));
  ASSERT_TRUE(base::WriteFile(DigestPath(), ComputeLegacyRecordDigest("old")));
  WriteRecordFile("test", "SAV1");

  FakeStorageArea area;
  FillSignedInArea(&area);
  FakeStoragePartition partition(&area);
  bool done = false;
  ReconcileCredentialsFromLegacyRecord(
      PartitionGetter(&partition), kOrigin, "test", DigestPath(),
      base::BindOnce([](bool* d, ReconcileResult) { *d = true; }, &done));
  env_.RunUntilIdle();

  ASSERT_TRUE(done);
  EXPECT_GE(partition.control_.flush_count_, 1)
      << "Reconcile must call LocalStorageControl::Flush() before finishing.";
}

// Shutting down before Start()'s initial GetAll snapshot
// completes must not flush a partial/empty entries_ map and wipe an existing
// signed-in C25 record on disk.
TEST_F(LegacyStorageWriterTest,
       DestructorBeforeInitialSnapshotDoesNotOverwriteRecord) {
  WriteRecordFile("test", SerializeLegacyStorageRecord(
                              kOrigin, {{kIds, "ids-v1"}, {kLast, "last-v1"}}));

  FakeStorageArea area;
  area.data_[Latin1(kIds)] = Latin1("ids-v1");
  area.data_[Latin1(kLast)] = Latin1("last-v1");
  area.defer_get_all_ = true;

  auto writer = std::make_unique<LegacyStorageWriter>(kOrigin, "test");
  writer->Start(area.BindNewRemote());
  env_.RunUntilIdle();
  ASSERT_EQ(1u, area.pending_get_all_callbacks_.size());

  // Observer delivers a partial key change before the initial snapshot arrives.
  area.SimulatePut(kLast, "last-v2");
  env_.RunUntilIdle();
  writer.reset();
  env_.RunUntilIdle();

  auto parsed = ParseRecord(ReadRecordFile("test"));
  EXPECT_EQ("ids-v1", parsed[kOrigin.Serialize()][kIds])
      << "Pre-snapshot destructor flush must not wipe existing credentials.";
}

// ReadLegacyRecordBytes() must enforce an upper read size
// cap before allocating and parsing multi-megabyte records on constrained TVs.
TEST_F(LegacyStorageWriterTest, ReconcileRejectsOversizedRecordAboveReadCap) {
  ASSERT_TRUE(base::CreateDirectory(DigestPath().DirName()));
  ASSERT_TRUE(base::WriteFile(DigestPath(), ComputeLegacyRecordDigest("old")));
  const std::string oversized_record = SerializeLegacyStorageRecord(
      kOrigin, {{kIds, "ids-c25"}, {kOther, std::string(1536 * 1024, 'x')}});
  ASSERT_GT(oversized_record.size(), 1024u * 1024u);
  WriteRecordFile("test", oversized_record);

  FakeStorageArea area;
  FillSignedInArea(&area);
  EXPECT_TRUE(Reconcile(&area, DigestPath()));
  EXPECT_EQ(0, area.write_ops_)
      << "Oversized (>1 MiB) legacy record must be rejected before parsing.";
}

// Steady-state launches with unchanged credentials must skip
// rewriting .storage when seeded with the verified on-disk digest, avoiding
// redundant boot reads, flash wear, and the unlink+rename window.
TEST_F(LegacyStorageWriterTest,
       StartupSkipsRewriteWhenOnDiskRecordMatchesDigest) {
  const std::string record = SerializeLegacyStorageRecord(
      kOrigin, {{kIds, "ids-v1"}, {kLast, "last-v1"}});
  const std::string digest = ComputeLegacyRecordDigest(record);
  WriteRecordFile("test", record);
  ASSERT_TRUE(base::WriteFile(DigestPath(), digest));

  FakeStorageArea area;
  area.data_[Latin1(kIds)] = Latin1("ids-v1");
  area.data_[Latin1(kLast)] = Latin1("last-v1");
  LegacyStorageWriter writer(kOrigin, "test", DigestPath(), digest);
  writer.Start(area.BindNewRemote());
  env_.RunUntilIdle();

  EXPECT_EQ(0, backend_->write_calls())
      << "Steady-state startup rewrote .storage even though digest matched.";
}

TEST_F(LegacyStorageWriterTest,
       MigrationHandsVerifiedDigestToWriterWithZeroWrites) {
  base::test::ScopedCommandLine command_line;
  const GURL url("https://127.0.0.1:8443/tv/");
  command_line.GetProcessCommandLine()->AppendSwitchASCII(switches::kInitialURL,
                                                          url.spec());
  const std::string key = GetApplicationKey(url);
  const std::string record = SerializeLegacyStorageRecord(
      kOrigin, {{kIds, "ids-v1"}, {kLast, "last-v1"}});
  const std::string digest = ComputeLegacyRecordDigest(record);
  backend_->Seed(key, record);
  ASSERT_TRUE(base::WriteFile(
      user_data_dir_.GetPath().Append(kMigrationSentinelFileName), "0-0-0"));
  ASSERT_TRUE(base::WriteFile(DigestPath(), digest));
  // Pre-seed the cleanup manifest so steady-state manifest check also writes
  // nothing.
  EnsureCleanupManifestWritten(url.spec());
  const int writes_before = backend_->write_calls();

  FakeStorageArea area;
  area.data_[Latin1(kIds)] = Latin1("ids-v1");
  area.data_[Latin1(kLast)] = Latin1("last-v1");
  FakeStoragePartition partition(&area);
  std::optional<ReconcileResult> reconcile_result;
  MigrationManager::RunMigration(
      PartitionGetter(&partition),
      base::BindOnce([](std::optional<ReconcileResult>* out,
                        ReconcileResult result) { *out = std::move(result); },
                     &reconcile_result));
  env_.RunUntilIdle();
  ASSERT_TRUE(reconcile_result.has_value());
  ASSERT_TRUE(reconcile_result->ok);
  EXPECT_EQ(digest, reconcile_result->verified_on_disk_digest);

  auto writer =
      LegacyStorageWriter::CreateForInitialUrl(&partition, *reconcile_result);
  ASSERT_TRUE(writer);
  env_.RunUntilIdle();

  EXPECT_EQ(writes_before, backend_->write_calls());
}

// StorageRecordCallbacks keeps
// LegacyStorageWriter hermetic without touching $HOME/.starboard.*.storage.
TEST_F(LegacyStorageWriterTest, StorageCallbackSeamIsolatesFromHostFilesystem) {
  base::ScopedTempDir home;
  ASSERT_TRUE(home.CreateUniqueTempDir());
  base::ScopedEnvironmentVariableOverride home_override("HOME",
                                                        home.GetPath().value());
  FakeStorageArea area;
  area.data_[Latin1(kIds)] = Latin1("ids-v1");
  LegacyStorageWriter writer(kOrigin, "test");
  writer.Start(area.BindNewRemote());
  env_.RunUntilIdle();

  ASSERT_TRUE(backend_->Get("test").has_value());
  EXPECT_EQ("ids-v1",
            ParseRecord(*backend_->Get("test"))[kOrigin.Serialize()][kIds]);
  EXPECT_FALSE(
      base::PathExists(home.GetPath().Append(".starboard.test.storage")));
}

// ReconcileCredentialsFromLegacyRecord() must offload legacy
// storage reads off the browser UI thread onto a MayBlock sequence.
TEST_F(LegacyStorageWriterTest, ReconcileReadsLegacyStorageOffUiThread) {
  backend_->Seed("test",
                 SerializeLegacyStorageRecord(
                     kOrigin, {{kIds, "ids-c25"}, {kLast, "last-c25"}}));
  ASSERT_TRUE(base::WriteFile(DigestPath(), ComputeLegacyRecordDigest("old")));

  FakeStorageArea area;
  FillSignedInArea(&area);
  ASSERT_TRUE(Reconcile(&area, DigestPath()));
  EXPECT_FALSE(backend_->any_read_on_ui_sequence())
      << "Startup reconcile must not perform SbStorage reads on the UI thread.";
}

// starboard/storage.h forbids concurrent SbStorage* access.
// Migration, reconcile, and LegacyStorageWriter must all serialize their
// storage operations on a single shared background SequencedTaskRunner.
TEST_F(LegacyStorageWriterTest,
       ReconcileWriterAndMigrationShareSerializedStorageSequence) {
  base::test::ScopedCommandLine command_line;
  const GURL url("https://127.0.0.1:8443/tv/");
  command_line.GetProcessCommandLine()->AppendSwitchASCII(switches::kInitialURL,
                                                          url.spec());
  const std::string key = GetApplicationKey(url);
  backend_->Seed(key, SerializeLegacyStorageRecord(
                          kOrigin, {{kIds, "ids-c25"}, {kLast, "last-c25"}}));
  backend_->Seed("", "SAV1");

  base::ScopedTempDir cache_dir;
  base::ScopedTempDir user_data_dir;
  ASSERT_TRUE(cache_dir.CreateUniqueTempDir());
  ASSERT_TRUE(user_data_dir.CreateUniqueTempDir());
  base::ScopedPathOverride cache_override(base::DIR_CACHE, cache_dir.GetPath());
  base::ScopedPathOverride user_data_override(content::SHELL_DIR_USER_DATA,
                                              user_data_dir.GetPath());
  MigrationManager::ResetMigrationStatusForTesting();

  // 1. First-time migration (reads named record + deletes unnamed fallback +
  // writes cleanup manifest).
  FakeStorageArea area;
  FakeStoragePartition partition(&area);
  bool migration_done = false;
  MigrationManager::RunMigration(
      PartitionGetter(&partition),
      base::BindOnce([](bool* d, ReconcileResult) { *d = true; },
                     &migration_done));
  env_.RunUntilIdle();
  ASSERT_TRUE(migration_done);

  // 2. Startup reconcile (reads named record).
  ASSERT_TRUE(Reconcile(
      &area, user_data_dir.GetPath().Append(kLegacyRecordDigestFileName)));

  // 3. Steady-state writer (writes named record).
  LegacyStorageWriter writer(kOrigin, key);
  writer.Start(area.BindNewRemote());
  env_.RunUntilIdle();

  ASSERT_GE(backend_->op_count(), 4);
  EXPECT_FALSE(backend_->any_op_on_ui_sequence())
      << "No SbStorage* operation may run on the browser UI sequence.";
  EXPECT_FALSE(backend_->any_unsequenced_op())
      << "Every SbStorage* operation must run on a SequencedTaskRunner.";
  EXPECT_TRUE(backend_->all_ops_on_same_background_sequence())
      << "Migration, reconcile, and LegacyStorageWriter must share one "
         "serialized storage sequence.";
}

TEST_F(LegacyStorageWriterTest, BackoffRetriesOnSignedInWriteFailure) {
  base::HistogramTester histograms;
  FakeStorageArea area;
  area.data_[Latin1(kIds)] = Latin1("ids-v1");
  LegacyStorageWriter writer(kOrigin, "test");
  writer.Start(area.BindNewRemote());
  env_.RunUntilIdle();
  ASSERT_EQ(1, backend_->write_calls());

  backend_->set_fail_writes(true);
  area.SimulatePut(kIds, "ids-v2");
  env_.FastForwardBy(LegacyStorageWriter::kWriteDelay);
  env_.RunUntilIdle();
  EXPECT_EQ(2, backend_->write_calls());

  // Exponential backoff delays: 2s, 4s, 8s, 16s (kMaxWriteRetries = 4).
  for (int i = 0; i < LegacyStorageWriter::kMaxWriteRetries; ++i) {
    const base::TimeDelta delay = base::Seconds(2) * (1 << i);
    const int before = backend_->write_calls();
    env_.FastForwardBy(delay - base::Milliseconds(1));
    env_.RunUntilIdle();
    EXPECT_EQ(before, backend_->write_calls());
    env_.FastForwardBy(base::Milliseconds(1));
    env_.RunUntilIdle();
    EXPECT_EQ(before + 1, backend_->write_calls());
  }

  // No further retry once kMaxWriteRetries is exhausted.
  const int exhausted_calls = backend_->write_calls();
  env_.FastForwardBy(base::Minutes(5));
  env_.RunUntilIdle();
  EXPECT_EQ(exhausted_calls, backend_->write_calls());
  histograms.ExpectBucketCount(
      "Cobalt.Rollback.LegacyStorageWriter.WriteSuccess", false, 5);
}

TEST_F(LegacyStorageWriterTest,
       OutOfOrderFailedWriteDoesNotScheduleRetryOverNewerWrite) {
  FakeStorageArea area;
  area.data_[Latin1(kIds)] = Latin1("ids-v1");
  LegacyStorageWriter writer(kOrigin, "test");
  writer.Start(area.BindNewRemote());
  env_.RunUntilIdle();

  base::WaitableEvent write_started;
  base::WaitableEvent release_write;
  backend_->set_fail_next_writes(1);
  backend_->BlockNextWrite(&write_started, &release_write);

  // Trigger write gen=2 (will block on worker thread and then fail).
  area.SimulatePut(kIds, "ids-v2");
  base::RunLoop().RunUntilIdle();
  env_.AdvanceClock(LegacyStorageWriter::kWriteDelay);
  base::RunLoop().RunUntilIdle();
  write_started.Wait();

  // While gen=2 is in flight, mutate and Flush gen=3 (will succeed). Pump only
  // the UI loop so we do not deadlock waiting for the blocked worker thread.
  area.SimulatePut(kIds, "ids-v3");
  base::RunLoop().RunUntilIdle();
  bool flushed = false;
  writer.Flush(base::BindOnce([](bool* f) { *f = true; }, &flushed));
  release_write.Signal();
  env_.RunUntilIdle();
  ASSERT_TRUE(flushed);

  EXPECT_EQ("ids-v3",
            ParseRecord(ReadRecordFile("test"))[kOrigin.Serialize()][kIds]);
  const int calls_after_flush = backend_->write_calls();
  env_.FastForwardBy(base::Minutes(1));
  env_.RunUntilIdle();
  EXPECT_EQ(calls_after_flush, backend_->write_calls());
}

TEST_F(LegacyStorageWriterTest,
       FlushBypassesDebounceAndGuardsBeforeInitialSnapshot) {
  FakeStorageArea area;
  area.data_[Latin1(kIds)] = Latin1("ids-v1");
  area.defer_get_all_ = true;
  LegacyStorageWriter writer(kOrigin, "test");
  writer.Start(area.BindNewRemote());
  env_.RunUntilIdle();

  // Flush before the initial snapshot arrives must not write a partial record.
  bool flushed_early = false;
  writer.Flush(base::BindOnce([](bool* f) { *f = true; }, &flushed_early));
  env_.RunUntilIdle();
  EXPECT_TRUE(flushed_early);
  EXPECT_EQ(0, backend_->write_calls());

  // Complete initial snapshot.
  std::vector<blink::mojom::KeyValuePtr> initial;
  initial.push_back(
      blink::mojom::KeyValue::New(Latin1(kIds), Latin1("ids-v1")));
  std::move(area.pending_get_all_callbacks_[0]).Run(std::move(initial));
  area.pending_get_all_callbacks_.clear();
  env_.RunUntilIdle();
  ASSERT_EQ(1, backend_->write_calls());

  // Flush immediately persists a pending change without waiting for
  // kWriteDelay.
  area.SimulatePut(kIds, "ids-v2");
  env_.RunUntilIdle();
  bool flushed = false;
  writer.Flush(base::BindOnce([](bool* f) { *f = true; }, &flushed));
  env_.RunUntilIdle();
  EXPECT_TRUE(flushed);
  EXPECT_EQ("ids-v2",
            ParseRecord(ReadRecordFile("test"))[kOrigin.Serialize()][kIds]);
}

TEST_F(LegacyStorageWriterTest, StaleSnapshotDiscardedWhenMutationArrives) {
  FakeStorageArea area;
  area.data_[Latin1(kIds)] = Latin1("ids-v1");
  LegacyStorageWriter writer(kOrigin, "test");
  writer.Start(area.BindNewRemote());
  env_.RunUntilIdle();
  ASSERT_EQ("ids-v1",
            ParseRecord(ReadRecordFile("test"))[kOrigin.Serialize()][kIds]);

  // Arm debounce for ids-v2 and hold its re-snapshot GetAll in flight.
  area.defer_get_all_ = true;
  area.SimulatePut(kIds, "ids-v2");
  env_.FastForwardBy(LegacyStorageWriter::kWriteDelay);
  env_.RunUntilIdle();
  ASSERT_EQ(1u, area.pending_get_all_callbacks_.size());

  // Newer mutation ids-v3 increments mutation_gen_ before the stale GetAll
  // returns.
  area.SimulatePut(kIds, "ids-v3");
  env_.RunUntilIdle();

  std::vector<blink::mojom::KeyValuePtr> stale;
  stale.push_back(blink::mojom::KeyValue::New(Latin1(kIds), Latin1("ids-v2")));
  std::move(area.pending_get_all_callbacks_[0]).Run(std::move(stale));
  area.pending_get_all_callbacks_.clear();
  env_.RunUntilIdle();
  EXPECT_EQ("ids-v1",
            ParseRecord(ReadRecordFile("test"))[kOrigin.Serialize()][kIds]);

  // Next debounce timer fetches the authoritative ids-v3 snapshot.
  area.defer_get_all_ = false;
  env_.FastForwardBy(LegacyStorageWriter::kWriteDelay);
  env_.RunUntilIdle();
  EXPECT_EQ("ids-v3",
            ParseRecord(ReadRecordFile("test"))[kOrigin.Serialize()][kIds]);
}

TEST_F(LegacyStorageWriterTest, RebindCapsAtMaxAttemptsAndResetsAfterRecovery) {
  base::HistogramTester histograms;
  FakeStorageArea area;
  area.data_[Latin1(kIds)] = Latin1("ids-v1");
  int bind_calls = 0;
  bool drop_immediately = false;
  auto bind_area = base::BindRepeating(
      [](FakeStorageArea* area, int* bind_calls, bool* drop_immediately,
         mojo::PendingReceiver<blink::mojom::StorageArea> receiver) {
        ++(*bind_calls);
        if (*drop_immediately) {
          return;
        }
        area->BindReceiver(std::move(receiver));
      },
      &area, &bind_calls, &drop_immediately);

  LegacyStorageWriter writer(kOrigin, "test", DigestPath(), std::nullopt,
                             bind_area);
  writer.Start(area.BindNewRemote());
  env_.RunUntilIdle();

  // One disconnect followed by a successful recovery resets rebind_attempts_.
  area.SimulateDisconnect();
  env_.FastForwardBy(base::Milliseconds(250));
  env_.RunUntilIdle();
  ASSERT_EQ(1, bind_calls);

  // Subsequent uninterrupted disconnects retry exactly kMaxRebindAttempts times
  // with 250ms, 500ms, 1s, 2s, 4s delays and then emit RebindExhausted.
  drop_immediately = true;
  area.SimulateDisconnect();
  env_.RunUntilIdle();
  for (int i = 0; i < LegacyStorageWriter::kMaxRebindAttempts; ++i) {
    const int before = bind_calls;
    const base::TimeDelta delay = base::Milliseconds(250) * (1 << i);
    env_.FastForwardBy(delay - base::Milliseconds(1));
    env_.RunUntilIdle();
    EXPECT_EQ(before, bind_calls);
    env_.FastForwardBy(base::Milliseconds(1));
    env_.RunUntilIdle();
    EXPECT_EQ(before + 1, bind_calls);
  }
  const int after_exhaustion = bind_calls;
  env_.FastForwardBy(base::Minutes(1));
  env_.RunUntilIdle();
  EXPECT_EQ(after_exhaustion, bind_calls);
  histograms.ExpectUniqueSample(
      "Cobalt.Rollback.LegacyStorageWriter.RebindExhausted", true, 1);
}

TEST_F(LegacyStorageWriterTest, DeletedDigestWithNewRecordReconciles) {
  ASSERT_TRUE(base::WriteFile(DigestPath(), kDeletedRecordDigestSentinel));
  WriteRecordFile("test",
                  SerializeLegacyStorageRecord(
                      kOrigin, {{kIds, "ids-new"}, {kLast, "last-new"}}));
  FakeStorageArea area;
  FillSignedInArea(&area);
  ReconcileResult result;
  ASSERT_TRUE(Reconcile(&area, DigestPath(), &result));
  EXPECT_TRUE(result.ok);
  EXPECT_EQ(std::nullopt, result.verified_on_disk_digest);
  EXPECT_EQ("ids-new", AreaValue(area, kIds));
  EXPECT_EQ("last-new", AreaValue(area, kLast));
}

TEST_F(LegacyStorageWriterTest, AbsentDigestWithEmptySav1ClearsC27) {
  WriteRecordFile("test", "SAV1");
  FakeStorageArea area;
  FillSignedInArea(&area);
  ReconcileResult result;
  ASSERT_TRUE(Reconcile(&area, DigestPath(), &result));
  EXPECT_TRUE(result.ok);
  EXPECT_EQ(std::nullopt, AreaValue(area, kIds));
  EXPECT_EQ(std::nullopt, AreaValue(area, kLast));
  EXPECT_EQ(std::nullopt, AreaValue(area, kOther));
}

TEST_F(LegacyStorageWriterTest, ReadErrorsDoNotTriggerFailClosedClear) {
  ASSERT_TRUE(base::WriteFile(DigestPath(), ComputeLegacyRecordDigest("old")));
  for (StorageRecordReadError error :
       {StorageRecordReadError::kTooLarge, StorageRecordReadError::kIoError}) {
    backend_->set_forced_read_error(error);
    FakeStorageArea area;
    FillSignedInArea(&area);
    ReconcileResult result;
    ASSERT_TRUE(Reconcile(&area, DigestPath(), &result));
    EXPECT_FALSE(result.ok);
    EXPECT_EQ(0, area.write_ops_);
    EXPECT_EQ("ids-c27", AreaValue(area, kIds));
  }
  // Even if the injected callback ignores max_bytes, ReadStorageRecord rejects
  // payloads above kMaxLegacyRecordReadBytes.
  backend_->set_forced_read_error(std::nullopt);
  backend_->set_respect_max_bytes(false);
  backend_->Seed("test", "SAV1" + std::string(kMaxLegacyRecordReadBytes, 'z'));
  FakeStorageArea area;
  FillSignedInArea(&area);
  ReconcileResult result;
  ASSERT_TRUE(Reconcile(&area, DigestPath(), &result));
  EXPECT_FALSE(result.ok);
  EXPECT_EQ(0, area.write_ops_);
}

TEST_F(LegacyStorageWriterTest,
       FeatureParamsExtendNamespacesAndSecuritySuffixes) {
  base::test::ScopedFeatureList features;
  features.InitAndEnableFeatureWithParameters(
      features::kCobaltLegacyRollbackRecord,
      {
          {"CobaltLegacyRollbackRecord_extra_namespaces",
           " yt.tv.custom , ,yt.tv.beta "},
          {"CobaltLegacyRollbackRecord_extra_key_suffixes", "CUSTOM_PIN"},
      });
  EXPECT_EQ(KeyCategory::kIdentity,
            ClassifyLocalStorageKey("yt.tv.custom::available-identities"));
  EXPECT_EQ(KeyCategory::kSecurityOrSafety,
            ClassifyLocalStorageKey("yt.tv.beta::CUSTOM_PIN"));
  EXPECT_EQ(KeyCategory::kIgnored,
            ClassifyLocalStorageKey("evil.other::CUSTOM_PIN"));
}

TEST_F(LegacyStorageWriterTest, RejectsSingleSecurityKeyValueAboveFourKiB) {
  base::HistogramTester histograms;
  FakeStorageArea area;
  area.data_[Latin1("yt.leanback.default::PARENT_CODE")] =
      Latin1(std::string(kMaxSecurityKeyValueBytes + 1, '9'));
  area.data_[Latin1(kIds)] = Latin1("ids-v1");
  LegacyStorageWriter writer(kOrigin, "test");
  writer.Start(area.BindNewRemote());
  env_.RunUntilIdle();

  EXPECT_EQ(0, backend_->write_calls());
  histograms.ExpectUniqueSample(
      "Cobalt.Rollback.LegacyStorageWriter.PayloadOverCap", true, 1);
}

TEST_F(LegacyStorageWriterTest,
       ShouldClearOnSwitchOrUnparseableButNotTokenRotation) {
  const std::map<std::string, std::string> c27 = {
      {kIds, R"({"data":{"account-a":{"refreshToken":"tok-1"}}})"},
      {kLast,
       R"({"data":{"accountId":"account-a","identityType":"AUTHENTICATED"}})"},
  };
  const std::map<std::string, std::string> rotated_and_reordered = {
      {kIds, R"({"data":{"account-a":{"refreshToken":"tok-2"}}})"},
      {kLast,
       R"({"creation":123,"data":{"identityType":"AUTHENTICATED","accountId":"account-a"}})"},
  };
  const std::map<std::string, std::string> switched = {
      {kIds,
       R"({"data":{"account-a":{"refreshToken":"tok-1"},"account-b":{"refreshToken":"tok-2"}}})"},
      {kLast,
       R"({"data":{"accountId":"account-b","identityType":"AUTHENTICATED"}})"},
  };
  const std::map<std::string, std::string> changed_data_field = {
      {kIds, R"({"data":{"account-a":{"refreshToken":"tok-1"}}})"},
      {kLast,
       R"({"data":{"accountId":"account-a","identityType":"AUTHENTICATED","profile":"kids"}})"},
  };
  const std::map<std::string, std::string> unparseable = {
      {kIds, "not-json"},
      {kLast, R"({"data":{"accountId":"account-a"}})"},
  };
  EXPECT_FALSE(ShouldClearOriginData(c27, c27, rotated_and_reordered));
  EXPECT_TRUE(ShouldClearOriginData(c27, c27, switched));
  EXPECT_TRUE(ShouldClearOriginData(c27, c27, changed_data_field));
  EXPECT_TRUE(ShouldClearOriginData(c27, c27, unparseable));
}

TEST_F(LegacyStorageWriterTest,
       HasSignedInCredentialsChecksIdentityTypeAndDataDict) {
  EXPECT_FALSE(HasSignedInCredentials(
      {{kLast, R"({"data":{"identityType":"UNAUTHENTICATED"}})"}}));
  EXPECT_FALSE(HasSignedInCredentials(
      {{kLast, R"({"data":{"identityType":"UNAUTHENTICATED","extra":"x"}})"}}));
  EXPECT_FALSE(HasSignedInCredentials(
      {{kLast, R"({"data":{"identityType":"SIGNED_OUT"}})"}}));
  EXPECT_FALSE(
      HasSignedInCredentials({{kLast, R"({"data":{"identityType":""}})"}}));
  EXPECT_FALSE(HasSignedInCredentials({{kLast, R"({"data":{}})"}}));
  EXPECT_TRUE(HasSignedInCredentials(
      {{kLast, R"({"data":{"identityType":"AUTHENTICATED"}})"}}));
  EXPECT_TRUE(HasSignedInCredentials(
      {{kLast, R"({"data":{"accountId":"account-a"}})"}}));
  EXPECT_TRUE(HasSignedInCredentials(
      {{kIds, R"({"data":{"account-a":{"refreshToken":"tok-1"}}})"},
       {kLast, R"({"data":{"identityType":"SIGNED_OUT"}})"}}));
  EXPECT_TRUE(HasSignedInCredentials({{kLast, "not-json"}}));
}

TEST_F(LegacyStorageWriterTest, ReconcileReportsFailureOnOpErrorAndTimeouts) {
  ASSERT_TRUE(base::WriteFile(DigestPath(), ComputeLegacyRecordDigest("old")));
  WriteRecordFile("test", SerializeLegacyStorageRecord(
                              kOrigin, {{kIds, "ids-c25"}, {kLast, "last"}}));

  // Put/Delete returning false -> ok == false.
  FakeStorageArea failing_area;
  failing_area.fail_writes_ = true;
  FillSignedInArea(&failing_area);
  ReconcileResult fail_result;
  ASSERT_TRUE(Reconcile(&failing_area, DigestPath(), &fail_result));
  EXPECT_FALSE(fail_result.ok);

  // CreateForInitialUrl refuses to start writer when reconcile failed.
  base::test::ScopedCommandLine command_line;
  command_line.GetProcessCommandLine()->AppendSwitchASCII(
      switches::kInitialURL, "https://127.0.0.1:8443/tv/");
  FakeStoragePartition fail_partition(&failing_area);
  EXPECT_FALSE(
      LegacyStorageWriter::CreateForInitialUrl(&fail_partition, fail_result));

  // Non-clear reconcile times out at kReconcileTimeout (2s).
  FakeStorageArea hanging_area;
  hanging_area.defer_get_all_ = true;
  FakeStoragePartition hanging_partition(&hanging_area);
  std::optional<ReconcileResult> timeout_result;
  ReconcileCredentialsFromLegacyRecord(
      PartitionGetter(&hanging_partition), kOrigin, "test", DigestPath(),
      base::BindOnce([](std::optional<ReconcileResult>* out,
                        ReconcileResult r) { *out = std::move(r); },
                     &timeout_result));
  env_.FastForwardBy(kReconcileTimeout - base::Milliseconds(1));
  env_.RunUntilIdle();
  EXPECT_FALSE(timeout_result.has_value());
  env_.FastForwardBy(base::Milliseconds(1));
  env_.RunUntilIdle();
  ASSERT_TRUE(timeout_result.has_value());
  EXPECT_FALSE(timeout_result->ok);

  // Clear-phase reconcile extends timeout to kReconcileWithClearTimeout (5s).
  FakeStorageArea clear_area;
  FillSignedInArea(&clear_area);
  FakeStoragePartition clear_partition(&clear_area);
  clear_partition.defer_clear_data_ = true;
  std::optional<ReconcileResult> clear_timeout_result;
  ReconcileCredentialsFromLegacyRecord(
      PartitionGetter(&clear_partition), kOrigin, "test", DigestPath(),
      base::BindOnce([](std::optional<ReconcileResult>* out,
                        ReconcileResult r) { *out = std::move(r); },
                     &clear_timeout_result));
  env_.FastForwardBy(kReconcileTimeout + base::Seconds(1));
  env_.RunUntilIdle();
  EXPECT_FALSE(clear_timeout_result.has_value());
  env_.FastForwardBy(kReconcileWithClearTimeout - kReconcileTimeout -
                     base::Seconds(1));
  env_.RunUntilIdle();
  ASSERT_TRUE(clear_timeout_result.has_value());
  EXPECT_FALSE(clear_timeout_result->ok);
}

TEST_F(LegacyStorageWriterTest,
       CleanupManifestWritesNonceFirstSkipsSteadyStateAndEvictsOldest) {
  const std::string url = "https://www.youtube.com/tv";
  const std::string app_key = starboard::GetAppKey(url);
  const base::FilePath profile_dir = user_data_dir_.GetPath().Append(app_key);
  const base::FilePath sb_cache_dir = cache_dir_.GetPath().Append("sb_cache");
  const base::FilePath matching_cache_dir = sb_cache_dir.Append(app_key);
  const base::FilePath nonce_path =
      profile_dir.Append(kC27CleanupNonceFileName);

  bool nonce_existed_before_manifest_write = false;
  backend_->set_on_write_observer(base::BindRepeating(
      [](const base::FilePath& nonce_path, bool* existed,
         const std::string& record_name) {
        if (record_name == kC27CleanupManifestRecordName) {
          *existed = base::PathExists(nonce_path);
        }
      },
      nonce_path, &nonce_existed_before_manifest_write));

  EnsureCleanupManifestWrittenForPaths(url, profile_dir, matching_cache_dir,
                                       sb_cache_dir);
  EXPECT_TRUE(nonce_existed_before_manifest_write);
  EXPECT_EQ(1, backend_->write_calls());

  std::string nonce;
  ASSERT_TRUE(base::ReadFileToString(nonce_path, &nonce));
  ASSERT_EQ(kC27CleanupNonceLength, nonce.size());
  for (char c : nonce) {
    EXPECT_TRUE((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F'));
  }
  const std::string expected_line = app_key + "\t" + nonce + "\t" +
                                    profile_dir.value() + "\t" +
                                    matching_cache_dir.value() + "\n";
  EXPECT_EQ("v1\n" + expected_line,
            backend_->Get(kC27CleanupManifestRecordName));

  // Steady-state call with identical state skips writing to flash.
  EnsureCleanupManifestWrittenForPaths(url, profile_dir, matching_cache_dir,
                                       sb_cache_dir);
  EXPECT_EQ(1, backend_->write_calls());

  // Non-hermetic cache_dir outside sb_cache_dir/<app_key> serializes empty.
  EnsureCleanupManifestWrittenForPaths(url, profile_dir, cache_dir_.GetPath(),
                                       sb_cache_dir);
  EXPECT_EQ(2, backend_->write_calls());
  EXPECT_EQ(
      "v1\n" + app_key + "\t" + nonce + "\t" + profile_dir.value() + "\t\n",
      backend_->Get(kC27CleanupManifestRecordName));

  // Seed 16 sibling entries (plus a corrupt line) and confirm oldest eviction
  // keeps total entry count at kMaxManifestEntries (16).
  std::string seeded = "v1\ncorrupt-line\n";
  for (size_t i = 0; i < kMaxManifestEntries; ++i) {
    const std::string sibling_url =
        "https://app" + base::NumberToString(i) + ".example/tv";
    const std::string sibling_key = starboard::GetAppKey(sibling_url);
    seeded += sibling_key + "\t0123456789ABCDEF0123456789ABCDEF\t/data/files/" +
              sibling_key + "\t\n";
  }
  backend_->Seed(kC27CleanupManifestRecordName, seeded);
  EnsureCleanupManifestWrittenForPaths(url, profile_dir, matching_cache_dir,
                                       sb_cache_dir);
  const std::string manifest =
      backend_->Get(kC27CleanupManifestRecordName).value_or("");
  std::vector<std::string> lines = base::SplitString(
      manifest, "\n", base::KEEP_WHITESPACE, base::SPLIT_WANT_NONEMPTY);
  ASSERT_EQ(1u + kMaxManifestEntries, lines.size());
  EXPECT_EQ("v1", lines[0]);
  const std::string evicted_key =
      starboard::GetAppKey("https://app0.example/tv");
  const std::string kept_key = starboard::GetAppKey("https://app1.example/tv");
  EXPECT_EQ(std::string::npos, manifest.find(evicted_key));
  EXPECT_NE(std::string::npos, manifest.find(kept_key));
  EXPECT_EQ(expected_line, lines.back() + "\n");
}

TEST_F(LegacyStorageWriterTest, KillSwitchAndSunsetFeatureBehavior) {
  base::test::ScopedCommandLine command_line;
  const GURL url("https://127.0.0.1:8443/tv/");
  command_line.GetProcessCommandLine()->AppendSwitchASCII(switches::kInitialURL,
                                                          url.spec());
  const std::string record_key = GetApplicationKey(url);
  ASSERT_TRUE(base::WriteFile(
      user_data_dir_.GetPath().Append(kMigrationSentinelFileName), "0-0-0"));
  ASSERT_TRUE(base::WriteFile(DigestPath(), ComputeLegacyRecordDigest("old")));
  backend_->Seed(record_key, "SAV1");
  backend_->Seed("", "SAV1");

  // Kill switch disabled (with sunset disabled): retains records and skips
  // reconcile and manifest writes.
  {
    base::test::ScopedFeatureList features;
    features.InitAndDisableFeature(features::kCobaltLegacyRollbackRecord);
    EXPECT_FALSE(IsLegacyRollbackActive());
    EXPECT_FALSE(IsLegacyRollbackSunset());

    FakeStorageArea area;
    FillSignedInArea(&area);
    FakeStoragePartition partition(&area);
    bool done = false;
    MigrationManager::RunMigration(
        PartitionGetter(&partition),
        base::BindOnce([](bool* d, ReconcileResult) { *d = true; }, &done));
    env_.RunUntilIdle();
    ASSERT_TRUE(done);
    EXPECT_EQ(0, area.write_ops_);
    EXPECT_EQ("SAV1", backend_->Get(record_key));
    EXPECT_EQ("SAV1", backend_->Get(""));
    EXPECT_FALSE(backend_->Get(kC27CleanupManifestRecordName).has_value());
  }

  // Sunset enabled (even with kCobaltLegacyRollbackRecord enabled): deletes
  // named record, fallback, digest, nonce, and this app's manifest entry while
  // keeping sibling entries; removes the manifest record once empty.
  const std::string app_key = starboard::GetAppKey(url.spec());
  const std::string sibling_url = "https://sibling.example/tv";
  const std::string sibling_key = starboard::GetAppKey(sibling_url);
  const std::string sibling_line =
      sibling_key + "\t0123456789ABCDEF0123456789ABCDEF\t/data/files/" +
      sibling_key + "\t\n";
  ASSERT_TRUE(base::WriteFile(GetCleanupNoncePath(),
                              "FEDCBA9876543210FEDCBA9876543210"));
  backend_->Seed(kC27CleanupManifestRecordName,
                 "v1\n" + sibling_line + app_key +
                     "\tFEDCBA9876543210FEDCBA9876543210\t/data/files/" +
                     app_key + "\t\n");
  {
    base::test::ScopedFeatureList features;
    features.InitWithFeatures({features::kCobaltLegacyRollbackRecord,
                               features::kCobaltSunsetLegacyRollbackRecord},
                              {});
    EXPECT_TRUE(IsLegacyRollbackSunset());
    EXPECT_FALSE(IsLegacyRollbackActive());

    FakeStorageArea area;
    FillSignedInArea(&area);
    FakeStoragePartition partition(&area);
    bool done = false;
    MigrationManager::RunMigration(
        PartitionGetter(&partition),
        base::BindOnce([](bool* d, ReconcileResult) { *d = true; }, &done));
    env_.RunUntilIdle();
    ASSERT_TRUE(done);
    EXPECT_EQ(0, area.write_ops_);
    EXPECT_FALSE(backend_->Get(record_key).has_value());
    EXPECT_FALSE(backend_->Get("").has_value());
    EXPECT_FALSE(base::PathExists(DigestPath()));
    EXPECT_FALSE(base::PathExists(GetCleanupNoncePath()));
    EXPECT_EQ("v1\n" + sibling_line,
              backend_->Get(kC27CleanupManifestRecordName));

    // Removing the final sibling deletes the manifest record outright.
    RunSunsetLegacyRollbackCleanup(sibling_url);
    EXPECT_FALSE(backend_->Get(kC27CleanupManifestRecordName).has_value());
  }
}

TEST_F(LegacyStorageWriterTest, SignedOutOverCapStillWritesEmptySav1) {
  base::HistogramTester histograms;
  FakeStorageArea area;
  area.data_[Latin1(kIds)] = Latin1("ids-v1");
  LegacyStorageWriter writer(kOrigin, "test", DigestPath());
  writer.Start(area.BindNewRemote());
  env_.RunUntilIdle();
  ASSERT_EQ("ids-v1",
            ParseRecord(ReadRecordFile("test"))[kOrigin.Serialize()][kIds]);

  // Sign out while retaining an oversized safety key (> 4 KiB): the writer must
  // still overwrite prior tokens with the 4-byte SAV1 header.
  area.SimulatePut("yt.leanback.default::PARENT_CODE",
                   std::string(kMaxSecurityKeyValueBytes + 1, '9'));
  area.SimulateDelete(kIds);
  env_.FastForwardBy(LegacyStorageWriter::kWriteDelay);
  env_.RunUntilIdle();

  EXPECT_EQ("SAV1", ReadRecordFile("test"));
  histograms.ExpectUniqueSample(
      "Cobalt.Rollback.LegacyStorageWriter.PayloadOverCap", true, 1);
}

TEST_F(LegacyStorageWriterTest, FreshMutationResetsRetryCountAfterLimit) {
  FakeStorageArea area;
  area.data_[Latin1(kIds)] = Latin1("ids-v1");
  LegacyStorageWriter writer(kOrigin, "test");
  writer.Start(area.BindNewRemote());
  env_.RunUntilIdle();

  backend_->set_fail_writes(true);
  area.SimulatePut(kIds, "ids-v2");
  env_.FastForwardBy(LegacyStorageWriter::kWriteDelay);
  env_.RunUntilIdle();
  for (int i = 0; i < LegacyStorageWriter::kMaxWriteRetries; ++i) {
    env_.FastForwardBy(base::Seconds(2) * (1 << i));
    env_.RunUntilIdle();
  }
  const int after_exhaustion = backend_->write_calls();

  // A new mutation resets the retry counter so backoff retries run again.
  area.SimulatePut(kIds, "ids-v3");
  env_.FastForwardBy(LegacyStorageWriter::kWriteDelay);
  env_.RunUntilIdle();
  EXPECT_EQ(after_exhaustion + 1, backend_->write_calls());

  env_.FastForwardBy(base::Seconds(2));
  env_.RunUntilIdle();
  EXPECT_EQ(after_exhaustion + 2, backend_->write_calls());
}

TEST_F(LegacyStorageWriterTest,
       FreshMutationDuringBackoffFiresAfterWriteDelay) {
  FakeStorageArea area;
  area.data_[Latin1(kIds)] = Latin1("ids-v1");
  LegacyStorageWriter writer(kOrigin, "test");
  writer.Start(area.BindNewRemote());
  env_.RunUntilIdle();

  backend_->set_fail_next_writes(1);
  area.SimulatePut(kIds, "ids-v2");
  env_.FastForwardBy(LegacyStorageWriter::kWriteDelay);
  env_.RunUntilIdle();
  ASSERT_EQ(2, backend_->write_calls());

  // The 2s backoff timer is now pending; a sign-out arriving immediately must
  // run after kWriteDelay (500ms) rather than waiting for the backoff delay.
  area.SimulateDelete(kIds);
  env_.FastForwardBy(LegacyStorageWriter::kWriteDelay);
  env_.RunUntilIdle();
  EXPECT_EQ(3, backend_->write_calls());
  EXPECT_EQ("SAV1", ReadRecordFile("test"));
}

TEST_F(LegacyStorageWriterTest, SunsetPreservesUnknownManifestVersion) {
  const std::string future_manifest = "v2\nfuture-key\tpayload\n";
  backend_->Seed(kC27CleanupManifestRecordName, future_manifest);
  RunSunsetLegacyRollbackCleanup("https://www.youtube.com/tv");
  EXPECT_EQ(future_manifest, backend_->Get(kC27CleanupManifestRecordName));
}

TEST_F(LegacyStorageWriterTest, RejectsNonHttpsInitialUrl) {
  base::HistogramTester histograms;
  base::test::ScopedCommandLine command_line;
  command_line.GetProcessCommandLine()->AppendSwitchASCII(
      switches::kInitialURL, "http://127.0.0.1:8443/tv/");
  FakeStorageArea area;
  FakeStoragePartition partition(&area);
  EXPECT_FALSE(LegacyStorageWriter::CreateForInitialUrl(&partition));

  std::optional<ReconcileResult> result;
  ReconcileCredentialsFromLegacyRecordForInitialUrl(
      PartitionGetter(&partition),
      base::BindOnce([](std::optional<ReconcileResult>* out,
                        ReconcileResult r) { *out = std::move(r); },
                     &result));
  env_.RunUntilIdle();
  ASSERT_TRUE(result.has_value());
  EXPECT_TRUE(result->ok);
  EXPECT_EQ(0, backend_->op_count());
  histograms.ExpectUniqueSample("Cobalt.Rollback.Reconcile.Outcome",
                                ReconcileOutcome::kInvalidUrl, 1);
}

TEST_F(LegacyStorageWriterTest,
       ReconnectSnapshotAppliedWhileBackoffTimerIsRunning) {
  base::test::ScopedCommandLine command_line;
  const std::string url = "https://127.0.0.1:8443/tv/";
  command_line.GetProcessCommandLine()->AppendSwitchASCII(switches::kInitialURL,
                                                          url);
  const std::string name = GetApplicationKey(GURL(url));

  FakeStorageArea area;
  area.data_[Latin1(kIds)] = Latin1("ids-v1");
  FakeStoragePartition partition(&area);
  auto writer = LegacyStorageWriter::CreateForInitialUrl(&partition);
  ASSERT_TRUE(writer);
  env_.RunUntilIdle();

  // Trigger a failed write so the 2 s retry timer (write_timer_) is armed.
  backend_->set_fail_next_writes(1);
  area.SimulatePut(kIds, "ids-v2");
  env_.FastForwardBy(LegacyStorageWriter::kWriteDelay);
  env_.RunUntilIdle();
  ASSERT_EQ(2, backend_->write_calls());

  // Disconnect and wipe storage while the 2 s backoff timer is still running.
  // The reconnect at 250 ms must apply the empty snapshot instead of dropping
  // it behind write_timer_.IsRunning().
  area.SimulateDisconnect();
  area.data_.clear();
  env_.FastForwardBy(base::Milliseconds(300));
  env_.RunUntilIdle();
  EXPECT_EQ("SAV1", ReadRecordFile(name));
}

TEST_F(LegacyStorageWriterTest,
       EnsureCleanupManifestPreservesUnknownVersionAndOversizedRecord) {
  const std::string url = "https://www.youtube.com/tv";
  const base::FilePath profile_dir =
      user_data_dir_.GetPath().Append("profile_v2");
  const base::FilePath sb_cache_dir = cache_dir_.GetPath().Append("sb_cache");

  const std::string future_manifest = "v2\nfuture-key\tpayload\n";
  backend_->Seed(kC27CleanupManifestRecordName, future_manifest);
  EnsureCleanupManifestWrittenForPaths(url, profile_dir, base::FilePath(),
                                       sb_cache_dir);
  EXPECT_EQ(future_manifest, backend_->Get(kC27CleanupManifestRecordName));

  const std::string oversized_manifest =
      "v1\n" + std::string(kMaxManifestBytes + 16, 'x') + "\n";
  backend_->Seed(kC27CleanupManifestRecordName, oversized_manifest);
  EnsureCleanupManifestWrittenForPaths(url, profile_dir, base::FilePath(),
                                       sb_cache_dir);
  EXPECT_EQ(oversized_manifest, backend_->Get(kC27CleanupManifestRecordName));
}

TEST_F(LegacyStorageWriterTest,
       ExtraKeySuffixesDoNotReclassifyBuiltInCredentialKeys) {
  base::test::ScopedFeatureList features;
  features.InitAndEnableFeatureWithParameters(
      features::kCobaltLegacyRollbackRecord,
      {{"CobaltLegacyRollbackRecord_extra_key_suffixes",
        "available-identities,last-identity-used,custom-safety-flag"}});
  EXPECT_EQ(
      KeyCategory::kIdentity,
      ClassifyLocalStorageKey("yt.leanback.default::available-identities"));
  EXPECT_EQ(KeyCategory::kIdentity,
            ClassifyLocalStorageKey("yt.leanback.default::last-identity-used"));
  EXPECT_EQ(KeyCategory::kSecurityOrSafety,
            ClassifyLocalStorageKey("yt.leanback.default::custom-safety-flag"));
}

TEST_F(LegacyStorageWriterTest,
       SlowDiskReadDoesNotExhaustReconcileIpcTimeoutBudget) {
  const std::string record =
      SerializeLegacyStorageRecord(kOrigin, {{kIds, "ids-from-c25"}});
  base::WaitableEvent read_started;
  base::WaitableEvent release_read;
  StorageRecordCallbacks callbacks = backend_->AsCallbacks();
  callbacks.read = base::BindRepeating(
      [](base::WaitableEvent* started, base::WaitableEvent* release,
         std::string payload, const std::string&,
         size_t) -> base::expected<std::string, StorageRecordReadError> {
        started->Signal();
        base::ScopedAllowBaseSyncPrimitivesForTesting allow_wait;
        release->Wait();
        return payload;
      },
      &read_started, &release_read, record);
  ScopedStorageRecordCallbacksForTesting slow_read(std::move(callbacks));

  FakeStorageArea area;
  area.defer_get_all_ = true;
  area.data_[Latin1(kIds)] = Latin1("ids-from-c27");
  FakeStoragePartition partition(&area);
  std::optional<ReconcileResult> result;
  ReconcileCredentialsFromLegacyRecord(
      PartitionGetter(&partition), kOrigin, "test", DigestPath(),
      base::BindOnce([](std::optional<ReconcileResult>* out,
                        ReconcileResult r) { *out = std::move(r); },
                     &result));

  read_started.Wait();
  env_.AdvanceClock(kReconcileTimeout + base::Milliseconds(500));
  release_read.Signal();
  env_.RunUntilIdle();

  // Even though disk I/O exceeded kReconcileTimeout, GetAll still has its own
  // full IPC budget.
  env_.FastForwardBy(base::Milliseconds(100));
  ASSERT_FALSE(result.has_value());
  ASSERT_EQ(1u, area.pending_get_all_callbacks_.size());
  area.defer_get_all_ = false;
  std::move(area.pending_get_all_callbacks_[0]).Run({});
  area.pending_get_all_callbacks_.clear();
  env_.RunUntilIdle();
  ASSERT_TRUE(result.has_value());
  EXPECT_TRUE(result->ok);
}

TEST_F(LegacyStorageWriterTest, UndecodableIdentityKeyClearsStaleEntry) {
  constexpr char kAccountPin[] = "yt.leanback.default::ACCOUNT_CODE";
  const std::vector<uint8_t> kCorrupt = {0x02, 'b', 'a', 'd'};

  FakeStorageArea area;
  mojo::PendingRemote<blink::mojom::StorageArea> remote;
  area.BindReceiver(remote.InitWithNewPipeAndPassReceiver());
  area.data_[Latin1(kIds)] = Latin1(R"({"data":{"u1":{"token":"t1"}}})");
  area.data_[Latin1(kAccountPin)] = Latin1("1234");

  LegacyStorageWriter writer(kOrigin, "test", DigestPath());
  writer.Start(std::move(remote));
  env_.RunUntilIdle();
  EXPECT_TRUE(
      ParseRecord(ReadRecordFile("test"))[kOrigin.Serialize()].contains(kIds));

  writer.KeyChanged(Latin1(kIds), kCorrupt, std::nullopt, "renderer\n");
  base::RunLoop flush_loop;
  writer.Flush(flush_loop.QuitClosure());
  flush_loop.Run();

  auto entries = ParseRecord(ReadRecordFile("test"))[kOrigin.Serialize()];
  EXPECT_FALSE(entries.contains(kIds));
  EXPECT_EQ("1234", entries[kAccountPin]);
}

TEST_F(LegacyStorageWriterTest,
       UndecodableSecurityKeySkipsSignedInWriteAndRecovers) {
  constexpr char kAccountPin[] = "yt.leanback.default::ACCOUNT_CODE";
  const std::vector<uint8_t> kCorrupt = {0x02, 'b', 'a', 'd'};

  FakeStorageArea area;
  mojo::PendingRemote<blink::mojom::StorageArea> remote;
  area.BindReceiver(remote.InitWithNewPipeAndPassReceiver());
  area.data_[Latin1(kIds)] = Latin1(R"({"data":{"u1":{"token":"t1"}}})");
  area.data_[Latin1(kAccountPin)] = Latin1("1234");

  LegacyStorageWriter writer(kOrigin, "test", DigestPath());
  writer.Start(std::move(remote));
  env_.RunUntilIdle();
  const std::string initial_record = ReadRecordFile("test");

  // Corrupt PIN update while signed in must skip subsequent signed-in writes.
  writer.KeyChanged(Latin1(kAccountPin), kCorrupt, std::nullopt, "renderer\n");
  writer.KeyChanged(Latin1(kIds), Latin1(R"({"data":{"u2":{"token":"t2"}}})"),
                    std::nullopt, "renderer\n");
  {
    base::RunLoop flush_loop;
    writer.Flush(flush_loop.QuitClosure());
    flush_loop.Run();
  }
  EXPECT_EQ(initial_record, ReadRecordFile("test"));

  // A valid PIN update clears the block and persists the latest state.
  writer.KeyChanged(Latin1(kAccountPin), Latin1("5678"), std::nullopt,
                    "renderer\n");
  {
    base::RunLoop flush_loop;
    writer.Flush(flush_loop.QuitClosure());
    flush_loop.Run();
  }
  auto entries = ParseRecord(ReadRecordFile("test"))[kOrigin.Serialize()];
  EXPECT_EQ(R"({"data":{"u2":{"token":"t2"}}})", entries[kIds]);
  EXPECT_EQ("5678", entries[kAccountPin]);

  // AllDeleted also clears the block and writes bare SAV1.
  writer.KeyChanged(Latin1(kAccountPin), kCorrupt, std::nullopt, "renderer\n");
  writer.AllDeleted(/*was_nonempty=*/true, "renderer\n");
  {
    base::RunLoop flush_loop;
    writer.Flush(flush_loop.QuitClosure());
    flush_loop.Run();
  }
  EXPECT_EQ("SAV1", ReadRecordFile("test"));
}

TEST_F(LegacyStorageWriterTest,
       UndecodableSecurityKeyWhileSignedOutWritesBareSav1) {
  constexpr char kAccountPin[] = "yt.leanback.default::ACCOUNT_CODE";
  const std::vector<uint8_t> kCorrupt = {0x02, 'b', 'a', 'd'};

  FakeStorageArea area;
  mojo::PendingRemote<blink::mojom::StorageArea> remote;
  area.BindReceiver(remote.InitWithNewPipeAndPassReceiver());
  area.data_[Latin1(kIds)] = Latin1(R"({"data":{"u1":{"token":"t1"}}})");
  area.data_[Latin1(kAccountPin)] = Latin1("1234");

  LegacyStorageWriter writer(kOrigin, "test", DigestPath());
  writer.Start(std::move(remote));
  env_.RunUntilIdle();

  writer.KeyChanged(Latin1(kAccountPin), kCorrupt, std::nullopt, "renderer\n");
  writer.KeyDeleted(Latin1(kIds), std::nullopt, "renderer\n");
  base::RunLoop flush_loop;
  writer.Flush(flush_loop.QuitClosure());
  flush_loop.Run();
  EXPECT_EQ("SAV1", ReadRecordFile("test"));
}

TEST_F(LegacyStorageWriterTest,
       ValidSnapshotClearsUndecodableSecurityKeyBlock) {
  constexpr char kAccountPin[] = "yt.leanback.default::ACCOUNT_CODE";
  const std::vector<uint8_t> kCorrupt = {0x02, 'b', 'a', 'd'};

  FakeStorageArea area;
  mojo::PendingRemote<blink::mojom::StorageArea> remote;
  area.BindReceiver(remote.InitWithNewPipeAndPassReceiver());
  area.data_[Latin1(kIds)] = Latin1(R"({"data":{"u1":{"token":"t1"}}})");
  area.data_[Latin1(kAccountPin)] = Latin1("1234");

  LegacyStorageWriter writer(kOrigin, "test", DigestPath());
  writer.Start(std::move(remote));
  env_.RunUntilIdle();

  // Backing store still holds valid entries when the debounced snapshot runs.
  area.data_[Latin1(kIds)] = Latin1(R"({"data":{"u2":{"token":"t2"}}})");
  area.data_[Latin1(kAccountPin)] = Latin1("9999");
  writer.KeyChanged(Latin1(kAccountPin), kCorrupt, std::nullopt, "renderer\n");
  env_.FastForwardBy(LegacyStorageWriter::kWriteDelay);
  env_.RunUntilIdle();

  auto entries = ParseRecord(ReadRecordFile("test"))[kOrigin.Serialize()];
  EXPECT_EQ(R"({"data":{"u2":{"token":"t2"}}})", entries[kIds]);
  EXPECT_EQ("9999", entries[kAccountPin]);
}

TEST_F(LegacyStorageWriterTest, ReconcileWaitsForFlushWithStatusAndFails) {
  FakeStorageArea area;
  FakeStoragePartition partition(&area);
  partition.control_.defer_flush_with_status_ = true;

  std::optional<ReconcileResult> result;
  ReconcileLocalStorageWithEntries(
      PartitionGetter(&partition), kOrigin, {{kIds, "ids-v2"}},
      base::BindOnce([](std::optional<ReconcileResult>* out,
                        ReconcileResult r) { *out = std::move(r); },
                     &result));
  env_.RunUntilIdle();
  ASSERT_FALSE(result.has_value());
  ASSERT_EQ(1u, partition.control_.pending_flush_callbacks_.size());

  std::move(partition.control_.pending_flush_callbacks_[0]).Run(false);
  partition.control_.pending_flush_callbacks_.clear();
  env_.RunUntilIdle();
  ASSERT_TRUE(result.has_value());
  EXPECT_FALSE(result->ok);
}

TEST_F(LegacyStorageWriterTest, ReconcileFailsWhenFlushCallbackIsDropped) {
  FakeStorageArea area;
  FakeStoragePartition partition(&area);
  partition.control_.defer_flush_with_status_ = true;

  std::optional<ReconcileResult> result;
  ReconcileLocalStorageWithEntries(
      PartitionGetter(&partition), kOrigin, {{kIds, "ids-v2"}},
      base::BindOnce([](std::optional<ReconcileResult>* out,
                        ReconcileResult r) { *out = std::move(r); },
                     &result));
  env_.RunUntilIdle();
  ASSERT_FALSE(result.has_value());
  ASSERT_EQ(1u, partition.control_.pending_flush_callbacks_.size());

  // Dropping the callback without invoking it simulates a Mojo disconnect.
  partition.control_.pending_flush_callbacks_.clear();
  env_.RunUntilIdle();
  ASSERT_TRUE(result.has_value());
  EXPECT_FALSE(result->ok);
}

TEST_F(LegacyStorageWriterTest, ReconcileTimesOutWaitingForFlush) {
  FakeStorageArea area;
  FakeStoragePartition partition(&area);
  partition.control_.defer_flush_with_status_ = true;

  std::optional<ReconcileResult> result;
  ReconcileLocalStorageWithEntries(
      PartitionGetter(&partition), kOrigin, {{kIds, "ids-v2"}},
      base::BindOnce([](std::optional<ReconcileResult>* out,
                        ReconcileResult r) { *out = std::move(r); },
                     &result));
  env_.RunUntilIdle();
  ASSERT_FALSE(result.has_value());

  env_.FastForwardBy(kReconcileTimeout);
  env_.RunUntilIdle();
  ASSERT_TRUE(result.has_value());
  EXPECT_FALSE(result->ok);
}

// If the app shuts down during startup while rollback reconciliation is still
// reading the legacy record on the storage sequence, teardown must not
// dereference a destroyed StoragePartition.
TEST_F(LegacyStorageWriterTest, ReconcileSkipsPartitionAccessAfterTeardown) {
  WriteRecordFile("test", SerializeLegacyStorageRecord(
                              kOrigin, {{kIds, "ids-v2"}, {kLast, "last-v2"}}));
  FakeStorageArea area;
  auto partition = std::make_unique<FakeStoragePartition>(&area);
  base::WeakPtrFactory<FakeStoragePartition> partition_weak(partition.get());
  auto get_partition = base::BindRepeating(
      [](base::WeakPtr<FakeStoragePartition> p) -> content::StoragePartition* {
        return p.get();
      },
      partition_weak.GetWeakPtr());

  std::optional<ReconcileResult> result;
  ReconcileCredentialsFromLegacyRecord(
      std::move(get_partition), kOrigin, "test", DigestPath(),
      base::BindOnce([](std::optional<ReconcileResult>* out,
                        ReconcileResult r) { *out = std::move(r); },
                     &result));

  // Invalidate weak pointers and destroy the partition before the
  // storage-sequence reply runs (matching PostMainMessageLoopRun teardown).
  partition_weak.InvalidateWeakPtrs();
  partition.reset();
  env_.RunUntilIdle();

  ASSERT_TRUE(result.has_value());
  EXPECT_FALSE(result->ok);
  EXPECT_TRUE(area.data_.empty());
}

}  // namespace migrate_storage_record
}  // namespace cobalt
