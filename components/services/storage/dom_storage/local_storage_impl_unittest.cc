// Copyright 2016 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "components/services/storage/dom_storage/local_storage_impl.h"

#include <string_view>
#include <tuple>

#include "base/containers/span.h"
#include "base/files/file_enumerator.h"
#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/run_loop.h"
#include "base/strings/stringprintf.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/sequenced_task_runner.h"
#include "base/task/single_thread_task_runner.h"
#include "base/test/bind.h"
#include "base/test/metrics/histogram_tester.h"
#include "base/test/run_until.h"
#include "base/test/scoped_feature_list.h"
#include "base/test/task_environment.h"
#include "base/test/test_future.h"
#include "build/build_config.h"
#include "components/services/storage/dom_storage/local_storage_database.pb.h"
#include "components/services/storage/dom_storage/storage_area_test_util.h"
#include "components/services/storage/public/cpp/constants.h"
#include "components/services/storage/public/cpp/filesystem/filesystem_proxy.h"
#include "components/services/storage/public/mojom/storage_usage_info.mojom.h"
#include "mojo/public/cpp/bindings/remote.h"
#include "net/base/features.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "third_party/blink/public/common/storage_key/storage_key.h"
#include "third_party/leveldatabase/env_chromium.h"
#include "third_party/leveldatabase/src/include/leveldb/db.h"
#include "url/gurl.h"

#if BUILDFLAG(IS_COBALT)
#include "base/features.h"
#include "base/memory/ref_counted.h"
#include "base/synchronization/waitable_event.h"
#endif  // BUILDFLAG(IS_COBALT)

namespace storage {

namespace {

std::vector<uint8_t> StdStringToUint8Vector(const std::string& s) {
  return std::vector<uint8_t>(s.begin(), s.end());
}

std::string Uint8VectorToStdString(const std::vector<uint8_t>& v) {
  return std::string(v.begin(), v.end());
}

void GetStorageUsageCallback(
    const base::RepeatingClosure& callback,
    std::vector<mojom::StorageUsageInfoPtr>* out_result,
    std::vector<mojom::StorageUsageInfoPtr> result) {
  *out_result = std::move(result);
  callback.Run();
}

class TestLevelDBObserver : public blink::mojom::StorageAreaObserver {
 public:
  struct Observation {
    enum { kChange, kChangeFailed, kDelete, kDeleteAll } type;
    std::string key;
    std::optional<std::string> old_value;
    std::string new_value;
    std::string source;
  };

  TestLevelDBObserver() = default;

  mojo::PendingRemote<blink::mojom::StorageAreaObserver> Bind() {
    return receiver_.BindNewPipeAndPassRemote();
  }

  const std::vector<Observation>& observations() { return observations_; }

  void FlushForTesting() { receiver_.FlushForTesting(); }

 private:
  void KeyChanged(const std::vector<uint8_t>& key,
                  const std::vector<uint8_t>& new_value,
                  const std::optional<std::vector<uint8_t>>& old_value,
                  const std::string& source) override {
    observations_.push_back(
        {Observation::kChange, Uint8VectorToStdString(key),
         old_value ? std::make_optional(Uint8VectorToStdString(*old_value))
                   : std::nullopt,
         Uint8VectorToStdString(new_value), source});
  }
  void KeyChangeFailed(const std::vector<uint8_t>& key,
                       const std::string& source) override {
    observations_.push_back({Observation::kChangeFailed,
                             Uint8VectorToStdString(key), "", "", source});
  }
  void KeyDeleted(const std::vector<uint8_t>& key,
                  const std::optional<std::vector<uint8_t>>& old_value,
                  const std::string& source) override {
    observations_.push_back(
        {Observation::kDelete, Uint8VectorToStdString(key),
         old_value ? std::make_optional(Uint8VectorToStdString(*old_value))
                   : std::nullopt,
         "", source});
  }
  void AllDeleted(bool was_nonempty, const std::string& source) override {
    observations_.push_back({Observation::kDeleteAll, "", "", "", source});
  }
  void ShouldSendOldValueOnMutations(bool value) override {}

  std::vector<Observation> observations_;
  mojo::Receiver<blink::mojom::StorageAreaObserver> receiver_{this};
};

#if BUILDFLAG(IS_COBALT)
// Pauses the database sequence until signaled so tests can deterministically
// overlap in-flight and newly queued commits.
class DatabaseBlocker : public base::RefCountedThreadSafe<DatabaseBlocker> {
 public:
  void Wait() { event_.Wait(); }
  void Signal() { event_.Signal(); }

 private:
  friend class base::RefCountedThreadSafe<DatabaseBlocker>;
  ~DatabaseBlocker() = default;
  base::WaitableEvent event_;
};
#endif  // BUILDFLAG(IS_COBALT)

}  // namespace

class LocalStorageImplTest : public testing::Test {
 public:
  LocalStorageImplTest() { EXPECT_TRUE(temp_path_.CreateUniqueTempDir()); }

  LocalStorageImplTest(const LocalStorageImplTest&) = delete;
  LocalStorageImplTest& operator=(const LocalStorageImplTest&) = delete;

  ~LocalStorageImplTest() override {
    if (storage_)
      ShutDownStorage();

    EXPECT_TRUE(temp_path_.Delete());
  }

  const base::FilePath& storage_path() const { return temp_path_.GetPath(); }

  LocalStorageImpl* context() {
    DCHECK(storage_);
    return storage_.get();
  }

  void InitializeStorage(const base::FilePath& path) {
    DCHECK(!storage_);
    storage_ = std::make_unique<LocalStorageImpl>(
        path, base::SingleThreadTaskRunner::GetCurrentDefault(),
        /*receiver=*/mojo::NullReceiver());
  }

  void ShutDownStorage() {
    DCHECK(storage_);
    base::RunLoop loop;
    storage_->ShutDown(loop.QuitClosure());
    loop.Run();
    storage_.reset();
  }

  void ResetStorage(const base::FilePath& path) {
    if (storage_)
      ShutDownStorage();
    InitializeStorage(path);
  }

  void WaitForDatabaseOpen() {
    base::RunLoop loop;
    context()->SetDatabaseOpenCallbackForTesting(loop.QuitClosure());
    loop.Run();
  }

  void SetDatabaseEntry(std::string_view key, std::string_view value) {
    WaitForDatabaseOpen();
    base::RunLoop loop;
    context()->GetDatabaseForTesting().PostTaskWithThisObject(
        base::BindLambdaForTesting([&](const DomStorageDatabase& db) {
          leveldb::Status status =
              db.Put(base::as_byte_span(key), base::as_byte_span(value));
          ASSERT_TRUE(status.ok());
          loop.Quit();
        }));
    loop.Run();
  }

  void ClearDatabase() {
    WaitForDatabaseOpen();
    base::RunLoop loop;
    context()->GetDatabaseForTesting().PostTaskWithThisObject(
        base::BindLambdaForTesting([&](const DomStorageDatabase& db) {
          leveldb::WriteBatch batch;
          leveldb::Status status = db.DeletePrefixed({}, &batch);
          ASSERT_TRUE(status.ok());
          status = db.Commit(&batch);
          ASSERT_TRUE(status.ok());
          loop.Quit();
        }));
    loop.Run();
  }

  std::map<std::string, std::string> GetDatabaseContents() {
    std::vector<DomStorageDatabase::KeyValuePair> entries;
    WaitForDatabaseOpen();
    base::RunLoop loop;
    context()->GetDatabaseForTesting().PostTaskWithThisObject(
        base::BindLambdaForTesting([&](const DomStorageDatabase& db) {
          leveldb::Status status = db.GetPrefixed({}, &entries);
          ASSERT_TRUE(status.ok());
          loop.Quit();
        }));
    loop.Run();

    std::map<std::string, std::string> contents;
    for (auto& entry : entries) {
      contents.emplace(std::string(entry.key.begin(), entry.key.end()),
                       std::string(entry.value.begin(), entry.value.end()));
    }

    return contents;
  }

  std::vector<mojom::StorageUsageInfoPtr> GetStorageUsageSync() {
    base::RunLoop run_loop;
    std::vector<mojom::StorageUsageInfoPtr> result;
    context()->GetUsage(base::BindOnce(&GetStorageUsageCallback,
                                       run_loop.QuitClosure(), &result));
    run_loop.Run();
    return result;
  }

  std::optional<std::vector<uint8_t>> DoTestGet(
      const std::vector<uint8_t>& key) {
    const blink::StorageKey storage_key =
        blink::StorageKey::CreateFromStringForTesting("http://foobar.com");
    mojo::Remote<blink::mojom::StorageArea> area;
    mojo::Remote<blink::mojom::StorageArea>
        dummy_area;  // To make sure values are cached.
    context()->BindStorageArea(storage_key, area.BindNewPipeAndPassReceiver());
    context()->BindStorageArea(storage_key,
                               dummy_area.BindNewPipeAndPassReceiver());
    std::vector<uint8_t> result;
    bool success = test::GetSync(area.get(), key, &result);
    return success ? std::optional<std::vector<uint8_t>>(result) : std::nullopt;
  }

  // Pumps both the main-thread sequence and the background database sequence
  // until both are idle. Prefer other means of waiting, such as `RunUntil` or
  // `TestFuture`.
  void RunUntilIdle() { task_environment_.RunUntilIdle(); }

  void DoTestPut(const std::vector<uint8_t>& key,
                 const std::vector<uint8_t>& value) {
    mojo::Remote<blink::mojom::StorageArea> area;
    context()->BindStorageArea(
        blink::StorageKey::CreateFromStringForTesting("http://foobar.com"),
        area.BindNewPipeAndPassReceiver());
    base::test::TestFuture<bool> success_future;
    area->Put(key, value, std::nullopt, "source", success_future.GetCallback());
    EXPECT_TRUE(success_future.Take());
  }

  bool DoTestGet(const std::vector<uint8_t>& key,
                 std::vector<uint8_t>* result) {
    mojo::Remote<blink::mojom::StorageArea> area;
    context()->BindStorageArea(
        blink::StorageKey::CreateFromStringForTesting("http://foobar.com"),
        area.BindNewPipeAndPassReceiver());

    base::RunLoop run_loop;
    std::vector<blink::mojom::KeyValuePtr> data;
    mojo::PendingRemote<blink::mojom::StorageAreaObserver> unused_observer;
    std::ignore = unused_observer.InitWithNewPipeAndPassReceiver();
    area->GetAll(std::move(unused_observer),
                 test::MakeGetAllCallback(run_loop.QuitClosure(), &data));
    run_loop.Run();

    for (auto& entry : data) {
      if (key == entry->key) {
        *result = std::move(entry->value);
        return true;
      }
    }
    result->clear();
    return false;
  }

  base::FilePath FirstEntryInDir() {
    base::FileEnumerator enumerator(
        storage_path(), false /* recursive */,
        base::FileEnumerator::FILES | base::FileEnumerator::DIRECTORIES);
    return enumerator.Next();
  }

 private:
  // testing::Test:
  void SetUp() override { InitializeStorage(storage_path()); }

  void TearDown() override {
    // Some of these tests close message pipes which serve as master interfaces
    // to other associated interfaces; this in turn schedules tasks to invoke
    // the associated interfaces' error handlers, and local storage code relies
    // on those handlers running in order to avoid memory leaks at shutdown.
    RunUntilIdle();
  }

  base::test::TaskEnvironment task_environment_;
  base::ScopedTempDir temp_path_;

