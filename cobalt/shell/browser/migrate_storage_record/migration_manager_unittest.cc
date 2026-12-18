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

#include <deque>
#include <map>
#include <numeric>
#include <optional>
#include <string>

#include "base/base_paths.h"
#include "base/command_line.h"
#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "base/functional/bind.h"
#include "base/path_service.h"
#include "base/run_loop.h"
#include "base/test/metrics/histogram_tester.h"
#include "base/test/scoped_command_line.h"
#include "base/test/scoped_feature_list.h"
#include "base/test/scoped_path_override.h"
#include "base/test/task_environment.h"
#include "base/time/time.h"
#include "build/build_config.h"
#include "build/buildflag.h"
#include "cobalt/browser/features.h"
#include "cobalt/browser/switches.h"
#include "cobalt/shell/browser/migrate_storage_record/storage.pb.h"
#include "cobalt/shell/browser/migrate_storage_record/storage_record_util.h"
#include "cobalt/shell/common/shell_paths.h"
#if BUILDFLAG(IS_STARBOARD)
#include "base/scoped_environment_variable_override.h"
#include "base/synchronization/lock.h"
#include "cobalt/shell/browser/migrate_storage_record/legacy_storage_writer.h"
#endif  // BUILDFLAG(IS_STARBOARD)
#if BUILDFLAG(IS_ANDROIDTV)
#include "base/check.h"
#include "base/environment.h"
#include "base/files/file_enumerator.h"
#include "starboard/common/storage.h"
#include "starboard/storage.h"
#endif  // BUILDFLAG(IS_ANDROIDTV)
#include "components/services/storage/public/mojom/local_storage_control.mojom.h"
#include "content/public/browser/storage_partition.h"
#include "content/public/test/test_storage_partition.h"
#include "mojo/public/cpp/bindings/receiver_set.h"
#include "net/cookies/canonical_cookie.h"
#include "net/cookies/cookie_access_result.h"
#include "net/cookies/cookie_constants.h"
#include "net/cookies/cookie_inclusion_status.h"
#include "services/network/test/test_cookie_manager.h"
#include "services/network/test/test_network_context.h"
#include "testing/gmock/include/gmock/gmock.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "third_party/blink/public/common/storage_key/storage_key.h"
#include "third_party/blink/public/mojom/dom_storage/storage_area.mojom.h"
#include "url/gurl.h"
#include "url/origin.h"

namespace {

cobalt::migrate_storage_record::StoragePartitionGetter PartitionGetter(
    content::StoragePartition* partition) {
  return base::BindRepeating([](content::StoragePartition* p) { return p; },
                             base::Unretained(partition));
}

class MockCookieManager : public network::TestCookieManager {
 public:
  void SetCanonicalCookie(const net::CanonicalCookie& cookie,
                          const GURL& source_url,
                          const net::CookieOptions& cookie_options,
                          SetCanonicalCookieCallback callback) override {
    set_canonical_cookie_call_count_++;
    if (should_hang_) {
      hanging_callbacks_.push_back(std::move(callback));
      return;
    }
    if (callback) {
      net::CookieAccessResult result;
      if (should_fail_) {
        result.status.AddExclusionReason(
            net::CookieInclusionStatus::ExclusionReason::EXCLUDE_UNKNOWN_ERROR);
      }
      std::move(callback).Run(result);
    }
  }

  int set_canonical_cookie_call_count() const {
    return set_canonical_cookie_call_count_;
  }

  void set_should_fail(bool fail) { should_fail_ = fail; }
  void set_should_hang(bool hang) { should_hang_ = hang; }

 private:
  int set_canonical_cookie_call_count_ = 0;
  bool should_fail_ = false;
  bool should_hang_ = false;
  std::vector<SetCanonicalCookieCallback> hanging_callbacks_;
};

class MockStorageArea : public blink::mojom::StorageArea {
 public:
  MockStorageArea() = default;

  void Bind(mojo::PendingReceiver<blink::mojom::StorageArea> receiver) {
    receivers_.Add(this, std::move(receiver));
  }

  void AddObserver(mojo::PendingRemote<blink::mojom::StorageAreaObserver>
                       observer) override {}
  void Put(const std::vector<uint8_t>& key,
           const std::vector<uint8_t>& value,
           const std::optional<std::vector<uint8_t>>& client_old_value,
           const std::string& source,
           PutCallback callback) override {
    put_call_count_++;
    put_sources_.push_back(source);
    if (should_hang_) {
      hanging_callbacks_.push_back(std::move(callback));
      return;
    }
    if (!should_fail_) {
      data_[key] = value;
    }
    if (callback) {
      std::move(callback).Run(!should_fail_);
    }
  }
  void Delete(const std::vector<uint8_t>& key,
              const std::optional<std::vector<uint8_t>>& client_old_value,
              const std::string& source,
              DeleteCallback callback) override {
    delete_call_count_++;
    delete_sources_.push_back(source);
    data_.erase(key);
    if (callback) {
      std::move(callback).Run(!should_fail_);
    }
  }
  void DeleteAll(
      const std::string& source,
      mojo::PendingRemote<blink::mojom::StorageAreaObserver> new_observer,
      DeleteAllCallback callback) override {
    data_.clear();
    if (callback) {
      std::move(callback).Run(true);
    }
  }
  void Get(const std::vector<uint8_t>& key, GetCallback callback) override {
    auto it = data_.find(key);
    if (it == data_.end()) {
      std::move(callback).Run(false, {});
    } else {
      std::move(callback).Run(true, it->second);
    }
  }
  void GetAll(
      mojo::PendingRemote<blink::mojom::StorageAreaObserver> new_observer,
      GetAllCallback callback) override {
    std::vector<blink::mojom::KeyValuePtr> all;
    for (const auto& [k, v] : data_) {
      all.push_back(blink::mojom::KeyValue::New(k, v));
    }
    std::move(callback).Run(std::move(all));
  }
  void Checkpoint() override {}

  int put_call_count() const { return put_call_count_; }
  int delete_call_count() const { return delete_call_count_; }
  const std::vector<std::string>& put_sources() const { return put_sources_; }
  const std::vector<std::string>& delete_sources() const {
    return delete_sources_;
  }
  std::map<std::vector<uint8_t>, std::vector<uint8_t>>& data() { return data_; }
  void set_should_fail(bool fail) { should_fail_ = fail; }
  void set_should_hang(bool hang) { should_hang_ = hang; }
  void CloseReceivers() { receivers_.Clear(); }

 private:
  int put_call_count_ = 0;
  int delete_call_count_ = 0;
  std::vector<std::string> put_sources_;
  std::vector<std::string> delete_sources_;
  bool should_fail_ = false;
  bool should_hang_ = false;
  std::map<std::vector<uint8_t>, std::vector<uint8_t>> data_;
  std::vector<PutCallback> hanging_callbacks_;
  mojo::ReceiverSet<blink::mojom::StorageArea> receivers_;
};

class MockLocalStorageControl : public ::storage::mojom::LocalStorageControl {
 public:
  MockLocalStorageControl() = default;

  void BindStorageArea(
      const blink::StorageKey& storage_key,
      mojo::PendingReceiver<blink::mojom::StorageArea> receiver) override {
    storage_area_.Bind(std::move(receiver));
  }
  void GetUsage(GetUsageCallback callback) override {}
  void DeleteStorage(const blink::StorageKey& storage_key,
                     DeleteStorageCallback callback) override {}
  void CleanUpStorage(CleanUpStorageCallback callback) override {}
  void Flush() override { flush_call_count_++; }
  void FlushWithStatus(FlushWithStatusCallback callback) override {
    flush_call_count_++;
    bool ok = flush_with_status_result_;
    if (!flush_with_status_results_.empty()) {
      ok = flush_with_status_results_.front();
      flush_with_status_results_.pop_front();
    }
    if (drop_flush_with_status_on_call_ == flush_call_count_) {
      return;
    }
    std::move(callback).Run(ok);
  }
  void PurgeMemory() override { purge_memory_call_count_++; }
  void ApplyPolicyUpdates(std::vector<::storage::mojom::StoragePolicyUpdatePtr>
                              policy_updates) override {}
  void ForceKeepSessionState() override {}
  void NeedsFlushForTesting(NeedsFlushForTestingCallback callback) override {}

  int flush_call_count() const { return flush_call_count_; }
  int purge_memory_call_count() const { return purge_memory_call_count_; }
  int put_call_count() const { return storage_area_.put_call_count(); }
  MockStorageArea& storage_area() { return storage_area_; }