  std::unique_ptr<LocalStorageImpl> storage_;
};

TEST_F(LocalStorageImplTest, Basic) {
  auto key = StdStringToUint8Vector("key");
  auto value = StdStringToUint8Vector("value");

  mojo::Remote<blink::mojom::StorageArea> area;
  context()->BindStorageArea(
      blink::StorageKey::CreateFromStringForTesting("http://foobar.com"),
      area.BindNewPipeAndPassReceiver());

  base::test::TestFuture<bool> success_future;
  area->Put(key, value, std::nullopt, "source", success_future.GetCallback());
  EXPECT_TRUE(success_future.Take());

  // This causes the changes to flush immediately rather than the default of 5
  // seconds.
  area.reset();

  // Should have four rows of data, one for the version, one for the actual
  // data and two for metadata.
  EXPECT_TRUE(base::test::RunUntil(
      [&]() { return GetDatabaseContents().size() == 4u; }));
}

TEST_F(LocalStorageImplTest, StorageKeysAreIndependent) {
  blink::StorageKey storage_key1 =
      blink::StorageKey::CreateFromStringForTesting("http://foobar.com:123");
  blink::StorageKey storage_key2 =
      blink::StorageKey::CreateFromStringForTesting("http://foobar.com:1234");
  auto key1 = StdStringToUint8Vector("4key");
  auto key2 = StdStringToUint8Vector("key");
  auto value = StdStringToUint8Vector("value");

  mojo::Remote<blink::mojom::StorageArea> area;
  context()->BindStorageArea(storage_key1, area.BindNewPipeAndPassReceiver());

  area->Put(key1, value, std::nullopt, "source", base::DoNothing());
  area.reset();

  context()->BindStorageArea(storage_key2, area.BindNewPipeAndPassReceiver());
  base::test::TestFuture<bool> success_future;
  area->Put(key2, value, std::nullopt, "source", success_future.GetCallback());
  EXPECT_TRUE(success_future.Take());
  area.reset();

  EXPECT_TRUE(base::test::RunUntil(
      [&]() { return GetDatabaseContents().size() == 7u; }));
}

TEST_F(LocalStorageImplTest, WrapperOutlivesMojoConnection) {
  auto key = StdStringToUint8Vector("key");
  auto value = StdStringToUint8Vector("value");

  // Write some data to the DB.
  mojo::Remote<blink::mojom::StorageArea> area;
  mojo::Remote<blink::mojom::StorageArea>
      dummy_area;  // To make sure values are cached.
  const blink::StorageKey storage_key(
      blink::StorageKey::CreateFromStringForTesting("http://foobar.com"));
  context()->BindStorageArea(storage_key, area.BindNewPipeAndPassReceiver());
  context()->BindStorageArea(storage_key,
                             dummy_area.BindNewPipeAndPassReceiver());
  base::test::TestFuture<bool> success_future;
  area->Put(key, value, std::nullopt, "source", success_future.GetCallback());
  EXPECT_TRUE(success_future.Take());

  area.reset();
  dummy_area.reset();
  EXPECT_TRUE(
      base::test::RunUntil([&]() { return !GetDatabaseContents().empty(); }));

  // Clear all the data from the backing database.
  ClearDatabase();

  // Data should still be readable, because despite closing the area
  // connection above, the actual area instance should have been kept alive.
  EXPECT_EQ(value, DoTestGet(key));

  // Now purge memory.
  context()->PurgeMemory();

  // And make sure caches were actually cleared.
  EXPECT_EQ(std::nullopt, DoTestGet(key));
}

TEST_F(LocalStorageImplTest, OpeningWrappersPurgesInactiveWrappers) {
  auto key = StdStringToUint8Vector("key");
  auto value = StdStringToUint8Vector("value");

  // Write some data to the DB.
  mojo::Remote<blink::mojom::StorageArea> area;
  context()->BindStorageArea(
      blink::StorageKey::CreateFromStringForTesting("http://foobar.com"),
      area.BindNewPipeAndPassReceiver());
  base::test::TestFuture<bool> success_future;
  area->Put(key, value, std::nullopt, "source", success_future.GetCallback());
  EXPECT_TRUE(success_future.Take());

  area.reset();
  EXPECT_TRUE(
      base::test::RunUntil([&]() { return !GetDatabaseContents().empty(); }));

  // Clear all the data from the backing database.
  ClearDatabase();

  // Now open many new areas (for different StorageKeys) to trigger clean up.
  for (int i = 1; i <= 100; ++i) {
    context()->BindStorageArea(
        blink::StorageKey::CreateFromStringForTesting(
            base::StringPrintf("http://example.com:%d", i)),
        area.BindNewPipeAndPassReceiver());
    area.reset();
  }

  // And make sure caches were actually cleared.
  EXPECT_TRUE(base::test::RunUntil([&]() { return !DoTestGet(key); }));
}

TEST_F(LocalStorageImplTest, ValidVersion) {
  SetDatabaseEntry("VERSION", "1");
  SetDatabaseEntry(std::string("_http://foobar.com") + '\x00' + "key", "value");

  ResetStorage(storage_path());
  EXPECT_EQ(StdStringToUint8Vector("value"),
            DoTestGet(StdStringToUint8Vector("key")));
}

TEST_F(LocalStorageImplTest, InvalidVersion) {
  SetDatabaseEntry("VERSION", "foobar");
  SetDatabaseEntry(std::string("_http://foobar.com") + '\x00' + "key", "value");

  // Force the a reload of the database, which should fail due to invalid
  // version data.
  ResetStorage(storage_path());
  EXPECT_EQ(std::nullopt, DoTestGet(StdStringToUint8Vector("key")));
}

TEST_F(LocalStorageImplTest, VersionOnlyWrittenOnCommit) {
  EXPECT_EQ(std::nullopt, DoTestGet(StdStringToUint8Vector("key")));

  // Since we're waiting to make sure state *doesn't* change, `RunUntil` isn't
  // helpful.
  RunUntilIdle();
  EXPECT_TRUE(GetDatabaseContents().empty());
}

TEST_F(LocalStorageImplTest, GetStorageUsage_NoData) {
  std::vector<mojom::StorageUsageInfoPtr> info = GetStorageUsageSync();
  EXPECT_EQ(0u, info.size());
}

TEST_F(LocalStorageImplTest, GetStorageUsage_Data) {
  blink::StorageKey storage_key1 =
      blink::StorageKey::CreateFromStringForTesting("http://foobar.com");
  blink::StorageKey storage_key2 =
      blink::StorageKey::CreateFromStringForTesting("http://example.com");
  auto key1 = StdStringToUint8Vector("key1");
  auto key2 = StdStringToUint8Vector("key");
  auto value = StdStringToUint8Vector("value");

  base::Time before_write = base::Time::Now();

  mojo::Remote<blink::mojom::StorageArea> area;
  context()->BindStorageArea(storage_key1, area.BindNewPipeAndPassReceiver());

  area->Put(key1, value, std::nullopt, "source", base::DoNothing());
  area->Put(key2, value, std::nullopt, "source", base::DoNothing());
  area.reset();

  context()->BindStorageArea(storage_key2, area.BindNewPipeAndPassReceiver());
  base::test::TestFuture<bool> success_future;
  area->Put(key2, value, std::nullopt, "source", success_future.GetCallback());
  EXPECT_TRUE(success_future.Take());
  area.reset();

  // Make sure all data gets committed to disk.
  EXPECT_TRUE(base::test::RunUntil(
      [&]() { return GetDatabaseContents().size() == 8u; }));

  base::Time after_write = base::Time::Now();

  std::vector<mojom::StorageUsageInfoPtr> info = GetStorageUsageSync();
  ASSERT_EQ(2u, info.size());
  if (info[0]->storage_key == storage_key2)
    std::swap(info[0], info[1]);
  EXPECT_EQ(storage_key1, info[0]->storage_key);
  EXPECT_EQ(storage_key2, info[1]->storage_key);
  EXPECT_LE(before_write, info[0]->last_modified);
  EXPECT_LE(before_write, info[1]->last_modified);
  EXPECT_GE(after_write, info[0]->last_modified);
  EXPECT_GE(after_write, info[1]->last_modified);
  EXPECT_GT(info[0]->total_size_bytes, info[1]->total_size_bytes);
}

TEST_F(LocalStorageImplTest, CheckAccessMetaData) {
  base::Time before_metadata = base::Time::Now();
  blink::StorageKey storage_key1 =
      blink::StorageKey::CreateFromStringForTesting("http://foo.com");
  blink::StorageKey storage_key2 =
      blink::StorageKey::CreateFromStringForTesting("http://bar.com");
  blink::StorageKey storage_key3 =
      blink::StorageKey::CreateFromStringForTesting("http://qux.com");
  mojo::Remote<blink::mojom::StorageArea> area;

  // storage_key1 has no content in its area.
  context()->BindStorageArea(storage_key1, area.BindNewPipeAndPassReceiver());
  area.reset();

  // storage_key2 has content in its area.
  context()->BindStorageArea(storage_key2, area.BindNewPipeAndPassReceiver());
  area->Put(StdStringToUint8Vector("key"), StdStringToUint8Vector("value"),
            std::nullopt, "source", base::DoNothing());
  area.reset();

  // storage_key3 has content in its area but is purged on shutdown.
  context()->BindStorageArea(storage_key3, area.BindNewPipeAndPassReceiver());
  base::test::TestFuture<bool> success_future;
  area->Put(StdStringToUint8Vector("key"), StdStringToUint8Vector("value"),
            std::nullopt, "source", success_future.GetCallback());
  EXPECT_TRUE(success_future.Take());
  area.reset();
  std::vector<mojom::StoragePolicyUpdatePtr> updates;
  updates.emplace_back(mojom::StoragePolicyUpdate::New(
      storage_key3.origin(), /*purge_on_shutdown=*/true));
  context()->ApplyPolicyUpdates(std::move(updates));

  // After shutdown, we should just see data for storage_key2.
  ResetStorage(storage_path());
  base::Time after_metadata = base::Time::Now();
  auto contents = GetDatabaseContents();
  EXPECT_EQ(4u, contents.size());
  bool did_see_access_metadata = false;
  for (const auto& entry : contents) {
    if (entry.first.find("ACCESS") != std::string::npos &&
        entry.first.find(storage_key2.origin().Serialize()) !=
            std::string::npos) {
      storage::LocalStorageAreaAccessMetaData metadata;
      if (metadata.ParseFromArray(entry.second.data(), entry.second.size())) {
        base::Time last_accessed =
            base::Time::FromInternalValue(metadata.last_accessed());
        EXPECT_LE(before_metadata, last_accessed);
        EXPECT_GE(after_metadata, last_accessed);
        did_see_access_metadata = true;
      }
    }
  }
  EXPECT_TRUE(did_see_access_metadata);

  // If we re-bind storage_key2 and then shutdown, the last_accessed time should
  // be updated.
  before_metadata = base::Time::Now();
  context()->BindStorageArea(storage_key2, area.BindNewPipeAndPassReceiver());
  mojo::PendingRemote<blink::mojom::StorageAreaObserver> unused_observer;
  std::ignore = unused_observer.InitWithNewPipeAndPassReceiver();

  base::test::TestFuture<std::vector<blink::mojom::KeyValuePtr>> future;
  area->GetAll(std::move(unused_observer), future.GetCallback());
  EXPECT_TRUE(future.Wait());
  ResetStorage(storage_path());
  after_metadata = base::Time::Now();
  contents = GetDatabaseContents();
  EXPECT_EQ(4u, contents.size());
  did_see_access_metadata = false;
  for (const auto& entry : contents) {
    if (entry.first.find("ACCESS") != std::string::npos &&
        entry.first.find(storage_key2.origin().Serialize()) !=
            std::string::npos) {
      storage::LocalStorageAreaAccessMetaData metadata;
      if (metadata.ParseFromArray(entry.second.data(), entry.second.size())) {
        base::Time last_accessed =
            base::Time::FromInternalValue(metadata.last_accessed());
        EXPECT_LE(before_metadata, last_accessed);
        EXPECT_GE(after_metadata, last_accessed);
        did_see_access_metadata = true;
      }
    }
  }
  EXPECT_TRUE(did_see_access_metadata);
}

TEST_F(LocalStorageImplTest, MetaDataClearedOnDelete) {
  blink::StorageKey storage_key1 =
      blink::StorageKey::CreateFromStringForTesting("http://foobar.com");
  blink::StorageKey storage_key2 =
      blink::StorageKey::CreateFromStringForTesting("http://example.com");
  auto key = StdStringToUint8Vector("key");
  auto value = StdStringToUint8Vector("value");

  mojo::Remote<blink::mojom::StorageArea> area;
  context()->BindStorageArea(storage_key1, area.BindNewPipeAndPassReceiver());

  area->Put(key, value, std::nullopt, "source", base::DoNothing());
  area.reset();
  context()->BindStorageArea(storage_key2, area.BindNewPipeAndPassReceiver());
  area->Put(key, value, std::nullopt, "source", base::DoNothing());
  area.reset();
  context()->BindStorageArea(storage_key1, area.BindNewPipeAndPassReceiver());
  base::test::TestFuture<bool> success_future;
  area->Delete(key, value, "source", success_future.GetCallback());
  EXPECT_TRUE(success_future.Take());
  area.reset();

  // Data from storage_key2 should exist, including meta-data, but nothing
  // should exist for storage_key1.
  EXPECT_TRUE(base::test::RunUntil(
      [&]() { return GetDatabaseContents().size() == 4u; }));

  for (const auto& entry : GetDatabaseContents()) {
    if (entry.first == "VERSION")
      continue;
    EXPECT_EQ(std::string::npos,
              entry.first.find(storage_key1.origin().Serialize()));
    EXPECT_NE(std::string::npos,
              entry.first.find(storage_key2.origin().Serialize()));
  }
}

TEST_F(LocalStorageImplTest, MetaDataClearedOnDeleteAll) {
  blink::StorageKey storage_key1 =
      blink::StorageKey::CreateFromStringForTesting("http://foobar.com");
  blink::StorageKey storage_key2 =
      blink::StorageKey::CreateFromStringForTesting("http://example.com");
  auto key = StdStringToUint8Vector("key");
  auto value = StdStringToUint8Vector("value");

  mojo::Remote<blink::mojom::StorageArea> area;
  context()->BindStorageArea(storage_key1, area.BindNewPipeAndPassReceiver());

  area->Put(key, value, std::nullopt, "source", base::DoNothing());
  area.reset();
  context()->BindStorageArea(storage_key2, area.BindNewPipeAndPassReceiver());
  area->Put(key, value, std::nullopt, "source", base::DoNothing());
  area.reset();

  context()->BindStorageArea(storage_key1, area.BindNewPipeAndPassReceiver());
  base::test::TestFuture<bool> success_future;
  area->DeleteAll("source", mojo::NullRemote(), success_future.GetCallback());
  EXPECT_TRUE(success_future.Take());
  area.reset();

  // Data from storage_key2 should exist, including meta-data, but nothing
  // should exist for storage_key1.
  EXPECT_TRUE(base::test::RunUntil(
      [&]() { return GetDatabaseContents().size() == 4u; }));

  for (const auto& entry : GetDatabaseContents()) {
    if (entry.first == "VERSION")
      continue;
    EXPECT_EQ(std::string::npos,
              entry.first.find(storage_key1.origin().Serialize()));
    EXPECT_NE(std::string::npos,
              entry.first.find(storage_key2.origin().Serialize()));
  }
}

TEST_F(LocalStorageImplTest, DeleteStorage) {
  SetDatabaseEntry("VERSION", "1");
  SetDatabaseEntry(std::string("_http://foobar.com") + '\x00' + "key", "value");

  ResetStorage(storage_path());
  base::RunLoop run_loop;
  context()->DeleteStorage(
      blink::StorageKey::CreateFromStringForTesting("http://foobar.com"),
      run_loop.QuitClosure());
  run_loop.Run();
  EXPECT_EQ(1u, GetDatabaseContents().size());
}

TEST_F(LocalStorageImplTest, DeleteStorageWithoutConnection) {
  blink::StorageKey storage_key1 =
      blink::StorageKey::CreateFromStringForTesting("http://foobar.com");
  blink::StorageKey storage_key2 =
      blink::StorageKey::CreateFromStringForTesting("http://example.com");
  auto key = StdStringToUint8Vector("key");
  auto value = StdStringToUint8Vector("value");

  mojo::Remote<blink::mojom::StorageArea> area;
  context()->BindStorageArea(storage_key1, area.BindNewPipeAndPassReceiver());

  area->Put(key, value, std::nullopt, "source", base::DoNothing());
  area.reset();

  context()->BindStorageArea(storage_key2, area.BindNewPipeAndPassReceiver());
  base::test::TestFuture<bool> success_future;
  area->Put(key, value, std::nullopt, "source", success_future.GetCallback());
  EXPECT_TRUE(success_future.Take());
  area.reset();

  // Make sure all data gets committed to disk.
  EXPECT_TRUE(base::test::RunUntil(
      [&]() { return GetDatabaseContents().size() == 7u; }));

  base::RunLoop run_loop;
  context()->DeleteStorage(storage_key1, run_loop.QuitClosure());
  run_loop.Run();

  // Data from storage_key2 should exist, including meta-data, but nothing
  // should exist for storage_key1.
  auto contents = GetDatabaseContents();
  EXPECT_EQ(4u, contents.size());
  for (const auto& entry : contents) {
    if (entry.first == "VERSION")
      continue;
    EXPECT_EQ(std::string::npos,
              entry.first.find(storage_key1.origin().Serialize()));
    EXPECT_NE(std::string::npos,
              entry.first.find(storage_key2.origin().Serialize()));
  }
}

TEST_F(LocalStorageImplTest, DeleteStorageNotifiesWrapper) {
  blink::StorageKey storage_key1 =
      blink::StorageKey::CreateFromStringForTesting("http://foobar.com");
  blink::StorageKey storage_key2 =
      blink::StorageKey::CreateFromStringForTesting("http://example.com");
  auto key = StdStringToUint8Vector("key");
  auto value = StdStringToUint8Vector("value");

  mojo::Remote<blink::mojom::StorageArea> area;
  context()->BindStorageArea(storage_key1, area.BindNewPipeAndPassReceiver());

  area->Put(key, value, std::nullopt, "source", base::DoNothing());
  area.reset();

  context()->BindStorageArea(storage_key2, area.BindNewPipeAndPassReceiver());
  base::test::TestFuture<bool> success_future;
  area->Put(key, value, std::nullopt, "source", success_future.GetCallback());
  EXPECT_TRUE(success_future.Take());
  area.reset();

  // Make sure all data gets committed to disk.
  EXPECT_TRUE(base::test::RunUntil(
      [&]() { return GetDatabaseContents().size() == 7u; }));

  TestLevelDBObserver observer;
  context()->BindStorageArea(storage_key1, area.BindNewPipeAndPassReceiver());
  area->AddObserver(observer.Bind());
  observer.FlushForTesting();

  base::RunLoop run_loop;
  context()->DeleteStorage(storage_key1, run_loop.QuitClosure());
  run_loop.Run();
  observer.FlushForTesting();

  ASSERT_EQ(1u, observer.observations().size());
  EXPECT_EQ(TestLevelDBObserver::Observation::kDeleteAll,
            observer.observations()[0].type);

  // Data from storage_key2 should exist, including meta-data, but nothing
  // should exist for storage_key1.
  auto contents = GetDatabaseContents();
  EXPECT_EQ(4u, contents.size());
  for (const auto& entry : contents) {
    if (entry.first == "VERSION")
      continue;
    EXPECT_EQ(std::string::npos,
              entry.first.find(storage_key1.origin().Serialize()));
    EXPECT_NE(std::string::npos,
              entry.first.find(storage_key2.origin().Serialize()));
  }
}

TEST_F(LocalStorageImplTest, DeleteStorageWithPendingWrites) {
  blink::StorageKey storage_key1 =
      blink::StorageKey::CreateFromStringForTesting("http://foobar.com");
  blink::StorageKey storage_key2 =
      blink::StorageKey::CreateFromStringForTesting("http://example.com");
  auto key = StdStringToUint8Vector("key");
  auto value = StdStringToUint8Vector("value");

  mojo::Remote<blink::mojom::StorageArea> area;
  context()->BindStorageArea(storage_key1, area.BindNewPipeAndPassReceiver());

  area->Put(key, value, std::nullopt, "source", base::DoNothing());
  area.reset();

  context()->BindStorageArea(storage_key2, area.BindNewPipeAndPassReceiver());
  base::test::TestFuture<bool> success_future;
  area->Put(key, value, std::nullopt, "source", success_future.GetCallback());
  EXPECT_TRUE(success_future.Take());
  area.reset();

  // Make sure all data gets committed to disk.
  EXPECT_TRUE(base::test::RunUntil(
      [&]() { return GetDatabaseContents().size() == 7u; }));

  TestLevelDBObserver observer;
  context()->BindStorageArea(storage_key1, area.BindNewPipeAndPassReceiver());
  area->AddObserver(observer.Bind());
  area->Put(StdStringToUint8Vector("key2"), value, std::nullopt, "source",
            success_future.GetCallback());
  EXPECT_TRUE(success_future.Take());
  observer.FlushForTesting();

  base::RunLoop run_loop;
  context()->DeleteStorage(storage_key1, run_loop.QuitClosure());
  run_loop.Run();
  observer.FlushForTesting();

  ASSERT_EQ(2u, observer.observations().size());
  EXPECT_EQ(TestLevelDBObserver::Observation::kChange,
            observer.observations()[0].type);
  EXPECT_EQ(TestLevelDBObserver::Observation::kDeleteAll,
            observer.observations()[1].type);

  // Data from storage_key2 should exist, including meta-data, but nothing
  // should exist for storage_key1.
  auto contents = GetDatabaseContents();
  EXPECT_EQ(4u, contents.size());
  for (const auto& entry : contents) {
    if (entry.first == "VERSION")
      continue;
    EXPECT_EQ(std::string::npos,
              entry.first.find(storage_key1.origin().Serialize()));
    EXPECT_NE(std::string::npos,
              entry.first.find(storage_key2.origin().Serialize()));
  }
}

TEST_F(LocalStorageImplTest, ShutdownClearsData) {
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndEnableFeature(
      net::features::kThirdPartyStoragePartitioning);
  blink::StorageKey storage_key1 =
      blink::StorageKey::CreateFromStringForTesting("http://foobar.com");
  blink::StorageKey storage_key2 =
      blink::StorageKey::CreateFromStringForTesting("http://example.com");
  blink::StorageKey storage_key1_third_party = blink::StorageKey::Create(
      url::Origin::Create(GURL("http://example1.com")),
      net::SchemefulSite(GURL("http://foobar.com")),
      blink::mojom::AncestorChainBit::kCrossSite);
  auto key1 = StdStringToUint8Vector("key1");
  auto key2 = StdStringToUint8Vector("key");
  auto value = StdStringToUint8Vector("value");

  mojo::Remote<blink::mojom::StorageArea> area;
  context()->BindStorageArea(storage_key1, area.BindNewPipeAndPassReceiver());

  area->Put(key1, value, std::nullopt, "source", base::DoNothing());
  area->Put(key2, value, std::nullopt, "source", base::DoNothing());
  area.reset();

  context()->BindStorageArea(storage_key2, area.BindNewPipeAndPassReceiver());
  area->Put(key2, value, std::nullopt, "source", base::DoNothing());
  area.reset();

  context()->BindStorageArea(storage_key1_third_party,
                             area.BindNewPipeAndPassReceiver());
  base::test::TestFuture<bool> success_future;
  area->Put(key1, value, std::nullopt, "source", success_future.GetCallback());
  EXPECT_TRUE(success_future.Take());

  // Make sure data gets committed to disk.
  EXPECT_TRUE(
      base::test::RunUntil([&]() { return !GetDatabaseContents().empty(); }));

  std::vector<mojom::StoragePolicyUpdatePtr> updates;
  updates.emplace_back(mojom::StoragePolicyUpdate::New(
      storage_key1.origin(), /*purge_on_shutdown=*/true));
  context()->ApplyPolicyUpdates(std::move(updates));

  // Data from storage_key2 should exist, including meta-data, but nothing
  // should exist for storage_key1.
  // Data from storage_key1_third_party should also be erased, since it is
  // a third party storage key, and its top_level_site matches the origin
  // of storage_key1, which is set to purge on shutdown.
  ResetStorage(storage_path());
  auto contents = GetDatabaseContents();
  EXPECT_EQ(4u, contents.size());
  for (const auto& entry : contents) {
    if (entry.first == "VERSION")
      continue;
    EXPECT_EQ(std::string::npos,
              entry.first.find(storage_key1.origin().Serialize()));
    EXPECT_EQ(std::string::npos,
              entry.first.find(storage_key1_third_party.origin().Serialize()));
    EXPECT_NE(std::string::npos,
              entry.first.find(storage_key2.origin().Serialize()));
  }
}

TEST_F(LocalStorageImplTest, InMemory) {
  ResetStorage(base::FilePath());
  auto key = StdStringToUint8Vector("key");
  auto value = StdStringToUint8Vector("value");

  mojo::Remote<blink::mojom::StorageArea> area;
  context()->BindStorageArea(
      blink::StorageKey::CreateFromStringForTesting("http://foobar.com"),
      area.BindNewPipeAndPassReceiver());
  DoTestPut(key, value);
  std::vector<uint8_t> result;
  EXPECT_TRUE(DoTestGet(key, &result));
  EXPECT_EQ(value, result);

  // Should not have created any files.
  ShutDownStorage();
  EXPECT_TRUE(FirstEntryInDir().empty());

  // Re-opening should get fresh data.
  InitializeStorage(base::FilePath());
  EXPECT_FALSE(DoTestGet(key, &result));
}

TEST_F(LocalStorageImplTest, InMemoryInvalidPath) {
  ResetStorage(base::FilePath(FILE_PATH_LITERAL("../../")));
  auto key = StdStringToUint8Vector("key");
  auto value = StdStringToUint8Vector("value");

  mojo::Remote<blink::mojom::StorageArea> area;
  context()->BindStorageArea(
      blink::StorageKey::CreateFromStringForTesting("http://foobar.com"),
      area.BindNewPipeAndPassReceiver());

  DoTestPut(key, value);
  std::vector<uint8_t> result;
  EXPECT_TRUE(DoTestGet(key, &result));
  EXPECT_EQ(value, result);

  ShutDownStorage();

  // Should not have created any files.
  EXPECT_TRUE(FirstEntryInDir().empty());
}

TEST_F(LocalStorageImplTest, OnDisk) {
  base::HistogramTester histograms;
  auto key = StdStringToUint8Vector("key");
  auto value = StdStringToUint8Vector("value");

  DoTestPut(key, value);
  std::vector<uint8_t> result;
  EXPECT_TRUE(DoTestGet(key, &result));
  EXPECT_EQ(value, result);

  ShutDownStorage();

  // Should have created files.
  EXPECT_EQ(base::FilePath(kLocalStoragePath), FirstEntryInDir().BaseName());

  // Should be able to re-open.
  InitializeStorage(storage_path());
  EXPECT_TRUE(DoTestGet(key, &result));
  EXPECT_EQ(value, result);
  histograms.ExpectUniqueSample(
      "LocalStorage.DatabaseOpen",
      leveldb_env::LevelDBStatusValue::LEVELDB_STATUS_OK, 2);
}

TEST_F(LocalStorageImplTest, InvalidVersionOnDisk) {
  auto key = StdStringToUint8Vector("key");
  auto value = StdStringToUint8Vector("value");

  DoTestPut(key, value);
  std::vector<uint8_t> result;
  EXPECT_TRUE(DoTestGet(key, &result));
  EXPECT_EQ(value, result);

  ShutDownStorage();

  {
    // Mess up version number in database.
    leveldb_env::ChromiumEnv env;
    std::unique_ptr<leveldb::DB> db;
    leveldb_env::Options options;
    options.env = &env;
    base::FilePath db_path = storage_path()
                                 .Append(kLocalStoragePath)
                                 .AppendASCII(kLocalStorageLeveldbName);
    ASSERT_TRUE(leveldb_env::OpenDB(options, db_path.AsUTF8Unsafe(), &db).ok());
    ASSERT_TRUE(db->Put(leveldb::WriteOptions(), "VERSION", "argh").ok());
  }

  // Make sure data is gone.
  InitializeStorage(storage_path());
  EXPECT_FALSE(DoTestGet(key, &result));

  // Write data again.
  DoTestPut(key, value);

  // Data should have been preserved now.
  ResetStorage(storage_path());
  EXPECT_TRUE(DoTestGet(key, &result));
  EXPECT_EQ(value, result);
}

TEST_F(LocalStorageImplTest, CorruptionOnDisk) {
  base::HistogramTester histograms;
  auto key = StdStringToUint8Vector("key");
  auto value = StdStringToUint8Vector("value");

  DoTestPut(key, value);
  std::vector<uint8_t> result;
  EXPECT_TRUE(DoTestGet(key, &result));
  EXPECT_EQ(value, result);

  ShutDownStorage();

  // Delete manifest files to mess up opening DB.
  base::FilePath db_path = storage_path()
                               .Append(kLocalStoragePath)
                               .AppendASCII(kLocalStorageLeveldbName);
  base::FileEnumerator file_enum(db_path, true, base::FileEnumerator::FILES,
                                 FILE_PATH_LITERAL("MANIFEST*"));
  for (base::FilePath name = file_enum.Next(); !name.empty();
       name = file_enum.Next()) {
    base::DeleteFile(name);
  }

  // Make sure data is gone.
  InitializeStorage(storage_path());
  EXPECT_FALSE(DoTestGet(key, &result));

  // Write data again.
  DoTestPut(key, value);

  // Data should have been preserved now.
  ResetStorage(storage_path());
  EXPECT_TRUE(DoTestGet(key, &result));
  EXPECT_EQ(value, result);
  histograms.ExpectBucketCount(
      "LocalStorage.DatabaseOpen",
      leveldb_env::LevelDBStatusValue::LEVELDB_STATUS_IO_ERROR, 1);
}

TEST_F(LocalStorageImplTest, RecreateOnCommitFailure) {
  std::optional<base::RunLoop> open_loop;
  std::optional<base::RunLoop> destruction_loop;
  size_t num_database_open_requests = 0;
  context()->SetDatabaseOpenCallbackForTesting(base::BindLambdaForTesting([&] {
    ++num_database_open_requests;
    open_loop->Quit();
  }));

  auto key = StdStringToUint8Vector("key");
  auto value = StdStringToUint8Vector("value");

  open_loop.emplace();

  // Open three connections to the database. Two to the same StorageKey, and a
  // third to a different StorageKey.
  mojo::Remote<blink::mojom::StorageArea> area1;
  mojo::Remote<blink::mojom::StorageArea> area2;
  mojo::Remote<blink::mojom::StorageArea> area3;

  context()->BindStorageArea(
      blink::StorageKey::CreateFromStringForTesting("http://foobar.com"),
      area1.BindNewPipeAndPassReceiver());
  context()->BindStorageArea(
      blink::StorageKey::CreateFromStringForTesting("http://foobar.com"),
      area2.BindNewPipeAndPassReceiver());
  context()->BindStorageArea(
      blink::StorageKey::CreateFromStringForTesting("http://example.com"),
      area3.BindNewPipeAndPassReceiver());
  open_loop->Run();

  // Add observers to the first two connections.
  TestLevelDBObserver observer1;
  area1->AddObserver(observer1.Bind());
  TestLevelDBObserver observer2;
  area2->AddObserver(observer2.Bind());

  // Verify one attempt was made to open the database.
  ASSERT_EQ(1u, num_database_open_requests);

  // This loop will be Quit if and when the current database instance is
  // destroyed, which should happen after many commit failures.
  destruction_loop.emplace();

  bool first_database_destroyed = false;
  context()->GetDatabaseForTesting().PostTaskWithThisObject(
      base::BindLambdaForTesting([&](DomStorageDatabase* db) {
        db->MakeAllCommitsFailForTesting();
        db->SetDestructionCallbackForTesting(base::BindLambdaForTesting([&] {
          first_database_destroyed = true;
          destruction_loop->Quit();
        }));
      }));

  // Also prepare for another database connection, this time without making
  // commits fail.
  open_loop.emplace();
  num_database_open_requests = 0;
  context()->SetDatabaseOpenCallbackForTesting(base::BindLambdaForTesting([&] {
    ++num_database_open_requests;
    open_loop->Quit();
  }));

  // Start a put operation on the third connection before starting to commit
  // a lot of data on the first StorageKey. This put operation should result in
  // a pending commit that will get cancelled when the database is destroyed.
  area3->Put(key, value, std::nullopt, "source",
             base::BindOnce([](bool success) { EXPECT_TRUE(success); }));

  // Repeatedly write data to the database, to trigger enough commit errors.
  size_t values_written = 0;
  while (area1.is_connected()) {
    // Every write needs to be different to make sure there actually is a
    // change to commit.
    value[0]++;
    area1->Put(key, value, std::nullopt, "source",
               base::BindLambdaForTesting([&](bool success) {
                 EXPECT_TRUE(success);
                 values_written++;
               }));
    area1.FlushForTesting();
    // And we need to flush after every change. Otherwise changes get batched up
    // and only one commit is done some time later.
    context()->FlushStorageKeyForTesting(blink::StorageKey(
        blink::StorageKey::CreateFromStringForTesting("http://foobar.com")));
  }
  area1.reset();

  // Wait for LocalStorageImpl to try to reconnect to the database, and
  // Enough commit failures should happen during this loop to cause the database
  // to be destroyed.
  destruction_loop->Run();
  EXPECT_TRUE(first_database_destroyed);

  // The connection to the second area should end up closed as well.
  area2.FlushForTesting();
  EXPECT_FALSE(area2.is_connected());

  // Reconnect |area1| to the database, and try to read a value.
  context()->BindStorageArea(
      blink::StorageKey::CreateFromStringForTesting("http://foobar.com"),
      area1.BindNewPipeAndPassReceiver());
  base::RunLoop delete_loop;
  bool success = true;
  TestLevelDBObserver observer3;
  area1->AddObserver(observer3.Bind());
  area1->Delete(key, std::nullopt, "source",
                base::BindLambdaForTesting([&](bool success_in) {
                  success = success_in;
                  delete_loop.Quit();
                }));

  // The new database should be ready to go.
  open_loop->Run();
  ASSERT_EQ(1u, num_database_open_requests);

  delete_loop.Run();
  area1.reset();

  {
    // Committing data should now work.
    DoTestPut(key, value);
    std::vector<uint8_t> result;
    EXPECT_TRUE(DoTestGet(key, &result));
    EXPECT_EQ(value, result);
  }

  // Observers should have seen one Add event and a number of Change events for
  // all commits until the connection was closed.
  ASSERT_EQ(values_written, observer2.observations().size());
  for (size_t i = 0; i < values_written; ++i) {
    EXPECT_EQ(TestLevelDBObserver::Observation::kChange,
              observer2.observations()[i].type);
    EXPECT_EQ(Uint8VectorToStdString(key), observer2.observations()[i].key);
  }
}

TEST_F(LocalStorageImplTest, DontRecreateOnRepeatedCommitFailure) {
  // Ensure that the opened database always fails on write.
  std::optional<base::RunLoop> open_loop;
  size_t num_database_open_requests = 0;
  size_t num_databases_destroyed = 0;
  context()->SetDatabaseOpenCallbackForTesting(base::BindLambdaForTesting([&] {
    ++num_database_open_requests;
    open_loop->Quit();
  }));
  open_loop.emplace();

  auto key = StdStringToUint8Vector("key");
  auto value = StdStringToUint8Vector("value");

  // Open a connection to the database.
  mojo::Remote<blink::mojom::StorageArea> area;
  context()->BindStorageArea(
      blink::StorageKey::CreateFromStringForTesting("http://foobar.com"),
      area.BindNewPipeAndPassReceiver());
  open_loop->Run();

  // Ensure that all commits fail on the database, and that we observe its
  // destruction.
  context()->GetDatabaseForTesting().PostTaskWithThisObject(
      base::BindLambdaForTesting([&](DomStorageDatabase* db) {
        db->MakeAllCommitsFailForTesting();
        db->SetDestructionCallbackForTesting(
            base::BindLambdaForTesting([&] { ++num_databases_destroyed; }));
      }));

  // Verify one attempt was made to open the database.
  ASSERT_EQ(1u, num_database_open_requests);

  // Setup a new RunLoop so we can wait until LocalStorageImpl tries to
  // reconnect to the database, which should happen after several commit
  // errors.
  open_loop.emplace();

  // Repeatedly write data to the database, to trigger enough commit errors.
  std::optional<std::vector<uint8_t>> old_value;
  while (area.is_connected()) {
    // Every write needs to be different to make sure there actually is a
    // change to commit.
    value[0]++;
    area->Put(key, value, old_value, "source",
              base::BindLambdaForTesting(
                  [&](bool success) { EXPECT_TRUE(success); }));
    old_value = std::vector<uint8_t>(value);
    area.FlushForTesting();
    // And we need to flush after every change. Otherwise changes get batched up
    // and only one commit is done some time later.
    context()->FlushStorageKeyForTesting(blink::StorageKey(
        blink::StorageKey::CreateFromStringForTesting("http://foobar.com")));
  }
  area.reset();

  // Wait for LocalStorageImpl to try to reconnect to the database, and
  // connect that new request with a database implementation that always fails
  // on write.
  context()->SetDatabaseOpenCallbackForTesting(base::BindLambdaForTesting([&] {
    ++num_database_open_requests;
    open_loop->Quit();
  }));
  open_loop->Run();
  EXPECT_EQ(2u, num_database_open_requests);
  EXPECT_EQ(1u, num_databases_destroyed);
  context()->GetDatabaseForTesting().PostTaskWithThisObject(base::BindOnce(
      [](DomStorageDatabase* db) { db->MakeAllCommitsFailForTesting(); }));

  // Reconnect a area to the database, and repeatedly write data to it again.
  // This time all should just keep getting written, and commit errors are
  // getting ignored.
  context()->BindStorageArea(
      blink::StorageKey::CreateFromStringForTesting("http://foobar.com"),
      area.BindNewPipeAndPassReceiver());
  old_value = std::nullopt;
  for (int i = 0; i < 64; ++i) {
    // Every write needs to be different to make sure there actually is a
    // change to commit.
    value[0]++;
    base::test::TestFuture<bool> success_future;
    area->Put(key, value, old_value, "source", success_future.GetCallback());
    EXPECT_TRUE(success_future.Take());
    old_value = value;
    // And we need to flush after every change. Otherwise changes get batched up
    // and only one commit is done some time later.
    context()->FlushStorageKeyForTesting(blink::StorageKey(
        blink::StorageKey::CreateFromStringForTesting("http://foobar.com")));
  }

  // Should still be connected after all that.
  area.FlushForTesting();
  EXPECT_TRUE(area.is_connected());
}

class LocalStorageImplStaleDeletionTest : public LocalStorageImplTest {
 public:
  void UpdateAccessMetaData(const blink::StorageKey& storage_key,
                            const base::Time& last_accessed) {
    storage::LocalStorageAreaAccessMetaData data;
    data.set_last_accessed(last_accessed.ToInternalValue());
    SetDatabaseEntry("METAACCESS:" + storage_key.SerializeForLocalStorage(),
                     data.SerializeAsString());
  }

  void UpdateWriteMetaData(const blink::StorageKey& storage_key,
                           const base::Time& last_modified,
                           uint64_t size_bytes) {
    storage::LocalStorageAreaWriteMetaData data;
    data.set_last_modified(last_modified.ToInternalValue());
    data.set_size_bytes(size_bytes);
    SetDatabaseEntry("META:" + storage_key.SerializeForLocalStorage(),
                     data.SerializeAsString());
  }
};

TEST_F(LocalStorageImplStaleDeletionTest, StaleStorageAreaDeletion) {
  const auto storage_key1 =
      blink::StorageKey::CreateFromStringForTesting("http://foo.com");
  const auto storage_key2 =
      blink::StorageKey::CreateFromStringForTesting("http://bar.com");
  const auto storage_key3 =
      blink::StorageKey::CreateFromStringForTesting("http://baz.com");
  const auto storage_key4 =
      blink::StorageKey::CreateFromStringForTesting("http://qux.com");
  const auto storage_key5 =
      blink::StorageKey::CreateFromStringForTesting("http://cor.com");
  mojo::Remote<blink::mojom::StorageArea> area;

  // Load data into all storage areas.
  context()->BindStorageArea(storage_key1, area.BindNewPipeAndPassReceiver());
  area->Put(StdStringToUint8Vector("key"), StdStringToUint8Vector("value"),
            std::nullopt, "source", base::DoNothing());
  area.reset();
  context()->BindStorageArea(storage_key2, area.BindNewPipeAndPassReceiver());
  area->Put(StdStringToUint8Vector("key"), StdStringToUint8Vector("value"),
            std::nullopt, "source", base::DoNothing());
  area.reset();
  context()->BindStorageArea(storage_key3, area.BindNewPipeAndPassReceiver());
  area->Put(StdStringToUint8Vector("key"), StdStringToUint8Vector("value"),
            std::nullopt, "source", base::DoNothing());
  area.reset();
  context()->BindStorageArea(storage_key4, area.BindNewPipeAndPassReceiver());
  area->Put(StdStringToUint8Vector("key"), StdStringToUint8Vector("value"),
            std::nullopt, "source", base::DoNothing());
  area.reset();
  context()->BindStorageArea(storage_key5, area.BindNewPipeAndPassReceiver());
  base::test::TestFuture<bool> success_future;
  area->Put(StdStringToUint8Vector("key"), StdStringToUint8Vector("value"),
            std::nullopt, "source", success_future.GetCallback());
  EXPECT_TRUE(success_future.Take());
  area.reset();
  EXPECT_TRUE(base::test::RunUntil(
      [&]() { return GetDatabaseContents().size() == 16u; }));

  // Backdate metadata accessed and modified times so that storage_key3 and
  // storage_key4 should be purged, while storage_key1 and storage_key2 should
  // not. storage_key5 is left alone to test the default codepath.
  UpdateAccessMetaData(storage_key1, base::Time::Now() - base::Days(401));
  UpdateWriteMetaData(storage_key2, base::Time::Now() - base::Days(401), 0);
  UpdateAccessMetaData(storage_key3, base::Time::Now() - base::Days(401));
  UpdateWriteMetaData(storage_key3, base::Time::Now() - base::Days(401), 0);
  UpdateAccessMetaData(storage_key4, base::Time::Now() - base::Days(401));
  UpdateWriteMetaData(storage_key4, base::Time::Now() - base::Days(401), 0);

  // Restart local storage, force bind area for storage_key3, and trigger stale
  // storage area purging.
  ResetStorage(storage_path());
  context()->OverrideDeleteStaleStorageAreasDelayForTesting(base::Days(0));
  context()->ForceFakeOpenStorageAreaForTesting(storage_key3);
  WaitForDatabaseOpen();
  RunUntilIdle();

  // We should see that only the data for storage_key4 was cleared.
  EXPECT_TRUE(base::test::RunUntil(
      [&]() { return GetDatabaseContents().size() == 13u; }));
  for (const auto& entry : GetDatabaseContents()) {
    EXPECT_EQ(entry.first.find(storage_key4.origin().Serialize()),
              std::string::npos);
  }
}

TEST_F(LocalStorageImplStaleDeletionTest, Orphan) {
  // Nothing should be orphaned initially.
  mojo::Remote<blink::mojom::StorageArea> area;
  {
    base::HistogramTester histograms;
    ResetStorage(storage_path());
    context()->OverrideDeleteStaleStorageAreasDelayForTesting(base::Days(0));
    WaitForDatabaseOpen();
    RunUntilIdle();
    EXPECT_EQ(0, histograms.GetTotalSum(
                     "LocalStorage.OrphanStorageAreasOnStartupCount"));
  }

  // First party bucket doesn't qualify, even if it's old.
  const auto first_party_key =
      blink::StorageKey::CreateFromStringForTesting("http://firstparty/");
  context()->BindStorageArea(first_party_key,
                             area.BindNewPipeAndPassReceiver());
  area->Put(StdStringToUint8Vector("key"), StdStringToUint8Vector("value"),
            std::nullopt, "source", base::DoNothing());
  area.FlushForTesting();
  area.reset();
  RunUntilIdle();
  {
    base::HistogramTester histograms;
    ResetStorage(storage_path());
    context()->OverrideDeleteStaleStorageAreasDelayForTesting(base::Days(0));
    WaitForDatabaseOpen();
    RunUntilIdle();
    EXPECT_EQ(0, histograms.GetTotalSum(
                     "LocalStorage.OrphanStorageAreasOnStartupCount"));
    EXPECT_EQ(4u, GetDatabaseContents().size());

    UpdateAccessMetaData(first_party_key, base::Time::Now() - base::Days(2));
    UpdateWriteMetaData(first_party_key, base::Time::Now() - base::Days(2), 0);
    context()->FlushStorageKeyForTesting(first_party_key);
    ResetStorage(storage_path());
    context()->OverrideDeleteStaleStorageAreasDelayForTesting(base::Days(0));
    WaitForDatabaseOpen();
    RunUntilIdle();
    EXPECT_EQ(0, histograms.GetTotalSum(
                     "LocalStorage.OrphanStorageAreasOnStartupCount"));
    EXPECT_EQ(4u, GetDatabaseContents().size());
  }

  // First party nonce bucket does qualify, but only if it's old.
  const auto first_party_nonce_key = blink::StorageKey::CreateWithNonce(
      url::Origin::Create(GURL("http://firstpartynonce/")),
      base::UnguessableToken::Create());
  context()->BindStorageArea(first_party_nonce_key,
                             area.BindNewPipeAndPassReceiver());
  area->Put(StdStringToUint8Vector("key"), StdStringToUint8Vector("value"),
            std::nullopt, "source", base::DoNothing());
  area.FlushForTesting();
  area.reset();
  RunUntilIdle();
  {
    base::HistogramTester histograms;
    ResetStorage(storage_path());
    context()->OverrideDeleteStaleStorageAreasDelayForTesting(base::Days(0));
    WaitForDatabaseOpen();
    RunUntilIdle();
    EXPECT_EQ(0, histograms.GetTotalSum(
                     "LocalStorage.OrphanStorageAreasOnStartupCount"));
    EXPECT_EQ(7u, GetDatabaseContents().size());

    UpdateAccessMetaData(first_party_nonce_key,
                         base::Time::Now() - base::Days(2));
    UpdateWriteMetaData(first_party_nonce_key,
                        base::Time::Now() - base::Days(2), 0);
    context()->FlushStorageKeyForTesting(first_party_nonce_key);
    ResetStorage(storage_path());
    context()->OverrideDeleteStaleStorageAreasDelayForTesting(base::Days(0));
    WaitForDatabaseOpen();
    RunUntilIdle();
    EXPECT_EQ(1, histograms.GetTotalSum(
                     "LocalStorage.OrphanStorageAreasOnStartupCount"));
    EXPECT_EQ(4u, GetDatabaseContents().size());
  }

  // Third party bucket doesn't qualify, even if it's old.
  const auto third_party_key = blink::StorageKey::Create(
      url::Origin::Create(GURL("https://thirdparty/")),
      net::SchemefulSite(GURL("https://thirdparty2/")),
      blink::mojom::AncestorChainBit::kCrossSite);
  context()->BindStorageArea(third_party_key,
                             area.BindNewPipeAndPassReceiver());
  area->Put(StdStringToUint8Vector("key"), StdStringToUint8Vector("value"),
            std::nullopt, "source", base::DoNothing());
  area.FlushForTesting();
  area.reset();
  RunUntilIdle();
  {
    base::HistogramTester histograms;
    ResetStorage(storage_path());
    context()->OverrideDeleteStaleStorageAreasDelayForTesting(base::Days(0));
    WaitForDatabaseOpen();
    RunUntilIdle();
    EXPECT_EQ(0, histograms.GetTotalSum(
                     "LocalStorage.OrphanStorageAreasOnStartupCount"));
    EXPECT_EQ(7u, GetDatabaseContents().size());

    UpdateAccessMetaData(third_party_key, base::Time::Now() - base::Days(2));
    UpdateWriteMetaData(third_party_key, base::Time::Now() - base::Days(2), 0);
    context()->FlushStorageKeyForTesting(third_party_key);
    ResetStorage(storage_path());
    context()->OverrideDeleteStaleStorageAreasDelayForTesting(base::Days(0));
    WaitForDatabaseOpen();
    RunUntilIdle();
    EXPECT_EQ(0, histograms.GetTotalSum(
                     "LocalStorage.OrphanStorageAreasOnStartupCount"));
    EXPECT_EQ(7u, GetDatabaseContents().size());
  }

  // Third party nonce bucket does qualify, but only if it's old.
  const auto third_party_nonce_key = blink::StorageKey::Create(
      url::Origin::Create(GURL("https://thirdparty/")),
      net::SchemefulSite(url::Origin::Create(GURL("http://thirdparty2/"))
                             .DeriveNewOpaqueOrigin()),
      blink::mojom::AncestorChainBit::kCrossSite);
  context()->BindStorageArea(third_party_nonce_key,
                             area.BindNewPipeAndPassReceiver());
  area->Put(StdStringToUint8Vector("key"), StdStringToUint8Vector("value"),
            std::nullopt, "source", base::DoNothing());
  area.FlushForTesting();
  area.reset();
  RunUntilIdle();
  {
    base::HistogramTester histograms;
    ResetStorage(storage_path());
    context()->OverrideDeleteStaleStorageAreasDelayForTesting(base::Days(0));
    WaitForDatabaseOpen();
    RunUntilIdle();
    EXPECT_EQ(0, histograms.GetTotalSum(
                     "LocalStorage.OrphanStorageAreasOnStartupCount"));
    EXPECT_EQ(10u, GetDatabaseContents().size());

    UpdateAccessMetaData(third_party_nonce_key,
                         base::Time::Now() - base::Days(2));
    UpdateWriteMetaData(third_party_nonce_key,
                        base::Time::Now() - base::Days(2), 0);
    context()->FlushStorageKeyForTesting(third_party_nonce_key);
    ResetStorage(storage_path());
    context()->OverrideDeleteStaleStorageAreasDelayForTesting(base::Days(0));
    WaitForDatabaseOpen();
    RunUntilIdle();
    EXPECT_EQ(1, histograms.GetTotalSum(
                     "LocalStorage.OrphanStorageAreasOnStartupCount"));
    EXPECT_EQ(7u, GetDatabaseContents().size());
  }
}

#if BUILDFLAG(IS_COBALT)
TEST_F(LocalStorageImplStaleDeletionTest,
       CobaltSkipEmptyStaleStorageAreaDeletionCommit) {
  const auto storage_key =
      blink::StorageKey::CreateFromStringForTesting("http://foo.com");
  mojo::Remote<blink::mojom::StorageArea> area;
  context()->BindStorageArea(storage_key, area.BindNewPipeAndPassReceiver());
  base::test::TestFuture<bool> success_future;
  area->Put(StdStringToUint8Vector("key"), StdStringToUint8Vector("value"),
            std::nullopt, "source", success_future.GetCallback());
  EXPECT_TRUE(success_future.Take());
  area.reset();
  EXPECT_TRUE(
      base::test::RunUntil([&]() { return GetDatabaseContents().size() == 4u; }));

  // When kCobaltLocalStorageReuseLogsAndSkipEmptyCommits is enabled and there
  // are no stale storage areas, OnGotMetaDataToDeleteStaleStorageAreas() must
  // return early without posting an empty DeleteStorageKeys() commit or
  // emitting LocalStorage.StaleStorageAreasDeletedOnStartup*.
  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndEnableFeature(
        base::features::kCobaltLocalStorageReuseLogsAndSkipEmptyCommits);
    base::HistogramTester histograms;
    ResetStorage(storage_path());
    context()->OverrideDeleteStaleStorageAreasDelayForTesting(base::Days(0));
    WaitForDatabaseOpen();
    RunUntilIdle();
    histograms.ExpectTotalCount(
        "LocalStorage.OrphanStorageAreasOnStartupCount", 1);
    histograms.ExpectTotalCount(
        "LocalStorage.StaleStorageAreasDeletedOnStartupSuccess", 0);
    histograms.ExpectTotalCount(
        "LocalStorage.StaleStorageAreasDeletedOnStartupCount", 0);
    histograms.ExpectTotalCount(
        "Cobalt.Storage.LocalStorage.CommitDuration", 0);
  }
}