  void set_should_fail(bool fail) { storage_area_.set_should_fail(fail); }
  void set_flush_with_status_result(bool ok) { flush_with_status_result_ = ok; }
  void set_flush_with_status_results(std::deque<bool> results) {
    flush_with_status_results_ = std::move(results);
  }
  void set_drop_flush_with_status_on_call(int call_index) {
    drop_flush_with_status_on_call_ = call_index;
  }

 private:
  int flush_call_count_ = 0;
  int purge_memory_call_count_ = 0;
  bool flush_with_status_result_ = true;
  std::deque<bool> flush_with_status_results_;
  int drop_flush_with_status_on_call_ = 0;
  MockStorageArea storage_area_;
};

class MockNetworkContext : public network::TestNetworkContext {
 public:
  void ClearHttpCache(base::Time start_time,
                      base::Time end_time,
                      network::mojom::ClearDataFilterPtr filter,
                      ClearHttpCacheCallback callback) override {
    if (callback) {
      std::move(callback).Run();
    }
  }
};

class MockStoragePartition : public content::TestStoragePartition {
 public:
  MockStoragePartition() = default;

  network::mojom::CookieManager* GetCookieManagerForBrowserProcess() override {
    return &cookie_manager_;
  }

  ::storage::mojom::LocalStorageControl* GetLocalStorageControl() override {
    return &local_storage_control_;
  }

  network::mojom::NetworkContext* GetNetworkContext() override {
    return &network_context_;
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
    if (remove_mask &
        content::StoragePartition::REMOVE_DATA_MASK_LOCAL_STORAGE) {
      local_storage_control_.storage_area().data().clear();
    }
    if (callback) {
      std::move(callback).Run();
    }
  }

  MockCookieManager& cookie_manager() { return cookie_manager_; }
  MockLocalStorageControl& local_storage_control() {
    return local_storage_control_;
  }

 private:
  MockCookieManager cookie_manager_;
  MockLocalStorageControl local_storage_control_;
  MockNetworkContext network_context_;
};

#if BUILDFLAG(IS_ANDROIDTV)
class ScopedStorageTestDirs {
 public:
  ScopedStorageTestDirs() {
    CHECK(temp_dir_.CreateUniqueTempDir());
    user_data_dir_ = temp_dir_.GetPath().AppendASCII("user_data");
    home_dir_ = temp_dir_.GetPath().AppendASCII("home");
    CHECK(base::CreateDirectory(user_data_dir_));
    CHECK(base::CreateDirectory(home_dir_));

    env_ = base::Environment::Create();
    previous_home_ = env_->GetVar("HOME");
    CHECK(env_->SetVar("HOME", home_dir_.value()));
  }

  ~ScopedStorageTestDirs() {
    if (env_) {
      if (previous_home_.has_value()) {
        env_->SetVar("HOME", *previous_home_);
      } else {
        env_->UnSetVar("HOME");
      }
    }
  }

  ScopedStorageTestDirs(const ScopedStorageTestDirs&) = delete;
  ScopedStorageTestDirs& operator=(const ScopedStorageTestDirs&) = delete;

  const base::FilePath& user_data_dir() const { return user_data_dir_; }
  const base::FilePath& home_dir() const { return home_dir_; }

 private:
  base::ScopedTempDir temp_dir_;
  base::FilePath user_data_dir_;
  base::FilePath home_dir_;
  std::unique_ptr<base::Environment> env_;
  std::optional<std::string> previous_home_;
};
#endif  // BUILDFLAG(IS_ANDROIDTV)

}  // namespace

namespace cobalt {
namespace migrate_storage_record {

class MigrationManagerTest : public testing::Test {
 protected:
  void SetUp() override {
    MigrationManager::ResetMigrationStatusForTesting();
    ASSERT_TRUE(cache_dir_.CreateUniqueTempDir());
    cache_dir_override_.emplace(base::DIR_CACHE, cache_dir_.GetPath());
#if !BUILDFLAG(IS_ANDROIDTV)
    ASSERT_TRUE(user_data_dir_.CreateUniqueTempDir());
    user_data_dir_override_.emplace(content::SHELL_DIR_USER_DATA,
                                    user_data_dir_.GetPath());
#endif  // !BUILDFLAG(IS_ANDROIDTV)
  }

  void TearDown() override {
    task_environment_.RunUntilIdle();
#if BUILDFLAG(IS_ANDROIDTV)
    SbStorageDeleteRecord(nullptr);
#else
    user_data_dir_override_.reset();
#endif  // BUILDFLAG(IS_ANDROIDTV)
    cache_dir_override_.reset();
    MigrationManager::ResetMigrationStatusForTesting();
  }

  const base::FilePath& cache_dir() const { return cache_dir_.GetPath(); }
#if BUILDFLAG(IS_ANDROIDTV)
  const base::FilePath& user_data_dir() const {
    return storage_dirs_.user_data_dir();
  }
  const base::FilePath& home_dir() const { return storage_dirs_.home_dir(); }
#else
  const base::FilePath& user_data_dir() const {
    return user_data_dir_.GetPath();
  }
#endif  // BUILDFLAG(IS_ANDROIDTV)

  Task GroupTasks(std::vector<Task> tasks) {
    return MigrationManager::GroupTasks(std::move(tasks));
  }

  std::vector<std::unique_ptr<net::CanonicalCookie>> ToCanonicalCookies(
      const cobalt::storage::Storage& storage) {
    return MigrationManager::ToCanonicalCookies(storage);
  }

  std::vector<std::unique_ptr<std::pair<std::string, std::string>>>
  ToLocalStorageItems(const url::Origin& page_origin,
                      const cobalt::storage::Storage& storage) {
    return MigrationManager::ToLocalStorageItems(page_origin, storage);
  }

  Task CookieTask(content::StoragePartition* partition,
                  std::vector<std::unique_ptr<net::CanonicalCookie>> cookies,
                  scoped_refptr<MigrationState> state) {
    return MigrationManager::CookieTask(PartitionGetter(partition),
                                        std::move(cookies), state);
  }

  Task LocalStorageTask(
      content::StoragePartition* partition,
      const url::Origin& origin,
      std::vector<std::unique_ptr<std::pair<std::string, std::string>>> pairs,
      scoped_refptr<MigrationState> state) {
    return MigrationManager::LocalStorageTask(PartitionGetter(partition),
                                              origin, std::move(pairs), state);
  }

  base::test::TaskEnvironment& task_environment() { return task_environment_; }