TEST_F(LocalStorageImplTest, CobaltOpenLockErrorWipeDeletesNothing) {
  auto key = StdStringToUint8Vector("key");
  auto value = StdStringToUint8Vector("value");
  DoTestPut(key, value);
  ShutDownStorage();

  // Hold the LevelDB LOCK so the next open fails with a non-corruption IOError.
  std::unique_ptr<leveldb::DB> lock_holder;
  {
    base::ScopedAllowBlockingForTesting allow_blocking;
    ASSERT_TRUE(leveldb_env::OpenDB(leveldb_env::Options(),
                                    storage_path()
                                        .Append(kLocalStoragePath)
                                        .AppendASCII(kLocalStorageLeveldbName)
                                        .AsUTF8Unsafe(),
                                    &lock_holder)
                    .ok());
  }

  // The open fails and takes the wipe path, but DestroyDB() needs the same
  // LOCK, so the wipe deletes nothing.
  base::HistogramTester histograms;
  InitializeStorage(storage_path());
  WaitForDatabaseOpen();
  EXPECT_FALSE(histograms.GetAllSamples("Cobalt.LocalStorage.DatabaseOpenError")
                   .empty());
  EXPECT_FALSE(
      histograms.GetAllSamples("Cobalt.LocalStorage.DatabaseFileError.Open")
          .empty());
  EXPECT_FALSE(
      histograms.GetAllSamples("Cobalt.LocalStorage.DatabaseWipeResult")
          .empty());
  histograms.ExpectBucketCount("Cobalt.LocalStorage.DatabaseWipeResult",
                               leveldb_env::LEVELDB_STATUS_OK, 0);
  ShutDownStorage();

  lock_holder.reset();
  InitializeStorage(storage_path());
  std::vector<uint8_t> result;
  EXPECT_TRUE(DoTestGet(key, &result));
  EXPECT_EQ(value, result);
}

TEST_F(LocalStorageImplTest, CobaltMissingCurrentFileIsRecorded) {
  auto key = StdStringToUint8Vector("key");
  auto value = StdStringToUint8Vector("value");
  DoTestPut(key, value);
  ShutDownStorage();

  {
    base::HistogramTester histograms;
    InitializeStorage(storage_path());
    WaitForDatabaseOpen();
    histograms.ExpectUniqueSample("Cobalt.LocalStorage.MissingCurrentFile",
                                  false, 1);
    ShutDownStorage();
  }

  ASSERT_TRUE(base::DeleteFile(storage_path()
                                   .Append(kLocalStoragePath)
                                   .AppendASCII(kLocalStorageLeveldbName)
                                   .AppendASCII("CURRENT")));
  // LevelDB silently starts a new database without an open error. It replays
  // the .log files, so only data already compacted into .ldb files is lost.
  base::HistogramTester histograms;
  InitializeStorage(storage_path());
  WaitForDatabaseOpen();
  histograms.ExpectUniqueSample("Cobalt.LocalStorage.MissingCurrentFile", true,
                                1);
  histograms.ExpectTotalCount("Cobalt.LocalStorage.DatabaseOpenError", 0);
}

TEST_F(LocalStorageImplTest, CobaltUnreadableManifestWipeIsRecorded) {
  auto key = StdStringToUint8Vector("key");
  auto value = StdStringToUint8Vector("value");
  DoTestPut(key, value);
  ShutDownStorage();

  // Replace the MANIFEST with a directory so every open fails with a
  // non-corruption error, and the database is wiped.
  base::FilePath db_path = storage_path()
                               .Append(kLocalStoragePath)
                               .AppendASCII(kLocalStorageLeveldbName);
  base::FileEnumerator file_enum(db_path, false, base::FileEnumerator::FILES,
                                 FILE_PATH_LITERAL("MANIFEST*"));
  for (base::FilePath name = file_enum.Next(); !name.empty();
       name = file_enum.Next()) {
    ASSERT_TRUE(base::DeleteFile(name));
    ASSERT_TRUE(base::CreateDirectory(name));
  }

  base::HistogramTester histograms;
  InitializeStorage(storage_path());
  std::vector<uint8_t> result;
  EXPECT_FALSE(DoTestGet(key, &result));
  histograms.ExpectTotalCount("Cobalt.LocalStorage.DatabaseOpenError", 1);
  histograms.ExpectTotalCount("Cobalt.LocalStorage.DatabaseFileError.Open", 1);
  histograms.ExpectUniqueSample("Cobalt.LocalStorage.DatabaseWipeResult",
                                leveldb_env::LEVELDB_STATUS_OK, 1);
}