 private:
#if BUILDFLAG(IS_ANDROIDTV)
  // Declared before `task_environment_` so `HOME` is only mutated before
  // ThreadPool worker threads start and restored after they shut down.
  ScopedStorageTestDirs storage_dirs_;
#endif  // BUILDFLAG(IS_ANDROIDTV)
  base::test::TaskEnvironment task_environment_{
      base::test::TaskEnvironment::MainThreadType::IO,
      base::test::TaskEnvironment::TimeSource::MOCK_TIME};
  base::ScopedTempDir cache_dir_;
  std::optional<base::ScopedPathOverride> cache_dir_override_;
#if !BUILDFLAG(IS_ANDROIDTV)
  base::ScopedTempDir user_data_dir_;
  std::optional<base::ScopedPathOverride> user_data_dir_override_;
#endif  // !BUILDFLAG(IS_ANDROIDTV)
};

// --- General State and Utility Tests ---

TEST_F(MigrationManagerTest, MigrationStateGetOutcomeTest) {
  // Test no data to migrate.
  auto state = base::MakeRefCounted<MigrationState>();
  state->has_data_to_migrate = false;
  state->read_result = StorageReadResult::kSuccess;
  EXPECT_EQ(MigrationOutcome::kSkipped, state->GetOutcome());

  state->read_result = StorageReadResult::kRecordInvalid;
  EXPECT_EQ(MigrationOutcome::kSkipped, state->GetOutcome());

  state->read_result = StorageReadResult::kParseError;
  EXPECT_EQ(MigrationOutcome::kFailed, state->GetOutcome());

  // Test data to migrate.
  state->has_data_to_migrate = true;

  // Initial success state.
  EXPECT_EQ(MigrationOutcome::kSuccess, state->GetOutcome());

  // Error taking precedence over Success.
  state->UpdateCookieResult(InjectionResult::kError);
  EXPECT_EQ(MigrationOutcome::kFailed, state->GetOutcome());

  // Timeout taking precedence over Error.
  state->UpdateLocalStorageResult(InjectionResult::kTimeout);
  EXPECT_EQ(MigrationOutcome::kTimeout, state->GetOutcome());

  // Verify that an attempt to log a Success doesn't downgrade a Timeout.
  state->UpdateCookieResult(InjectionResult::kSuccess);
  state->UpdateLocalStorageResult(InjectionResult::kSuccess);
  EXPECT_EQ(MigrationOutcome::kTimeout, state->GetOutcome());
}

TEST_F(MigrationManagerTest, ToCanonicalCookiesTest) {
  cobalt::storage::Storage storage;
  std::vector<cobalt::storage::Cookie*> source_cookies;
  auto* cookie1 = storage.add_cookies();
  cookie1->set_name("name");
  cookie1->set_value("value");
  cookie1->set_domain(".example.com");
  cookie1->set_path("/path");
  cookie1->set_creation_time_us(1);
  cookie1->set_expiration_time_us(3);
  cookie1->set_last_access_time_us(5);
  cookie1->set_secure(true);
  cookie1->set_http_only(true);
  source_cookies.push_back(cookie1);

  auto* cookie2 = storage.add_cookies();
  cookie2->set_name("name2");
  cookie2->set_value("value2");
  cookie2->set_domain(".example2.com");
  cookie2->set_path("/path2");
  cookie2->set_creation_time_us(7);
  cookie2->set_expiration_time_us(11);
  cookie2->set_last_access_time_us(13);
  cookie2->set_secure(true);
  cookie2->set_http_only(true);
  source_cookies.push_back(cookie2);

  auto cookies = ToCanonicalCookies(storage);
  EXPECT_EQ(2u, cookies.size());
  for (size_t i = 0; i < 2; i++) {
    EXPECT_EQ(source_cookies[i]->name(), cookies[i]->Name());
    EXPECT_EQ(source_cookies[i]->value(), cookies[i]->Value());
    EXPECT_EQ(source_cookies[i]->domain(), cookies[i]->Domain());
    EXPECT_EQ(source_cookies[i]->path(), cookies[i]->Path());
    EXPECT_EQ(
        source_cookies[i]->creation_time_us(),
        cookies[i]->CreationDate().ToDeltaSinceWindowsEpoch().InMicroseconds());
    EXPECT_EQ(
        source_cookies[i]->expiration_time_us(),
        cookies[i]->ExpiryDate().ToDeltaSinceWindowsEpoch().InMicroseconds());
    EXPECT_EQ(source_cookies[i]->last_access_time_us(),
              cookies[i]
                  ->LastAccessDate()
                  .ToDeltaSinceWindowsEpoch()
                  .InMicroseconds());
    EXPECT_EQ(source_cookies[i]->secure(), cookies[i]->IsSecure());
    EXPECT_EQ(source_cookies[i]->http_only(), cookies[i]->IsHttpOnly());
    EXPECT_EQ(net::CookieSameSite::NO_RESTRICTION, cookies[i]->SameSite());
    EXPECT_TRUE(cookies[i]->Priority());
    EXPECT_FALSE(cookies[i]->IsPartitioned());
    EXPECT_FALSE(cookies[i]->PartitionKey().has_value());
    EXPECT_EQ(net::CookieSourceScheme::kSecure, cookies[i]->SourceScheme());
    EXPECT_EQ(443, cookies[i]->SourcePort());
    EXPECT_TRUE(cookies[i]->IsDomainCookie());
    EXPECT_FALSE(cookies[i]->IsHostCookie());
  }
}

TEST_F(MigrationManagerTest, ToLocalStorageItemsTest) {
  cobalt::storage::Storage storage;

  auto* local_storage1 = storage.add_local_storages();
  local_storage1->set_serialized_origin("https://example1.com");
  auto* local_storage1_entry1 = local_storage1->add_local_storage_entries();
  local_storage1_entry1->set_key("local_storage1_entry1_key");
  local_storage1_entry1->set_value("local_storage1_entry1_value");
  auto* local_storage1_entry2 = local_storage1->add_local_storage_entries();
  local_storage1_entry2->set_key("local_storage1_entry2_key");
  local_storage1_entry2->set_value("local_storage1_entry2_value");

  auto* local_storage2 = storage.add_local_storages();
  local_storage2->set_serialized_origin("https://example2.com");
  auto* local_storage2_entry1 = local_storage2->add_local_storage_entries();
  local_storage2_entry1->set_key("local_storage2_entry1_key");
  local_storage2_entry1->set_value("local_storage2_entry1_value");
  auto* local_storage2_entry2 = local_storage2->add_local_storage_entries();
  local_storage2_entry2->set_key("local_storage2_entry2_key");
  local_storage2_entry2->set_value("local_storage2_entry2_value");

  auto* local_storage3 = storage.add_local_storages();
  local_storage3->set_serialized_origin("http://example2.com");
  auto* local_storage3_entry1 = local_storage3->add_local_storage_entries();
  local_storage3_entry1->set_key("local_storage3_entry1_key");
  local_storage3_entry1->set_value("local_storage3_entry1_value");
  auto* local_storage3_entry2 = local_storage3->add_local_storage_entries();
  local_storage3_entry2->set_key("local_storage3_entry2_key");
  local_storage3_entry2->set_value("local_storage3_entry2_value");

  auto* local_storage4 = storage.add_local_storages();
  local_storage4->set_serialized_origin("https://example1.com");
  auto* local_storage4_entry1 = local_storage4->add_local_storage_entries();
  local_storage4_entry1->set_key("local_storage4_entry1_key");
  local_storage4_entry1->set_value("local_storage4_entry1_value");
  auto* local_storage4_entry2 = local_storage4->add_local_storage_entries();
  local_storage4_entry2->set_key("local_storage4_entry2_key");
  local_storage4_entry2->set_value("local_storage4_entry2_value");

  auto actual1 = ToLocalStorageItems(
      url::Origin::Create(GURL("https://example1.com")), storage);
  EXPECT_EQ(4u, actual1.size());
  EXPECT_EQ("local_storage1_entry1_key", actual1[0]->first);
  EXPECT_EQ("local_storage1_entry1_value", actual1[0]->second);
  EXPECT_EQ("local_storage1_entry2_key", actual1[1]->first);
  EXPECT_EQ("local_storage1_entry2_value", actual1[1]->second);
  EXPECT_EQ("local_storage4_entry1_key", actual1[2]->first);
  EXPECT_EQ("local_storage4_entry1_value", actual1[2]->second);
  EXPECT_EQ("local_storage4_entry2_key", actual1[3]->first);
  EXPECT_EQ("local_storage4_entry2_value", actual1[3]->second);

  auto actual2 = ToLocalStorageItems(
      url::Origin::Create(GURL("https://example2.com")), storage);
  EXPECT_EQ(2u, actual2.size());
  EXPECT_EQ("local_storage2_entry1_key", actual2[0]->first);
  EXPECT_EQ("local_storage2_entry1_value", actual2[0]->second);
  EXPECT_EQ("local_storage2_entry2_key", actual2[1]->first);
  EXPECT_EQ("local_storage2_entry2_value", actual2[1]->second);

  auto actual3 = ToLocalStorageItems(
      url::Origin::Create(GURL("http://example2.com")), storage);
  EXPECT_TRUE(actual3.empty());
}

TEST_F(MigrationManagerTest, VerifyGroupTasksRunsCallbacksSequentially) {
  constexpr uint32_t kTaskCount = 100;
  std::vector<Task> tasks;
  std::vector<int> collected_values;
  for (uint32_t i = 0; i < kTaskCount; i++) {
    tasks.push_back(base::BindOnce(
        [](std::vector<int>& collected_values, uint32_t i,
           base::OnceClosure callback) {
          collected_values.push_back(static_cast<int>(i));
          std::move(callback).Run();
        },
        std::ref(collected_values), i));
  }
  EXPECT_TRUE(collected_values.empty());
  Task grouped_task = GroupTasks(std::move(tasks));
  std::move(grouped_task).Run(base::DoNothing());
  base::RunLoop().RunUntilIdle();
  std::vector<int> expected_values(static_cast<size_t>(kTaskCount));
  std::iota(expected_values.begin(), expected_values.end(), 0);
  EXPECT_THAT(collected_values, ::testing::ElementsAreArray(expected_values));
}

// --- Cookie Task Tests ---

TEST_F(MigrationManagerTest, CookieTaskTest) {
  MockStoragePartition partition;
  auto state = base::MakeRefCounted<MigrationState>();

  std::vector<std::unique_ptr<net::CanonicalCookie>> cookies;
  cookies.push_back(net::CanonicalCookie::CreateUnsafeCookieForTesting(
      "name", "value", ".example.com", "/path", base::Time(), base::Time(),
      base::Time(), base::Time(), true, true,
      net::CookieSameSite::NO_RESTRICTION, net::COOKIE_PRIORITY_DEFAULT));

  Task task = CookieTask(static_cast<content::StoragePartition*>(&partition),
                         std::move(cookies), state);

  base::RunLoop run_loop;
  std::move(task).Run(run_loop.QuitClosure());
  run_loop.Run();

  EXPECT_EQ(InjectionResult::kSuccess, state->cookie_result.load());
  EXPECT_EQ(1, partition.cookie_manager().set_canonical_cookie_call_count());
}

TEST_F(MigrationManagerTest, CookieTaskFailureTest) {
  MockStoragePartition partition;
  partition.cookie_manager().set_should_fail(true);
  auto state = base::MakeRefCounted<MigrationState>();

  std::vector<std::unique_ptr<net::CanonicalCookie>> cookies;
  cookies.push_back(net::CanonicalCookie::CreateUnsafeCookieForTesting(
      "name", "value", ".example.com", "/path", base::Time(), base::Time(),
      base::Time(), base::Time(), true, true,
      net::CookieSameSite::NO_RESTRICTION, net::COOKIE_PRIORITY_DEFAULT));

  Task task = CookieTask(static_cast<content::StoragePartition*>(&partition),
                         std::move(cookies), state);

  base::RunLoop run_loop;
  std::move(task).Run(run_loop.QuitClosure());
  run_loop.Run();

  EXPECT_EQ(InjectionResult::kError, state->cookie_result.load());
}

TEST_F(MigrationManagerTest, CookieTaskTimeoutTest) {
  MockStoragePartition partition;
  partition.cookie_manager().set_should_hang(true);
  auto state = base::MakeRefCounted<MigrationState>();

  std::vector<std::unique_ptr<net::CanonicalCookie>> cookies;
  cookies.push_back(net::CanonicalCookie::CreateUnsafeCookieForTesting(
      "name", "value", ".example.com", "/path", base::Time(), base::Time(),
      base::Time(), base::Time(), true, true,
      net::CookieSameSite::NO_RESTRICTION, net::COOKIE_PRIORITY_DEFAULT));

  Task task = CookieTask(static_cast<content::StoragePartition*>(&partition),
                         std::move(cookies), state);

  base::RunLoop run_loop;
  std::move(task).Run(run_loop.QuitClosure());

  task_environment().FastForwardBy(base::Seconds(3));

  EXPECT_EQ(InjectionResult::kTimeout, state->cookie_result.load());
}

// --- Local Storage Task Tests ---

TEST_F(MigrationManagerTest, LocalStorageTaskTest) {
  MockStoragePartition partition;
  auto state = base::MakeRefCounted<MigrationState>();

  std::vector<std::unique_ptr<std::pair<std::string, std::string>>> pairs;
  pairs.push_back(
      std::make_unique<std::pair<std::string, std::string>>("key1", "value1"));
  pairs.push_back(
      std::make_unique<std::pair<std::string, std::string>>("key2", "value2"));

  url::Origin origin = url::Origin::Create(GURL("https://example.com"));

  Task task =
      LocalStorageTask(static_cast<content::StoragePartition*>(&partition),
                       origin, std::move(pairs), state);

  base::RunLoop run_loop;
  std::move(task).Run(run_loop.QuitClosure());
  run_loop.Run();

  EXPECT_EQ(InjectionResult::kSuccess, state->local_storage_result.load());
  EXPECT_EQ(2, partition.local_storage_control().put_call_count());
  EXPECT_EQ(1, partition.local_storage_control().flush_call_count());
  for (const std::string& source :
       partition.local_storage_control().storage_area().put_sources()) {
    EXPECT_EQ("migration\n", source);
  }
}

TEST_F(MigrationManagerTest, LocalStorageTaskTimeoutTest) {
  MockStoragePartition partition;
  partition.local_storage_control().storage_area().set_should_hang(true);
  auto state = base::MakeRefCounted<MigrationState>();

  std::vector<std::unique_ptr<std::pair<std::string, std::string>>> pairs;
  pairs.push_back(
      std::make_unique<std::pair<std::string, std::string>>("key1", "value1"));

  bool done = false;
  Task task =
      LocalStorageTask(static_cast<content::StoragePartition*>(&partition),
                       url::Origin::Create(GURL("https://example.com")),
                       std::move(pairs), state);
  std::move(task).Run(base::BindOnce([](bool* flag) { *flag = true; }, &done));

  task_environment().FastForwardBy(base::Seconds(3));
  EXPECT_TRUE(done);
  EXPECT_EQ(InjectionResult::kTimeout, state->local_storage_result.load());
}

TEST_F(MigrationManagerTest, LocalStorageTaskDisconnectTest) {
  MockStoragePartition partition;
  partition.local_storage_control().storage_area().set_should_hang(true);
  auto state = base::MakeRefCounted<MigrationState>();

  std::vector<std::unique_ptr<std::pair<std::string, std::string>>> pairs;
  pairs.push_back(
      std::make_unique<std::pair<std::string, std::string>>("key1", "value1"));

  bool done = false;
  Task task =
      LocalStorageTask(static_cast<content::StoragePartition*>(&partition),
                       url::Origin::Create(GURL("https://example.com")),
                       std::move(pairs), state);
  std::move(task).Run(base::BindOnce([](bool* flag) { *flag = true; }, &done));
  task_environment().RunUntilIdle();
  ASSERT_FALSE(done);

  partition.local_storage_control().storage_area().CloseReceivers();
  task_environment().RunUntilIdle();
  EXPECT_TRUE(done);
  EXPECT_EQ(InjectionResult::kError, state->local_storage_result.load());
}

TEST_F(MigrationManagerTest, LocalStorageTaskFailureTest) {
  MockStoragePartition partition;
  partition.local_storage_control().set_should_fail(true);
  auto state = base::MakeRefCounted<MigrationState>();

  std::vector<std::unique_ptr<std::pair<std::string, std::string>>> pairs;
  pairs.push_back(
      std::make_unique<std::pair<std::string, std::string>>("key1", "value1"));

  url::Origin origin = url::Origin::Create(GURL("https://example.com"));

  Task task =
      LocalStorageTask(static_cast<content::StoragePartition*>(&partition),
                       origin, std::move(pairs), state);

  base::RunLoop run_loop;
  std::move(task).Run(run_loop.QuitClosure());
  run_loop.Run();

  EXPECT_EQ(InjectionResult::kError, state->local_storage_result.load());
}

// --- Rollback compatibility tests ---

TEST_F(MigrationManagerTest, GetApplicationKeyMatchesC25) {
  // base64url("https://www.youtube.com/tv") with padding; query/ref ignored.
  EXPECT_EQ("aHR0cHM6Ly93d3cueW91dHViZS5jb20vdHY=",
            GetApplicationKey(GURL("https://www.youtube.com/tv")));
  EXPECT_EQ("aHR0cHM6Ly93d3cueW91dHViZS5jb20vdHY=",
            GetApplicationKey(GURL("https://www.youtube.com/tv?launch=x#r")));
}

#if BUILDFLAG(IS_ANDROIDTV)
// The optimized migration path is Android TV only (see kOptimizeMigration).
namespace {

size_t CountStarboardStorageFiles(const base::FilePath& dir) {
  size_t count = 0;
  base::FileEnumerator enumerator(dir, /*recursive=*/false,
                                  base::FileEnumerator::FILES,
                                  FILE_PATH_LITERAL(".starboard*.storage"));
  while (!enumerator.Next().empty()) {
    ++count;
  }
  return count;
}

}  // namespace

TEST_F(MigrationManagerTest,
       OptimizationSkipsMissingRecordAndPersistsSentinelInUserData) {
  MockStoragePartition partition;
  partition.set_path(user_data_dir());
  base::HistogramTester histograms;

  base::RunLoop run_loop;
  MigrationManager::RunMigration(PartitionGetter(&partition),
                                 run_loop.QuitClosure());
  run_loop.Run();
  task_environment().RunUntilIdle();

  histograms.ExpectUniqueSample("Cobalt.StorageMigration.Outcome",
                                MigrationOutcome::kSkipped, 1);
  histograms.ExpectUniqueSample("Cobalt.StorageMigration.ReadResult",
                                StorageReadResult::kRecordInvalid, 1);
  histograms.ExpectUniqueSample("Cobalt.StorageMigration.SentinelWriteResult",
                                SentinelWriteResult::kSuccess, 1);
  EXPECT_EQ(CountStarboardStorageFiles(home_dir()), 0u);

  const base::FilePath user_data_sentinel =
      user_data_dir().AppendASCII("migration_completed.txt");
  const base::FilePath cache_sentinel =
      base::PathService::CheckedGet(base::DIR_CACHE)
          .AppendASCII("migration_completed.txt");
  EXPECT_TRUE(base::PathExists(user_data_sentinel));
  EXPECT_FALSE(base::PathExists(cache_sentinel));

  // Clearing DIR_CACHE does not re-trigger migration on subsequent launches.
  ASSERT_TRUE(base::DeletePathRecursively(
      base::PathService::CheckedGet(base::DIR_CACHE)));
  ASSERT_TRUE(
      base::CreateDirectory(base::PathService::CheckedGet(base::DIR_CACHE)));

  base::HistogramTester second_launch;
  base::RunLoop second_loop;
  MigrationManager::RunMigration(PartitionGetter(&partition),
                                 second_loop.QuitClosure());
  second_loop.Run();
  second_launch.ExpectUniqueSample("Cobalt.StorageMigration.Outcome",
                                   MigrationOutcome::kFastPath, 1);
}

TEST_F(MigrationManagerTest,
       OptimizationBackfillsLegacyCacheSentinelOnceAndSurvivesCacheClear) {
  const base::FilePath legacy_sentinel =
      base::PathService::CheckedGet(base::DIR_CACHE)
          .AppendASCII("migration_completed.txt");
  const base::FilePath user_data_sentinel =
      user_data_dir().AppendASCII("migration_completed.txt");
  ASSERT_TRUE(base::WriteFile(legacy_sentinel, "0-0-0"));

  MockStoragePartition partition;
  partition.set_path(user_data_dir());
  {
    base::HistogramTester histograms;
    base::RunLoop run_loop;
    MigrationManager::RunMigration(PartitionGetter(&partition),
                                   run_loop.QuitClosure());
    run_loop.Run();
    task_environment().RunUntilIdle();

    histograms.ExpectUniqueSample("Cobalt.StorageMigration.Outcome",
                                  MigrationOutcome::kFastPath, 1);
    histograms.ExpectUniqueSample("Cobalt.StorageMigration.SentinelWriteResult",
                                  SentinelWriteResult::kSuccess, 1);
    EXPECT_TRUE(base::PathExists(user_data_sentinel));
  }

  // Launch 2 (even before DIR_CACHE is cleared): UserData sentinel
  // short-circuits without re-running backfill.
  {
    base::HistogramTester histograms;
    base::RunLoop run_loop;
    MigrationManager::RunMigration(PartitionGetter(&partition),
                                   run_loop.QuitClosure());
    run_loop.Run();
    task_environment().RunUntilIdle();

    histograms.ExpectUniqueSample("Cobalt.StorageMigration.Outcome",
                                  MigrationOutcome::kFastPath, 1);
    histograms.ExpectTotalCount("Cobalt.StorageMigration.SentinelWriteResult",
                                0);
  }

  // Launch 3 after DIR_CACHE wipe: stays on FastPath.
  ASSERT_TRUE(base::DeleteFile(legacy_sentinel));
  {
    base::HistogramTester histograms;
    base::RunLoop run_loop;
    MigrationManager::RunMigration(PartitionGetter(&partition),
                                   run_loop.QuitClosure());
    run_loop.Run();
    histograms.ExpectUniqueSample("Cobalt.StorageMigration.Outcome",
                                  MigrationOutcome::kFastPath, 1);
  }
}

TEST_F(MigrationManagerTest,
       OptimizationFlagsTruncatedHeaderAndMigratesDefaultFallbackRecord) {
  MockStoragePartition partition;
  partition.set_path(user_data_dir());
  const base::FilePath user_data_sentinel =
      user_data_dir().AppendASCII("migration_completed.txt");

  // 1. Truncated 2-byte default record still reports kSizeTooSmall / kFailed.
  {
    starboard::StorageRecord default_record;
    ASSERT_TRUE(default_record.Write("SA", 2));
    default_record.Close();

    base::HistogramTester histograms;
    base::RunLoop run_loop;
    MigrationManager::RunMigration(PartitionGetter(&partition),
                                   run_loop.QuitClosure());
    run_loop.Run();
    task_environment().RunUntilIdle();

    histograms.ExpectUniqueSample("Cobalt.StorageMigration.ReadResult",
                                  StorageReadResult::kSizeTooSmall, 1);
    histograms.ExpectUniqueSample("Cobalt.StorageMigration.Outcome",
                                  MigrationOutcome::kFailed, 1);
    EXPECT_EQ(CountStarboardStorageFiles(home_dir()), 0u);
  }

  // 2. Valid SAV1 payload in the fallback default record migrates cookies +
  // localStorage even when no partitioned record exists.
  ASSERT_TRUE(base::DeleteFile(user_data_sentinel));
  {
    cobalt::storage::Storage storage;
    auto* cookie = storage.add_cookies();
    cookie->set_name("SID");
    cookie->set_value("token");
    cookie->set_domain(".youtube.com");
    cookie->set_path("/tv");
    cookie->set_creation_time_us(100);
    cookie->set_expiration_time_us(200);
    cookie->set_last_access_time_us(150);
    cookie->set_secure(true);
    cookie->set_http_only(true);
    auto* ls = storage.add_local_storages();
    ls->set_serialized_origin("https://www.youtube.com");
    auto* entry = ls->add_local_storage_entries();
    entry->set_key("auth");
    entry->set_value("ok");

    std::string payload = "SAV1" + storage.SerializeAsString();
    starboard::StorageRecord default_record;
    ASSERT_TRUE(default_record.Write(payload.data(), payload.size()));
    default_record.Close();

    base::HistogramTester histograms;
    base::RunLoop run_loop;
    MigrationManager::RunMigration(PartitionGetter(&partition),
                                   run_loop.QuitClosure());
    run_loop.Run();
    task_environment().RunUntilIdle();

    histograms.ExpectUniqueSample("Cobalt.StorageMigration.Outcome",
                                  MigrationOutcome::kSuccess, 1);
    EXPECT_EQ(1, partition.cookie_manager().set_canonical_cookie_call_count());
    EXPECT_EQ(1, partition.local_storage_control().put_call_count());
    EXPECT_EQ(CountStarboardStorageFiles(home_dir()), 0u);
    EXPECT_TRUE(base::PathExists(user_data_sentinel));
  }
}

TEST_F(MigrationManagerTest,
       OptimizationSkipsBackfillWhenPartitionPathIsEmpty) {
  const base::FilePath legacy_sentinel =
      base::PathService::CheckedGet(base::DIR_CACHE)
          .AppendASCII("migration_completed.txt");
  ASSERT_TRUE(base::WriteFile(legacy_sentinel, "0-0-0"));

  MockStoragePartition partition;
  base::HistogramTester histograms;
  base::RunLoop run_loop;
  MigrationManager::RunMigration(PartitionGetter(&partition),
                                 run_loop.QuitClosure());
  run_loop.Run();
  task_environment().RunUntilIdle();

  histograms.ExpectUniqueSample("Cobalt.StorageMigration.Outcome",
                                MigrationOutcome::kFastPath, 1);
  histograms.ExpectTotalCount("Cobalt.StorageMigration.SentinelWriteResult", 0);
}

// Journey: Fresh Android TV launch with a non-default --url skips migration
// and prunes the 0-byte partitioned record without falling back to the
// unpartitioned default record.
TEST_F(MigrationManagerTest,
       OptimizationSkipsMissingRecordForNonDefaultUrlWithoutFallback) {
  // Seed a malformed default record to confirm the non-default URL does not
  // fall back to it (which would otherwise emit kSizeTooSmall / kFailed).
  starboard::StorageRecord default_record;
  ASSERT_TRUE(default_record.Write("SA", 2));
  default_record.Close();

  base::test::ScopedCommandLine cmd_line;
  cmd_line.GetProcessCommandLine()->AppendSwitchASCII(
      switches::kInitialURL, "https://www.youtube.com/tv/custom");
  MockStoragePartition partition;
  partition.set_path(user_data_dir());
  base::HistogramTester histograms;

  base::RunLoop run_loop;
  MigrationManager::RunMigration(PartitionGetter(&partition),
                                 run_loop.QuitClosure());
  run_loop.Run();
  task_environment().RunUntilIdle();

  histograms.ExpectUniqueSample("Cobalt.StorageMigration.ReadResult",
                                StorageReadResult::kRecordInvalid, 1);
  histograms.ExpectUniqueSample("Cobalt.StorageMigration.Outcome",
                                MigrationOutcome::kSkipped, 1);
  EXPECT_EQ(CountStarboardStorageFiles(home_dir()), 0u);
}
#endif  // BUILDFLAG(IS_ANDROIDTV)

#if BUILDFLAG(IS_STARBOARD)
namespace {

class InMemoryStorageRecords {
 public:
  StorageRecordCallbacks AsCallbacks() {
    StorageRecordCallbacks cb;
    cb.read = base::BindRepeating(&InMemoryStorageRecords::Read,
                                  base::Unretained(this));
    cb.write = base::BindRepeating(&InMemoryStorageRecords::Write,
                                   base::Unretained(this));
    cb.remove = base::BindRepeating(&InMemoryStorageRecords::Remove,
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

 private:
  base::expected<std::string, StorageRecordReadError> Read(
      const std::string& name,
      size_t max_bytes) {
    base::AutoLock lock(lock_);
    auto it = records_.find(name);
    if (it == records_.end() || it->second.empty()) {
      return base::unexpected(StorageRecordReadError::kAbsentOrEmpty);
    }
    if (it->second.size() > max_bytes) {
      return base::unexpected(StorageRecordReadError::kTooLarge);
    }
    return it->second;
  }

  bool Write(const std::string& name, const std::string& bytes) {
    base::AutoLock lock(lock_);
    records_[name] = bytes;
    return true;
  }

  bool Remove(const std::string& name) {
    base::AutoLock lock(lock_);
    return records_.erase(name) > 0;
  }

  mutable base::Lock lock_;
  std::map<std::string, std::string> records_;
};

ReconcileResult RunMigrationSync(content::StoragePartition* partition) {
  ReconcileResult out;
  base::RunLoop run_loop;
  MigrationManager::RunMigration(
      PartitionGetter(partition),
      base::BindOnce(
          [](ReconcileResult* out, base::OnceClosure quit,
             ReconcileResult result) {
            *out = std::move(result);
            std::move(quit).Run();
          },
          &out, run_loop.QuitClosure()));
  run_loop.Run();
  return out;
}

}  // namespace

TEST_F(MigrationManagerTest, LegacyStorageRecordRoundTripsThroughImporter) {
  constexpr char kIds[] = "yt.leanback.default::available-identities";
  constexpr char kLast[] = "yt.leanback.default::last-identity-used";
  url::Origin origin = url::Origin::Create(GURL("https://www.youtube.com/tv"));
  std::string record = SerializeLegacyStorageRecord(
      origin, {{kIds, "{\"data\":{\"g\":1}}"}, {kLast, "{\"data\":\"g\"}"}});
  ASSERT_EQ("SAV1", record.substr(0, 4));
  cobalt::storage::Storage storage;
  ASSERT_TRUE(storage.ParseFromString(record.substr(4)));

  auto items = ToLocalStorageItems(origin, storage);
  ASSERT_EQ(2u, items.size());
  std::map<std::string, std::string> got;
  for (const auto& item : items) {
    got[item->first] = item->second;
  }
  EXPECT_EQ("{\"data\":{\"g\":1}}", got[kIds]);
  EXPECT_EQ("{\"data\":\"g\"}", got[kLast]);
}

TEST_F(MigrationManagerTest, RunMigrationKeepsNamedRecordDeletesFallback) {
  InMemoryStorageRecords records;
  ScopedStorageRecordCallbacksForTesting scoped_callbacks(
      records.AsCallbacks());
  base::test::ScopedCommandLine command_line;
  const GURL url("https://127.0.0.1:8443/tv/");
  command_line.GetProcessCommandLine()->AppendSwitchASCII(switches::kInitialURL,
                                                          url.spec());

  const std::string named_key = GetApplicationKey(url);
  records.Seed(named_key, "SAV1");
  records.Seed("", "SAV1");

  MockStoragePartition partition;
  ReconcileResult result = RunMigrationSync(&partition);
  task_environment().RunUntilIdle();

  EXPECT_TRUE(result.ok);
  EXPECT_EQ("SAV1", records.Get(named_key));
  EXPECT_FALSE(records.Get("").has_value());
}

TEST_F(MigrationManagerTest,
       RunMigrationSkipsMissingRecordAndWritesUserDataSentinel) {
  InMemoryStorageRecords records;
  ScopedStorageRecordCallbacksForTesting scoped_callbacks(
      records.AsCallbacks());
  MockStoragePartition partition;
  base::HistogramTester histograms;

  ReconcileResult result = RunMigrationSync(&partition);
  task_environment().RunUntilIdle();

  EXPECT_TRUE(result.ok);
  histograms.ExpectUniqueSample("Cobalt.StorageMigration.ReadResult",
                                StorageReadResult::kRecordInvalid, 1);
  histograms.ExpectUniqueSample("Cobalt.StorageMigration.Outcome",
                                MigrationOutcome::kSkipped, 1);
  histograms.ExpectUniqueSample("Cobalt.StorageMigration.SentinelWriteResult",
                                SentinelWriteResult::kSuccess, 1);
  EXPECT_TRUE(
      base::PathExists(user_data_dir().Append(kMigrationSentinelFileName)));
  EXPECT_FALSE(
      base::PathExists(cache_dir().Append(kMigrationSentinelFileName)));

  ASSERT_TRUE(base::DeletePathRecursively(cache_dir()));
  ASSERT_TRUE(base::CreateDirectory(cache_dir()));

  base::HistogramTester second_launch;
  ReconcileResult second_result = RunMigrationSync(&partition);
  task_environment().RunUntilIdle();
  EXPECT_TRUE(second_result.ok);
  second_launch.ExpectUniqueSample("Cobalt.StorageMigration.Outcome",
                                   MigrationOutcome::kFastPath, 1);
}

TEST_F(MigrationManagerTest,
       RunMigrationSkipsMissingRecordForNonDefaultUrlWithoutFallback) {
  InMemoryStorageRecords records;
  ScopedStorageRecordCallbacksForTesting scoped_callbacks(
      records.AsCallbacks());
  records.Seed("", "SA");

  base::test::ScopedCommandLine command_line;
  command_line.GetProcessCommandLine()->AppendSwitchASCII(
      switches::kInitialURL, "https://www.youtube.com/tv/custom");
  MockStoragePartition partition;
  base::HistogramTester histograms;

  ReconcileResult result = RunMigrationSync(&partition);
  task_environment().RunUntilIdle();

  EXPECT_TRUE(result.ok);
  histograms.ExpectUniqueSample("Cobalt.StorageMigration.ReadResult",
                                StorageReadResult::kRecordInvalid, 1);
  histograms.ExpectUniqueSample("Cobalt.StorageMigration.Outcome",
                                MigrationOutcome::kSkipped, 1);
  EXPECT_FALSE(records.Get("").has_value());
  EXPECT_TRUE(
      base::PathExists(user_data_dir().Append(kMigrationSentinelFileName)));
}

TEST_F(MigrationManagerTest,
       SentinelColocatedInUserDataAndDeletesStaleCredentialsOnEmptyRecord) {
  InMemoryStorageRecords records;
  ScopedStorageRecordCallbacksForTesting scoped_callbacks(
      records.AsCallbacks());
  base::test::ScopedCommandLine command_line;
  const GURL url("https://127.0.0.1:8443/tv/");
  command_line.GetProcessCommandLine()->AppendSwitchASCII(switches::kInitialURL,
                                                          url.spec());
  records.Seed(GetApplicationKey(url), "SAV1");

  MockStoragePartition partition;
  partition.set_path(user_data_dir());
  auto& area_data = partition.local_storage_control().storage_area().data();
  const auto kIdsKey =
      EncodeLocalStorageString("yt.leanback.default::available-identities");
  const auto kLastKey =
      EncodeLocalStorageString("yt.leanback.default::last-identity-used");
  const auto kTokensKey = EncodeLocalStorageString(kCachedAccessTokensKey);
  area_data[kIdsKey] = EncodeLocalStorageString("stale-ids");
  area_data[kLastKey] = EncodeLocalStorageString("stale-last");
  area_data[kTokensKey] = EncodeLocalStorageString("stale-tokens");

  ReconcileResult result = RunMigrationSync(&partition);
  task_environment().RunUntilIdle();

  EXPECT_TRUE(result.ok);
  EXPECT_TRUE(
      base::PathExists(user_data_dir().Append(kMigrationSentinelFileName)))
      << "Sentinel must be written inside SHELL_DIR_USER_DATA.";
  EXPECT_EQ(0u, area_data.count(kIdsKey))
      << "Stale available-identities must be deleted on signed-out SAV1.";
  EXPECT_EQ(0u, area_data.count(kLastKey))
      << "Stale last-identity-used must be deleted on signed-out SAV1.";
  EXPECT_EQ(0u, area_data.count(kTokensKey))
      << "Stale cached-access-tokens must be deleted on signed-out SAV1.";
}

TEST_F(MigrationManagerTest,
       NonFastPathPrunesStaleMirroredKeysWhenHasDataToMigrate) {
  InMemoryStorageRecords records;
  ScopedStorageRecordCallbacksForTesting scoped_callbacks(
      records.AsCallbacks());
  base::test::ScopedCommandLine command_line;
  const GURL url("https://127.0.0.1:8443/tv/");
  const url::Origin origin = url::Origin::Create(url);
  command_line.GetProcessCommandLine()->AppendSwitchASCII(switches::kInitialURL,
                                                          url.spec());

  constexpr char kIds[] = "yt.leanback.default::available-identities";
  constexpr char kParentCode[] = "yt.leanback.default::PARENT_CODE";
  constexpr char kPref[] = "yt.leanback.default::some-preference";
  records.Seed(GetApplicationKey(url),
               SerializeLegacyStorageRecord(origin, {{kIds, "new-ids"}}));

  MockStoragePartition partition;
  auto& area = partition.local_storage_control().storage_area();
  area.data()[EncodeLocalStorageString(kIds)] =
      EncodeLocalStorageString("old-ids");
  area.data()[EncodeLocalStorageString(kParentCode)] =
      EncodeLocalStorageString("stale-pin");
  area.data()[EncodeLocalStorageString(kCachedAccessTokensKey)] =
      EncodeLocalStorageString("stale-tok");
  area.data()[EncodeLocalStorageString(kPref)] =
      EncodeLocalStorageString("keep-pref");

  ReconcileResult result = RunMigrationSync(&partition);
  task_environment().RunUntilIdle();

  EXPECT_TRUE(result.ok);
  EXPECT_EQ(EncodeLocalStorageString("new-ids"),
            area.data()[EncodeLocalStorageString(kIds)]);
  EXPECT_EQ(0u, area.data().count(EncodeLocalStorageString(kParentCode)));
  EXPECT_EQ(
      0u, area.data().count(EncodeLocalStorageString(kCachedAccessTokensKey)));
  EXPECT_EQ(EncodeLocalStorageString("keep-pref"),
            area.data()[EncodeLocalStorageString(kPref)]);
  ASSERT_FALSE(area.delete_sources().empty());
  for (const std::string& source : area.delete_sources()) {
    EXPECT_EQ(kReconcileSource, source);
  }
}

TEST_F(MigrationManagerTest, PromotesLegacyCacheSentinelAndDigestToUserData) {
  InMemoryStorageRecords records;
  ScopedStorageRecordCallbacksForTesting scoped_callbacks(
      records.AsCallbacks());
  base::test::ScopedCommandLine command_line;
  const GURL url("https://127.0.0.1:8443/tv/");
  command_line.GetProcessCommandLine()->AppendSwitchASCII(switches::kInitialURL,
                                                          url.spec());
  const std::string record = "SAV1";
  const std::string digest = ComputeLegacyRecordDigest(record);
  records.Seed(GetApplicationKey(url), record);

  const base::FilePath legacy_sentinel =
      cache_dir().Append(kMigrationSentinelFileName);
  const base::FilePath legacy_digest =
      cache_dir().Append(kLegacyRecordDigestFileName);
  ASSERT_TRUE(base::WriteFile(legacy_sentinel, "0-0-0"));
  ASSERT_TRUE(base::WriteFile(legacy_digest, digest));

  MockStoragePartition partition;
  base::HistogramTester histograms;
  ReconcileResult result = RunMigrationSync(&partition);
  task_environment().RunUntilIdle();

  EXPECT_TRUE(result.ok);
  EXPECT_EQ(digest, result.verified_on_disk_digest);
  histograms.ExpectUniqueSample("Cobalt.StorageMigration.Outcome",
                                MigrationOutcome::kFastPath, 1);
  histograms.ExpectTotalCount("Cobalt.StorageMigration.FastPathDuration", 1);

  std::string promoted_sentinel;
  std::string promoted_digest;
  ASSERT_TRUE(base::ReadFileToString(
      user_data_dir().Append(kMigrationSentinelFileName), &promoted_sentinel));
  ASSERT_TRUE(base::ReadFileToString(
      user_data_dir().Append(kLegacyRecordDigestFileName), &promoted_digest));
  EXPECT_EQ("0-0-0", promoted_sentinel);
  EXPECT_EQ(digest, promoted_digest);
  EXPECT_FALSE(base::PathExists(legacy_sentinel));
  EXPECT_FALSE(base::PathExists(legacy_digest));
}

TEST_F(MigrationManagerTest, FastPathRetriesDeletingStrandedFallbackRecord) {
  InMemoryStorageRecords records;
  ScopedStorageRecordCallbacksForTesting scoped_callbacks(
      records.AsCallbacks());
  base::test::ScopedCommandLine command_line;
  const GURL url("https://127.0.0.1:8443/tv/");
  command_line.GetProcessCommandLine()->AppendSwitchASCII(switches::kInitialURL,
                                                          url.spec());

  ASSERT_TRUE(base::WriteFile(
      user_data_dir().Append(kMigrationSentinelFileName), "0-0-0"));
  records.Seed("", "SAV1");

  MockStoragePartition partition;
  ReconcileResult result = RunMigrationSync(&partition);
  task_environment().RunUntilIdle();

  EXPECT_TRUE(result.ok);
  EXPECT_FALSE(records.Get("").has_value())
      << "Fast-path startup must retry deleting stranded fallback record.";
}

#if !BUILDFLAG(IS_COBALT_HERMETIC_BUILD)
TEST_F(MigrationManagerTest, FallbackDeleteDoesNotOpenWithOCreat) {
  base::ScopedTempDir home;
  ASSERT_TRUE(home.CreateUniqueTempDir());
  base::ScopedEnvironmentVariableOverride home_override("HOME",
                                                        home.GetPath().value());
  const base::FilePath fallback = home.GetPath().Append(".starboard.storage");
  ASSERT_FALSE(base::PathExists(fallback));

  EXPECT_FALSE(GetStorageRecordCallbacks().remove.Run(""));
  EXPECT_FALSE(base::PathExists(fallback));
}
#endif  // !BUILDFLAG(IS_COBALT_HERMETIC_BUILD)

TEST_F(MigrationManagerTest,
       DigestPromotionFailureLeavesLegacyMarkersIntactAndReturnsNotOk) {
  InMemoryStorageRecords records;
  ScopedStorageRecordCallbacksForTesting scoped_callbacks(
      records.AsCallbacks());
  base::test::ScopedCommandLine command_line;
  const GURL url("https://127.0.0.1:8443/tv/");
  command_line.GetProcessCommandLine()->AppendSwitchASCII(switches::kInitialURL,
                                                          url.spec());

  const base::FilePath legacy_sentinel =
      cache_dir().Append(kMigrationSentinelFileName);
  const base::FilePath legacy_digest =
      cache_dir().Append(kLegacyRecordDigestFileName);
  ASSERT_TRUE(base::WriteFile(legacy_sentinel, "0-0-0"));
  // Exceeds the 128-byte cap read during legacy metadata promotion.
  ASSERT_TRUE(base::WriteFile(legacy_digest, std::string(200, 'A')));

  MockStoragePartition partition;
  ReconcileResult result = RunMigrationSync(&partition);
  task_environment().RunUntilIdle();

  EXPECT_FALSE(result.ok);
  EXPECT_FALSE(
      base::PathExists(user_data_dir().Append(kMigrationSentinelFileName)));
  EXPECT_FALSE(
      base::PathExists(user_data_dir().Append(kLegacyRecordDigestFileName)));
  EXPECT_TRUE(base::PathExists(legacy_sentinel));
  EXPECT_TRUE(base::PathExists(legacy_digest));
}

TEST_F(MigrationManagerTest, KillSwitchSkipsLaunchOneCleanup) {
  base::test::ScopedFeatureList features;
  features.InitAndDisableFeature(features::kCobaltLegacyRollbackRecord);
  InMemoryStorageRecords records;
  ScopedStorageRecordCallbacksForTesting scoped_callbacks(
      records.AsCallbacks());
  base::test::ScopedCommandLine command_line;
  const GURL url("https://127.0.0.1:8443/tv/");
  command_line.GetProcessCommandLine()->AppendSwitchASCII(switches::kInitialURL,
                                                          url.spec());
  const std::string named_key = GetApplicationKey(url);
  records.Seed(named_key, "SAV1");
  records.Seed("", "SAV1");

  MockStoragePartition partition;
  ReconcileResult result = RunMigrationSync(&partition);
  task_environment().RunUntilIdle();

  EXPECT_TRUE(result.ok);
  EXPECT_EQ("SAV1", records.Get(named_key));
  EXPECT_EQ("SAV1", records.Get(""));
  EXPECT_FALSE(records.Get(kC27CleanupManifestRecordName).has_value());
}

TEST_F(MigrationManagerTest, TruncatedRecordReturnsNotOkOnLaunchOne) {
  base::HistogramTester histograms;
  InMemoryStorageRecords records;
  ScopedStorageRecordCallbacksForTesting scoped_callbacks(
      records.AsCallbacks());
  base::test::ScopedCommandLine command_line;
  const GURL url("https://127.0.0.1:8443/tv/");
  command_line.GetProcessCommandLine()->AppendSwitchASCII(switches::kInitialURL,
                                                          url.spec());
  records.Seed(GetApplicationKey(url), "SA");
  records.Seed("", "SAV1");

  MockStoragePartition partition;
  ReconcileResult result = RunMigrationSync(&partition);
  task_environment().RunUntilIdle();

  EXPECT_FALSE(result.ok);
  EXPECT_FALSE(
      base::PathExists(user_data_dir().Append(kMigrationSentinelFileName)));
  EXPECT_EQ("SAV1", records.Get(""));
  histograms.ExpectUniqueSample("Cobalt.StorageMigration.ReadResult",
                                StorageReadResult::kSizeTooSmall, 1);
}

TEST_F(MigrationManagerTest,
       LaunchOneLocalStorageFailureReturnsNotOkAndSkipsSentinel) {
  InMemoryStorageRecords records;
  ScopedStorageRecordCallbacksForTesting scoped_callbacks(
      records.AsCallbacks());
  base::test::ScopedCommandLine command_line;
  const GURL url("https://127.0.0.1:8443/tv/");
  const url::Origin origin = url::Origin::Create(url);
  command_line.GetProcessCommandLine()->AppendSwitchASCII(switches::kInitialURL,
                                                          url.spec());
  records.Seed(
      GetApplicationKey(url),
      SerializeLegacyStorageRecord(
          origin, {{"yt.leanback.default::available-identities", "ids-v1"}}));

  MockStoragePartition partition;
  partition.local_storage_control().set_should_fail(true);
  ReconcileResult result = RunMigrationSync(&partition);
  task_environment().RunUntilIdle();

  EXPECT_FALSE(result.ok);
  EXPECT_FALSE(
      base::PathExists(user_data_dir().Append(kMigrationSentinelFileName)));
}

TEST_F(MigrationManagerTest, PruneFlushFailureReturnsNotOkAndSkipsSentinel) {
  InMemoryStorageRecords records;
  ScopedStorageRecordCallbacksForTesting scoped_callbacks(
      records.AsCallbacks());
  base::test::ScopedCommandLine command_line;
  const GURL url("https://127.0.0.1:8443/tv/");
  const url::Origin origin = url::Origin::Create(url);
  command_line.GetProcessCommandLine()->AppendSwitchASCII(switches::kInitialURL,
                                                          url.spec());
  constexpr char kIds[] = "yt.leanback.default::available-identities";
  constexpr char kParentCode[] = "yt.leanback.default::PARENT_CODE";
  records.Seed(GetApplicationKey(url),
               SerializeLegacyStorageRecord(origin, {{kIds, "new-ids"}}));

  MockStoragePartition partition;
  auto& area = partition.local_storage_control().storage_area();
  area.data()[EncodeLocalStorageString(kParentCode)] =
      EncodeLocalStorageString("1234");
  // On Launch #1, migrated localStorage keys flush first, then flushing the
  // deletion of a stale safety key fails; migration reports not-ok and skips
  // writing the sentinel so the next boot retries.
  partition.local_storage_control().set_flush_with_status_results(
      {true, false});

  ReconcileResult result = RunMigrationSync(&partition);
  task_environment().RunUntilIdle();

  EXPECT_EQ(2, partition.local_storage_control().flush_call_count());
  EXPECT_FALSE(result.ok);
  EXPECT_FALSE(
      base::PathExists(user_data_dir().Append(kMigrationSentinelFileName)));
}

// On Launch #1 after upgrading from C25, if LevelDB fails to flush migrated
// localStorage keys (even with no stale keys to prune), migration must report
// not-ok and skip writing the sentinel so the next boot retries instead of
// signing out.
TEST_F(MigrationManagerTest,
       LaunchOneLocalStorageFlushFailureReturnsNotOkAndSkipsSentinel) {
  InMemoryStorageRecords records;
  ScopedStorageRecordCallbacksForTesting scoped_callbacks(
      records.AsCallbacks());
  base::test::ScopedCommandLine command_line;
  const GURL url("https://127.0.0.1:8443/tv/");
  const url::Origin origin = url::Origin::Create(url);
  command_line.GetProcessCommandLine()->AppendSwitchASCII(switches::kInitialURL,
                                                          url.spec());
  records.Seed(
      GetApplicationKey(url),
      SerializeLegacyStorageRecord(
          origin, {{"yt.leanback.default::available-identities", "ids-v1"}}));

  MockStoragePartition partition;
  partition.local_storage_control().set_flush_with_status_result(false);
  ReconcileResult result = RunMigrationSync(&partition);
  task_environment().RunUntilIdle();

  EXPECT_FALSE(result.ok);
  EXPECT_FALSE(
      base::PathExists(user_data_dir().Append(kMigrationSentinelFileName)));
}

TEST_F(MigrationManagerTest,
       PruneFlushDroppedCallbackReturnsNotOkAndSkipsSentinel) {
  InMemoryStorageRecords records;
  ScopedStorageRecordCallbacksForTesting scoped_callbacks(
      records.AsCallbacks());
  base::test::ScopedCommandLine command_line;
  const GURL url("https://127.0.0.1:8443/tv/");
  const url::Origin origin = url::Origin::Create(url);
  command_line.GetProcessCommandLine()->AppendSwitchASCII(switches::kInitialURL,
                                                          url.spec());
  constexpr char kIds[] = "yt.leanback.default::available-identities";
  constexpr char kParentCode[] = "yt.leanback.default::PARENT_CODE";
  records.Seed(GetApplicationKey(url),
               SerializeLegacyStorageRecord(origin, {{kIds, "new-ids"}}));

  MockStoragePartition partition;
  auto& area = partition.local_storage_control().storage_area();
  area.data()[EncodeLocalStorageString(kParentCode)] =
      EncodeLocalStorageString("1234");
  // Let the initial LocalStorageTask flush succeed and drop only the prune
  // flush callback (simulating a Mojo disconnect during pruning).
  partition.local_storage_control().set_drop_flush_with_status_on_call(2);

  base::HistogramTester histograms;
  const base::TimeTicks start = task_environment().NowTicks();
  ReconcileResult result = RunMigrationSync(&partition);
  task_environment().RunUntilIdle();

  EXPECT_EQ(start, task_environment().NowTicks());
  EXPECT_EQ(2, partition.local_storage_control().flush_call_count());
  EXPECT_FALSE(result.ok);
  histograms.ExpectUniqueSample("Cobalt.StorageMigration.Outcome",
                                MigrationOutcome::kFailed, 1);
  EXPECT_FALSE(
      base::PathExists(user_data_dir().Append(kMigrationSentinelFileName)));
}

TEST_F(MigrationManagerTest,
       LaunchOneLocalStorageFlushDroppedCallbackReturnsNotOkAndSkipsSentinel) {
  InMemoryStorageRecords records;
  ScopedStorageRecordCallbacksForTesting scoped_callbacks(
      records.AsCallbacks());
  base::test::ScopedCommandLine command_line;
  const GURL url("https://127.0.0.1:8443/tv/");
  const url::Origin origin = url::Origin::Create(url);
  command_line.GetProcessCommandLine()->AppendSwitchASCII(switches::kInitialURL,
                                                          url.spec());
  records.Seed(
      GetApplicationKey(url),
      SerializeLegacyStorageRecord(
          origin, {{"yt.leanback.default::available-identities", "ids-v1"}}));

  MockStoragePartition partition;
  partition.local_storage_control().set_drop_flush_with_status_on_call(1);
  base::HistogramTester histograms;
  const base::TimeTicks start = task_environment().NowTicks();
  ReconcileResult result = RunMigrationSync(&partition);
  task_environment().RunUntilIdle();

  EXPECT_EQ(start, task_environment().NowTicks());
  EXPECT_EQ(1, partition.local_storage_control().flush_call_count());
  EXPECT_FALSE(result.ok);
  histograms.ExpectUniqueSample("Cobalt.StorageMigration.Outcome",
                                MigrationOutcome::kFailed, 1);
  EXPECT_FALSE(
      base::PathExists(user_data_dir().Append(kMigrationSentinelFileName)));
}
#endif  // BUILDFLAG(IS_STARBOARD)

}  // namespace migrate_storage_record
}  // namespace cobalt