TEST_F(LocalStorageImplTest, CobaltCommitErrorDiagnosticsAreRecorded) {
  const auto storage_key =
      blink::StorageKey::CreateFromStringForTesting("http://foobar.com");
  auto key = StdStringToUint8Vector("key");
  auto other_key = StdStringToUint8Vector("other_key");
  auto last_key = StdStringToUint8Vector("last_key");
  auto value = StdStringToUint8Vector("value");
  mojo::Remote<blink::mojom::StorageArea> area;
  context()->BindStorageArea(storage_key, area.BindNewPipeAndPassReceiver());
  WaitForDatabaseOpen();
  context()->GetDatabaseForTesting().PostTaskWithThisObject(
      base::BindOnce([](DomStorageDatabase* db) {
        db->FailNextCommitsForTesting(
            2, leveldb_env::MakeIOError("000004.log", "EIO",
                                        leveldb_env::kWritableFileAppend,
                                        base::File::FILE_ERROR_IO));
      }));

  base::HistogramTester histograms;
  for (const auto& k : {key, other_key, last_key}) {
    base::test::TestFuture<bool> put_future;
    area->Put(k, value, std::nullopt, "source", put_future.GetCallback());
    EXPECT_TRUE(put_future.Take());
    context()->FlushStorageKeyForTesting(storage_key);
    RunUntilIdle();
  }

  // The OS error is recorded once for the run of two failed commits, and the
  // run's length when the third commit succeeds.
  histograms.ExpectUniqueSample("Cobalt.LocalStorage.DatabaseFileError.Commit",
                                -base::File::FILE_ERROR_IO, 1);
  histograms.ExpectUniqueSample("Cobalt.LocalStorage.CommitErrorStreak", 2, 1);
  histograms.ExpectTotalCount("Cobalt.LocalStorage.DatabaseCommitError", 0);

  // The failed batches were dropped: only the last write reaches disk.
  area.reset();
  ResetStorage(storage_path());
  std::vector<uint8_t> result;
  EXPECT_FALSE(DoTestGet(key, &result));
  EXPECT_FALSE(DoTestGet(other_key, &result));
  EXPECT_TRUE(DoTestGet(last_key, &result));
}

TEST_F(LocalStorageImplTest, CobaltCommitErrorWipeResultIsRecorded) {
  const auto storage_key =
      blink::StorageKey::CreateFromStringForTesting("http://foobar.com");
  auto key = StdStringToUint8Vector("key");
  auto value = StdStringToUint8Vector("value");
  mojo::Remote<blink::mojom::StorageArea> area;
  context()->BindStorageArea(storage_key, area.BindNewPipeAndPassReceiver());
  WaitForDatabaseOpen();

  base::HistogramTester histograms;
  context()->GetDatabaseForTesting().PostTaskWithThisObject(
      base::BindOnce([](DomStorageDatabase* db) {
        db->FailNextCommitsForTesting(100,
                                      leveldb::Status::Corruption("corrupt"));
      }));
  // DeleteAndRecreateDatabase() closes the area's pipe.
  while (area.is_connected()) {
    value[0]++;
    area->Put(key, value, std::nullopt, "source", base::DoNothing());
    area.FlushForTesting();
    context()->FlushStorageKeyForTesting(storage_key);
  }
  histograms.ExpectUniqueSample(
      "Cobalt.LocalStorage.DatabaseCommitError",
      leveldb_env::LevelDBStatusValue::LEVELDB_STATUS_CORRUPTION, 1);
  histograms.ExpectUniqueSample("Cobalt.LocalStorage.DatabaseFileError.Commit",
                                base::File::FILE_OK, 1);
  histograms.ExpectTotalCount("Cobalt.LocalStorage.CommitErrorStreak", 0);
  // DestroyDB() runs asynchronously.
  RunUntilIdle();
  histograms.ExpectUniqueSample("Cobalt.LocalStorage.DatabaseWipeResult",
                                leveldb_env::LEVELDB_STATUS_OK, 1);
}

TEST_F(LocalStorageImplTest, CobaltCommitIOErrorsReopenInPlaceAndPersist) {
  base::test::ScopedFeatureList features(
      base::features::kCobaltLocalStorageErrorRecovery);
  const auto storage_key =
      blink::StorageKey::CreateFromStringForTesting("http://foobar.com");
  auto old_key = StdStringToUint8Vector("old_key");
  auto key = StdStringToUint8Vector("key");
  auto value = StdStringToUint8Vector("value");
  DoTestPut(old_key, value);
  EXPECT_TRUE(base::test::RunUntil(
      [&]() { return GetDatabaseContents().size() == 4u; }));

  base::HistogramTester histograms;
  mojo::Remote<blink::mojom::StorageArea> area;
  context()->BindStorageArea(storage_key, area.BindNewPipeAndPassReceiver());
  context()->GetDatabaseForTesting().PostTaskWithThisObject(
      base::BindOnce([](DomStorageDatabase* db) {
        // Upstream's threshold is "more than 8" consecutive errors.
        db->FailNextCommitsForTesting(
            9, leveldb_env::MakeIOError("000003.log", "EIO",
                                        leveldb_env::kWritableFileAppend,
                                        base::File::FILE_ERROR_IO));
      }));
  for (int i = 0; i < 9; ++i) {
    value[0]++;
    base::test::TestFuture<bool> put_future;
    area->Put(key, value, std::nullopt, "source", put_future.GetCallback());
    EXPECT_TRUE(put_future.Take());
    context()->FlushStorageKeyForTesting(storage_key);
    RunUntilIdle();
  }

  // The DB was reopened instead of destroyed, the area stayed bound, and the
  // value written during the outage was rewritten to disk.
  histograms.ExpectUniqueSample(
      "Cobalt.LocalStorage.RecoveryEvent",
      LocalStorageRecoveryEvent::kCommitErrorReopenSucceeded, 1);
  histograms.ExpectUniqueSample("Cobalt.LocalStorage.DatabaseFileError.Commit",
                                -base::File::FILE_ERROR_IO, 1);
  histograms.ExpectTotalCount("Cobalt.LocalStorage.DatabaseCommitError", 0);
  // The reopen ends the streak, so it is not a recovered streak.
  histograms.ExpectTotalCount("Cobalt.LocalStorage.CommitErrorStreak", 0);
  area.FlushForTesting();
  EXPECT_TRUE(area.is_connected());
  area.reset();
  ResetStorage(storage_path());
  std::vector<uint8_t> result;
  EXPECT_TRUE(DoTestGet(old_key, &result));
  EXPECT_TRUE(DoTestGet(key, &result));
  EXPECT_EQ(value, result);
}

TEST_F(LocalStorageImplTest, CobaltSingleFailedCommitIsRetried) {
  base::test::ScopedFeatureList features(
      base::features::kCobaltLocalStorageErrorRecovery);
  const auto storage_key =
      blink::StorageKey::CreateFromStringForTesting("http://foobar.com");
  auto old_key = StdStringToUint8Vector("old_key");
  auto key = StdStringToUint8Vector("key");
  auto value = StdStringToUint8Vector("value");
  DoTestPut(old_key, value);

  mojo::Remote<blink::mojom::StorageArea> area;
  context()->BindStorageArea(storage_key, area.BindNewPipeAndPassReceiver());
  context()->GetDatabaseForTesting().PostTaskWithThisObject(
      base::BindOnce([](DomStorageDatabase* db) {
        db->FailNextCommitsForTesting(
            1, leveldb_env::MakeIOError("000004.log", "EACCES",
                                        leveldb_env::kNewWritableFile,
                                        base::File::FILE_ERROR_ACCESS_DENIED));
      }));
  // One failed commit, far below the reopen threshold, and no later write to
  // the same key: the value must still reach disk.
  base::HistogramTester histograms;
  base::test::TestFuture<bool> put_future;
  area->Put(key, value, std::nullopt, "source", put_future.GetCallback());
  EXPECT_TRUE(put_future.Take());
  context()->FlushStorageKeyForTesting(storage_key);
  RunUntilIdle();
  histograms.ExpectTotalCount("Cobalt.LocalStorage.CommitErrorStreak", 0);

  // The next commit carries the retry and succeeds.
  context()->FlushStorageKeyForTesting(storage_key);
  RunUntilIdle();
  histograms.ExpectUniqueSample("Cobalt.LocalStorage.DatabaseFileError.Commit",
                                -base::File::FILE_ERROR_ACCESS_DENIED, 1);
  histograms.ExpectUniqueSample("Cobalt.LocalStorage.CommitErrorStreak", 1, 1);
  histograms.ExpectTotalCount("Cobalt.LocalStorage.RecoveryEvent", 0);

  area.reset();
  ResetStorage(storage_path());
  std::vector<uint8_t> result;
  EXPECT_TRUE(DoTestGet(old_key, &result));
  EXPECT_TRUE(DoTestGet(key, &result));
  EXPECT_EQ(value, result);
}

TEST_F(LocalStorageImplTest, CobaltCommitCorruptionStillWipesWithRecovery) {
  base::test::ScopedFeatureList features(
      base::features::kCobaltLocalStorageErrorRecovery);
  const auto storage_key =
      blink::StorageKey::CreateFromStringForTesting("http://foobar.com");
  auto key = StdStringToUint8Vector("key");
  auto value = StdStringToUint8Vector("value");
  mojo::Remote<blink::mojom::StorageArea> area;
  context()->BindStorageArea(storage_key, area.BindNewPipeAndPassReceiver());
  WaitForDatabaseOpen();

  base::HistogramTester histograms;
  context()->GetDatabaseForTesting().PostTaskWithThisObject(
      base::BindOnce([](DomStorageDatabase* db) {
        db->FailNextCommitsForTesting(100,
                                      leveldb::Status::Corruption("corrupt"));
      }));
  // DeleteAndRecreateDatabase() closes the area's pipe.
  while (area.is_connected()) {
    value[0]++;
    area->Put(key, value, std::nullopt, "source", base::DoNothing());
    area.FlushForTesting();
    context()->FlushStorageKeyForTesting(storage_key);
  }
  histograms.ExpectUniqueSample(
      "Cobalt.LocalStorage.DatabaseCommitError",
      leveldb_env::LevelDBStatusValue::LEVELDB_STATUS_CORRUPTION, 1);
  histograms.ExpectUniqueSample("Cobalt.LocalStorage.DatabaseFileError.Commit",
                                base::File::FILE_OK, 1);
  histograms.ExpectTotalCount("Cobalt.LocalStorage.RecoveryEvent", 0);
  // DestroyDB() runs asynchronously.
  RunUntilIdle();
  histograms.ExpectUniqueSample("Cobalt.LocalStorage.DatabaseWipeResult",
                                leveldb_env::LEVELDB_STATUS_OK, 1);
}

TEST_F(LocalStorageImplTest, CobaltReopenBudgetExhaustedRewritesOnNextSuccess) {
  base::test::ScopedFeatureList features(
      base::features::kCobaltLocalStorageErrorRecovery);
  const auto storage_key =
      blink::StorageKey::CreateFromStringForTesting("http://foobar.com");
  auto dropped_key = StdStringToUint8Vector("dropped_key");
  auto later_key = StdStringToUint8Vector("later_key");
  auto value = StdStringToUint8Vector("value");

  mojo::Remote<blink::mojom::StorageArea> area;
  context()->BindStorageArea(storage_key, area.BindNewPipeAndPassReceiver());
  WaitForDatabaseOpen();
  // 3 reopens (9 failures each, where each reopen's immediate rewrite counts
  // as failure #1 of the next run) + 9 failures after budget is spent = 36.
  context()->GetDatabaseForTesting().PostTaskWithThisObject(
      base::BindOnce([](DomStorageDatabase* db) {
        db->FailNextCommitsForTesting(
            36, leveldb_env::MakeIOError("000005.log", "ENOSPC",
                                         leveldb_env::kWritableFileAppend,
                                         base::File::FILE_ERROR_NO_SPACE));
      }));

  base::HistogramTester histograms;
  {
    base::test::TestFuture<bool> put_future;
    area->Put(dropped_key, value, std::nullopt, "source",
              put_future.GetCallback());
    EXPECT_TRUE(put_future.Take());
    context()->FlushStorageKeyForTesting(storage_key);
    RunUntilIdle();
  }
  // Drive the remaining 32 manual flushes (3 immediate rewrites consume the
  // other 3 failures) to exhaust the 3-reopen budget and hit retries_stopped_.
  for (int i = 0; i < 32; ++i) {
    context()->FlushStorageKeyForTesting(storage_key);
    RunUntilIdle();
  }
  histograms.ExpectUniqueSample(
      "Cobalt.LocalStorage.RecoveryEvent",
      LocalStorageRecoveryEvent::kCommitErrorReopenSucceeded, 3);
  histograms.ExpectTotalCount("Cobalt.LocalStorage.DatabaseCommitError", 0);
  histograms.ExpectTotalCount("Cobalt.LocalStorage.DatabaseWipeResult", 0);

  // Once the outage heals, a later write succeeds and schedules a full rewrite
  // of the keys dropped while timed retries were stopped.
  {
    base::test::TestFuture<bool> put_future;
    area->Put(later_key, value, std::nullopt, "source",
              put_future.GetCallback());
    EXPECT_TRUE(put_future.Take());
    context()->FlushStorageKeyForTesting(storage_key);
    RunUntilIdle();
  }
  context()->FlushStorageKeyForTesting(storage_key);
  RunUntilIdle();

  area.reset();
  ResetStorage(storage_path());
  std::vector<uint8_t> result;
  EXPECT_TRUE(DoTestGet(dropped_key, &result));
  EXPECT_EQ(value, result);
  EXPECT_TRUE(DoTestGet(later_key, &result));
  EXPECT_EQ(value, result);
}

TEST_F(LocalStorageImplTest, FlushWithStatusWhenCleanReturnsTrue) {
  WaitForDatabaseOpen();
  base::test::TestFuture<bool> flush_future;
  context()->FlushWithStatus(flush_future.GetCallback());
  EXPECT_TRUE(flush_future.Take());
}

TEST_F(LocalStorageImplTest, FlushWithStatusCommitsDirtyAndInFlightWrites) {
  const auto storage_key =
      blink::StorageKey::CreateFromStringForTesting("http://foobar.com");
  auto key1 = StdStringToUint8Vector("key1");
  auto value1 = StdStringToUint8Vector("value1");
  auto key2 = StdStringToUint8Vector("key2");
  auto value2 = StdStringToUint8Vector("value2");

  mojo::Remote<blink::mojom::StorageArea> area;
  context()->BindStorageArea(storage_key, area.BindNewPipeAndPassReceiver());
  WaitForDatabaseOpen();

  base::test::TestFuture<bool> put1;
  area->Put(key1, value1, std::nullopt, "source", put1.GetCallback());
  EXPECT_TRUE(put1.Take());

  // Pause the database sequence so the first commit stays in flight while a
  // second write is queued and FlushWithStatus() runs.
  auto blocker = base::MakeRefCounted<DatabaseBlocker>();
  base::ScopedClosureRunner unblock_guard(
      base::BindOnce(&DatabaseBlocker::Signal, blocker));
  context()->GetDatabaseForTesting().PostTaskWithThisObject(
      base::BindOnce([](scoped_refptr<DatabaseBlocker> db_blocker,
                        DomStorageDatabase*) { db_blocker->Wait(); },
                     blocker));

  context()->Flush();
  area->Put(key2, value2, std::nullopt, "source", base::DoNothing());
  area.FlushForTesting();

  base::test::TestFuture<bool> flush_future;
  context()->FlushWithStatus(flush_future.GetCallback());
  EXPECT_FALSE(flush_future.IsReady());
  unblock_guard.RunAndReset();
  EXPECT_TRUE(flush_future.Take());

  base::test::TestFuture<int> commit_count_future;
  context()
      ->GetDatabaseForTesting()
      .AsyncCall(&DomStorageDatabase::total_commit_count_for_testing)
      .Then(commit_count_future.GetCallback());
  EXPECT_EQ(2, commit_count_future.Take());

  base::test::TestFuture<bool> needs_flush;
  context()->NeedsFlushForTesting(needs_flush.GetCallback());
  EXPECT_FALSE(needs_flush.Take());

  area.reset();
  ResetStorage(storage_path());
  std::vector<uint8_t> result;
  EXPECT_TRUE(DoTestGet(key1, &result));
  EXPECT_EQ(value1, result);
  EXPECT_TRUE(DoTestGet(key2, &result));
  EXPECT_EQ(value2, result);
}

TEST_F(LocalStorageImplTest, FlushWithStatusReturnsFalseOnCommitFailure) {
  const auto storage_key =
      blink::StorageKey::CreateFromStringForTesting("http://foobar.com");
  mojo::Remote<blink::mojom::StorageArea> area;
  context()->BindStorageArea(storage_key, area.BindNewPipeAndPassReceiver());
  WaitForDatabaseOpen();

  context()->GetDatabaseForTesting().PostTaskWithThisObject(base::BindOnce(
      [](DomStorageDatabase* db) { db->MakeAllCommitsFailForTesting(); }));

  base::test::TestFuture<bool> put_future;
  area->Put(StdStringToUint8Vector("key"), StdStringToUint8Vector("value"),
            std::nullopt, "source", put_future.GetCallback());
  EXPECT_TRUE(put_future.Take());

  base::test::TestFuture<bool> flush_future;
  context()->FlushWithStatus(flush_future.GetCallback());
  EXPECT_FALSE(flush_future.Take());
}

TEST_F(LocalStorageImplTest, FlushWithStatusReturnsFalseWhenOneAreaFails) {
  const auto storage_key1 =
      blink::StorageKey::CreateFromStringForTesting("http://area1.com");
  const auto storage_key2 =
      blink::StorageKey::CreateFromStringForTesting("http://area2.com");
  auto key1 = StdStringToUint8Vector("key1");
  auto value1 = StdStringToUint8Vector("value1");
  auto key2 = StdStringToUint8Vector("key2");
  auto value2 = StdStringToUint8Vector("value2");

  mojo::Remote<blink::mojom::StorageArea> area1;
  mojo::Remote<blink::mojom::StorageArea> area2;
  context()->BindStorageArea(storage_key1, area1.BindNewPipeAndPassReceiver());
  context()->BindStorageArea(storage_key2, area2.BindNewPipeAndPassReceiver());
  WaitForDatabaseOpen();

  base::test::TestFuture<bool> put1;
  area1->Put(key1, value1, std::nullopt, "source", put1.GetCallback());
  EXPECT_TRUE(put1.Take());

  // Queue area1's commit while the database sequence is paused, then arm a
  // single commit failure so area1 succeeds and area2 fails under the same
  // FlushWithStatus() barrier.
  auto blocker = base::MakeRefCounted<DatabaseBlocker>();
  base::ScopedClosureRunner unblock_guard(
      base::BindOnce(&DatabaseBlocker::Signal, blocker));
  context()->GetDatabaseForTesting().PostTaskWithThisObject(
      base::BindOnce([](scoped_refptr<DatabaseBlocker> db_blocker,
                        DomStorageDatabase*) { db_blocker->Wait(); },
                     blocker));

  context()->FlushStorageKeyForTesting(storage_key1);
  context()->GetDatabaseForTesting().PostTaskWithThisObject(
      base::BindOnce([](DomStorageDatabase* db) {
        db->FailNextCommitsForTesting(1, leveldb::Status::IOError("simulated"));
      }));

  area2->Put(key2, value2, std::nullopt, "source", base::DoNothing());
  area2.FlushForTesting();

  base::test::TestFuture<bool> flush_future;
  context()->FlushWithStatus(flush_future.GetCallback());
  EXPECT_FALSE(flush_future.IsReady());
  unblock_guard.RunAndReset();
  EXPECT_FALSE(flush_future.Take());

  area1.reset();
  area2.reset();
  ResetStorage(storage_path());

  mojo::Remote<blink::mojom::StorageArea> verify_area1;
  mojo::Remote<blink::mojom::StorageArea> verify_area2;
  context()->BindStorageArea(storage_key1,
                             verify_area1.BindNewPipeAndPassReceiver());
  context()->BindStorageArea(storage_key2,
                             verify_area2.BindNewPipeAndPassReceiver());
  std::vector<blink::mojom::KeyValuePtr> area1_entries;
  ASSERT_TRUE(test::GetAllSync(verify_area1.get(), &area1_entries));
  ASSERT_EQ(1u, area1_entries.size());
  EXPECT_EQ(key1, area1_entries[0]->key);
  EXPECT_EQ(value1, area1_entries[0]->value);

  std::vector<blink::mojom::KeyValuePtr> area2_entries;
  ASSERT_TRUE(test::GetAllSync(verify_area2.get(), &area2_entries));
  EXPECT_TRUE(area2_entries.empty());
}

// User journey: a caller waiting on FlushWithStatus() during shutdown receives
// false instead of hanging or dropping the callback.
TEST_F(LocalStorageImplTest, FlushWithStatusReturnsFalseOnShutDown) {
  const auto storage_key =
      blink::StorageKey::CreateFromStringForTesting("http://foobar.com");
  mojo::Remote<blink::mojom::StorageArea> area;
  context()->BindStorageArea(storage_key, area.BindNewPipeAndPassReceiver());
  WaitForDatabaseOpen();

  base::test::TestFuture<bool> put_future;
  area->Put(StdStringToUint8Vector("key"), StdStringToUint8Vector("value"),
            std::nullopt, "source", put_future.GetCallback());
  EXPECT_TRUE(put_future.Take());

  base::test::TestFuture<bool> flush_future;
  context()->FlushWithStatus(flush_future.GetCallback());
  EXPECT_FALSE(flush_future.IsReady());
  ShutDownStorage();
  EXPECT_FALSE(flush_future.Take());
}

TEST_F(LocalStorageImplTest, FlushWithStatusReturnsFalseOnPurgeMemory) {
  const auto storage_key =
      blink::StorageKey::CreateFromStringForTesting("http://foobar.com");
  mojo::Remote<blink::mojom::StorageArea> area;
  context()->BindStorageArea(storage_key, area.BindNewPipeAndPassReceiver());
  WaitForDatabaseOpen();

  base::test::TestFuture<bool> put_future;
  area->Put(StdStringToUint8Vector("key"), StdStringToUint8Vector("value"),
            std::nullopt, "source", put_future.GetCallback());
  EXPECT_TRUE(put_future.Take());

  auto blocker = base::MakeRefCounted<DatabaseBlocker>();
  base::ScopedClosureRunner unblock_guard(
      base::BindOnce(&DatabaseBlocker::Signal, blocker));
  context()->GetDatabaseForTesting().PostTaskWithThisObject(
      base::BindOnce([](scoped_refptr<DatabaseBlocker> db_blocker,
                        DomStorageDatabase*) { db_blocker->Wait(); },
                     blocker));

  // Drop the binding so the area schedules an immediate commit and becomes
  // eligible for deletion by PurgeMemory() while that commit is still active.
  area.reset();
  base::RunLoop().RunUntilIdle();

  base::test::TestFuture<bool> flush_future;
  context()->FlushWithStatus(flush_future.GetCallback());
  EXPECT_FALSE(flush_future.IsReady());

  context()->PurgeMemory();
  EXPECT_FALSE(flush_future.Take());
  unblock_guard.RunAndReset();
}

TEST_F(LocalStorageImplTest, FlushWithStatusReturnsFalseWhenInMemory) {
  ResetStorage(base::FilePath());
  base::test::TestFuture<bool> flush_future;
  context()->FlushWithStatus(flush_future.GetCallback());
  EXPECT_FALSE(flush_future.Take());
}
#endif  // BUILDFLAG(IS_COBALT)

}  // namespace storage
