// Copyright 2018 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifdef UNSAFE_BUFFERS_BUILD
// TODO(crbug.com/390223051): Remove C-library calls to fix the errors.
#pragma allow_unsafe_libc_calls
#endif

#include "gpu/command_buffer/service/gr_shader_cache.h"

#include <thread>
#include <vector>

#include "base/base64.h"
#include "base/command_line.h"
#include "base/test/scoped_feature_list.h"
#include "gpu/config/gpu_finch_features.h"
#include "testing/gtest/include/gtest/gtest.h"

#if BUILDFLAG(IS_COBALT) && (BUILDFLAG(IS_ANDROID) || BUILDFLAG(IS_STARBOARD))
#include <optional>
#include <set>
#endif  // BUILDFLAG(IS_COBALT) &&
        // (BUILDFLAG(IS_ANDROID) || BUILDFLAG(IS_STARBOARD))

namespace gpu {
namespace raster {
namespace {
constexpr char kShaderKey[] = "key";
constexpr char kShader[] = "shader";
constexpr size_t kCacheLimit = 1024u;

}  // namespace

class GrShaderCacheTest : public GrShaderCache::Client, public testing::Test {
 public:
  GrShaderCacheTest() : cache_(kCacheLimit, this) {}

  void StoreShader(const std::string& key, const std::string& shader) override {
    disk_cache_[key] = shader;
  }

  GrShaderCache cache_;
  std::unordered_map<std::string, std::string> disk_cache_;
};

TEST_F(GrShaderCacheTest, DoesNotCacheForIncognito) {
  int32_t incognito_client_id = 2;
  auto key = SkData::MakeWithCString(kShaderKey);
  auto shader = SkData::MakeWithCString(kShader);
#if BUILDFLAG(IS_COBALT)
  // Cobalt's single-process bypasses Chromium's multi-process GpuClient IPC routing,
  // meaning `client_ids_to_cache_on_disk_` is not populated. Cobalt overrides the
  // cache restriction by checking the command-line flag. 
  base::CommandLine::ForCurrentProcess()->AppendSwitch("incognito");
#endif
  {
    GrShaderCache::ScopedCacheUse cache_use(&cache_, incognito_client_id);
    EXPECT_EQ(cache_.load(*key), nullptr);
    cache_.store(*key, *shader);
  }
  EXPECT_EQ(disk_cache_.size(), 0u);

  int32_t regular_client_id = 3;
#if BUILDFLAG(IS_COBALT)
  base::CommandLine::ForCurrentProcess()->RemoveSwitch("incognito");
#endif
  cache_.CacheClientIdOnDisk(regular_client_id);
  {
    GrShaderCache::ScopedCacheUse cache_use(&cache_, regular_client_id);
    auto cached_shader = cache_.load(*key);
    ASSERT_TRUE(cached_shader);
    EXPECT_TRUE(cached_shader->equals(shader.get()));
  }
  EXPECT_EQ(disk_cache_.size(), 1u);

  {
    GrShaderCache::ScopedCacheUse cache_use(&cache_, regular_client_id);
    auto second_key = SkData::MakeWithCString("key2");
    EXPECT_EQ(cache_.load(*second_key), nullptr);
    cache_.store(*second_key, *shader);
  }
  EXPECT_EQ(disk_cache_.size(), 2u);
}

TEST_F(GrShaderCacheTest, LoadedFromDisk) {
  int32_t regular_client_id = 3;
  cache_.CacheClientIdOnDisk(regular_client_id);
  auto key = SkData::MakeWithCopy(kShaderKey, strlen(kShaderKey));
  auto shader = SkData::MakeWithCString(kShader);

  std::string key_str(static_cast<const char*>(key->data()), key->size());
  std::string shader_str(static_cast<const char*>(shader->data()),
                         shader->size());
  std::string encoded_key = base::Base64Encode(key_str);
  cache_.PopulateCache(encoded_key, shader_str);
  {
    GrShaderCache::ScopedCacheUse cache_use(&cache_, regular_client_id);
    auto cached_shader = cache_.load(*key);
    ASSERT_TRUE(cached_shader);
    EXPECT_TRUE(cached_shader->equals(shader.get()));
  }
  EXPECT_EQ(disk_cache_.size(), 0u);
}

TEST_F(GrShaderCacheTest, EnforcesLimits) {
  int32_t regular_client_id = 3;
  cache_.CacheClientIdOnDisk(regular_client_id);

  auto key = SkData::MakeWithCopy(kShaderKey, strlen(kShaderKey));
  auto shader = SkData::MakeUninitialized(kCacheLimit);
  {
    GrShaderCache::ScopedCacheUse cache_use(&cache_, regular_client_id);
    EXPECT_EQ(cache_.load(*key), nullptr);
    cache_.store(*key, *shader);
  }
  EXPECT_EQ(cache_.num_cache_entries(), 1u);

  {
    auto second_key = SkData::MakeWithCString("key2");
    GrShaderCache::ScopedCacheUse cache_use(&cache_, regular_client_id);
    EXPECT_EQ(cache_.load(*second_key), nullptr);
    cache_.store(*second_key, *shader);
  }
  EXPECT_EQ(cache_.num_cache_entries(), 1u);

  {
    auto third_key = SkData::MakeWithCString("key3");
    GrShaderCache::ScopedCacheUse cache_use(&cache_, regular_client_id);
    EXPECT_EQ(cache_.load(*third_key), nullptr);
    std::string key_str(static_cast<const char*>(third_key->data()),
                        third_key->size());
    std::string shader_str(static_cast<const char*>(shader->data()),
                           shader->size());
    cache_.PopulateCache(key_str, shader_str);
  }
  EXPECT_EQ(cache_.num_cache_entries(), 1u);
}

TEST_F(GrShaderCacheTest, MemoryPressure) {
  int32_t regular_client_id = 3;
  cache_.CacheClientIdOnDisk(regular_client_id);

  auto key = SkData::MakeWithCopy(kShaderKey, strlen(kShaderKey));
  auto shader = SkData::MakeUninitialized(kCacheLimit);
  {
    GrShaderCache::ScopedCacheUse cache_use(&cache_, regular_client_id);
    EXPECT_EQ(cache_.load(*key), nullptr);
    cache_.store(*key, *shader);
  }
  EXPECT_EQ(cache_.num_cache_entries(), 1u);

  cache_.PurgeMemory(
      base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_CRITICAL);
  EXPECT_EQ(cache_.num_cache_entries(), 0u);
}

TEST_F(GrShaderCacheTest, AggressiveCacheAndMemoryPressure) {
  base::test::ScopedFeatureList feature_list{
      ::features::kAggressiveShaderCacheLimits};
  int32_t regular_client_id = 3;
  cache_.CacheClientIdOnDisk(regular_client_id);

  auto key = SkData::MakeWithCopy(kShaderKey, strlen(kShaderKey));
  auto shader = SkData::MakeUninitialized(kCacheLimit);
  {
    GrShaderCache::ScopedCacheUse cache_use(&cache_, regular_client_id);
    EXPECT_EQ(cache_.load(*key), nullptr);
    cache_.store(*key, *shader);
  }
  EXPECT_EQ(cache_.num_cache_entries(), 1u);

  // Moderate memory pressure is ignored
  cache_.PurgeMemory(
      base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_MODERATE);
  EXPECT_EQ(cache_.num_cache_entries(), 1u);

  // But not critical, except on Android
  cache_.PurgeMemory(
      base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_CRITICAL);
#if BUILDFLAG(IS_ANDROID)
  EXPECT_EQ(cache_.num_cache_entries(), 1u);
#else
  EXPECT_EQ(cache_.num_cache_entries(), 0u);
#endif
}

TEST_F(GrShaderCacheTest, StoringSameEntry) {
  int32_t regular_client_id = 3;
  cache_.CacheClientIdOnDisk(regular_client_id);

  auto key = SkData::MakeWithCopy(kShaderKey, strlen(kShaderKey));
  auto shader = SkData::MakeUninitialized(kCacheLimit);
  {
    GrShaderCache::ScopedCacheUse cache_use(&cache_, regular_client_id);
    EXPECT_EQ(cache_.load(*key), nullptr);
    cache_.store(*key, *shader);
  }
  EXPECT_EQ(cache_.num_cache_entries(), 1u);
  EXPECT_EQ(cache_.curr_size_bytes_for_testing(), shader->size());

  auto shader2 = SkData::MakeUninitialized(kCacheLimit / 2);
  {
    GrShaderCache::ScopedCacheUse cache_use(&cache_, regular_client_id);
    EXPECT_NE(cache_.load(*key), nullptr);
    cache_.store(*key, *shader2);
  }
  EXPECT_EQ(cache_.num_cache_entries(), 1u);
  EXPECT_EQ(cache_.curr_size_bytes_for_testing(), shader2->size());
}

TEST_F(GrShaderCacheTest, PopulateFromDiskAfterStoring) {
  int32_t regular_client_id = 3;
  cache_.CacheClientIdOnDisk(regular_client_id);

  auto key = SkData::MakeWithCopy(kShaderKey, strlen(kShaderKey));
  auto shader = SkData::MakeWithCString(kShader);
  {
    GrShaderCache::ScopedCacheUse cache_use(&cache_, regular_client_id);
    EXPECT_EQ(cache_.load(*key), nullptr);
    cache_.store(*key, *shader);
  }
  EXPECT_EQ(cache_.num_cache_entries(), 1u);
  EXPECT_EQ(cache_.curr_size_bytes_for_testing(), shader->size());

  // Try storing a different shader with the same key.
  std::string key_str(static_cast<const char*>(key->data()), key->size());
  std::string shader_str(static_cast<const char*>(shader->data()),
                         shader->size() / 2);
  cache_.PopulateCache(key_str, shader_str);
  {
    GrShaderCache::ScopedCacheUse cache_use(&cache_, regular_client_id);
    auto cached_shader = cache_.load(*key);
    ASSERT_TRUE(cached_shader);
    EXPECT_TRUE(cached_shader->equals(shader.get()));
  }
  EXPECT_EQ(disk_cache_.size(), 1u);
}

// This test creates GrShaderCache::ScopedCacheUse object from 2 different
// thread which exists together. In a non thread safe GrShaderCache, this will
// hit DCHECKS in ScopedCacheUse::ScopedCacheUse() since the current_client_id
// already exists from 1st object. In a thread safe model, it will not hit
// DCHECKS.
TEST_F(GrShaderCacheTest, MultipleThreadsUsingSameCache) {
  int32_t regular_client_id = 3;
  int32_t new_client_id = 4;
  cache_.CacheClientIdOnDisk(regular_client_id);

  auto key = SkData::MakeWithCopy(kShaderKey, strlen(kShaderKey));
  auto shader = SkData::MakeWithCString(kShader);

  GrShaderCache::ScopedCacheUse cache_use1(&cache_, regular_client_id);
  EXPECT_EQ(cache_.load(*key), nullptr);
  cache_.store(*key, *shader);

  EXPECT_EQ(cache_.num_cache_entries(), 1u);
  EXPECT_EQ(cache_.curr_size_bytes_for_testing(), shader->size());

  // Different client id to use cache on a different thread.
  std::thread second_thread([&]() {
    auto key2 = SkData::MakeWithCString("key2");
    GrShaderCache::ScopedCacheUse cache_use2(&cache_, new_client_id);
    EXPECT_EQ(cache_.load(*key2), nullptr);

    // Store same shader on a different key.
    cache_.store(*key2, *shader);
  });
  second_thread.join();

  EXPECT_EQ(cache_.num_cache_entries(), 2u);
  EXPECT_EQ(cache_.curr_size_bytes_for_testing(), 2 * shader->size());
}

#if BUILDFLAG(IS_COBALT) && (BUILDFLAG(IS_ANDROID) || BUILDFLAG(IS_STARBOARD))
class GrShaderCacheDeferredWritesTest : public GrShaderCache::Client,
                                        public testing::Test {
 public:
  void StoreShader(const std::string& key, const std::string& shader) override {
    disk_cache_[key] = shader;
    ++num_disk_writes_;
  }

  void TouchShaderOnDisk(const std::string& key) override {
    cache_hits_.push_back(key);
  }

 protected:
  static constexpr int32_t kClientId = 3;

  void CreateCache(bool feature_enabled) {
    feature_list_.InitWithFeatureState(::features::kCobaltGpuShaderDiskCache,
                                       feature_enabled);
    cache_.emplace(kCacheLimit, this);
  }

  // Simulates Skia compiling a shader: a cache miss, a store, then a hit.
  void StoreAndLoad(const SkData& key, const SkData& shader) {
    GrShaderCache::ScopedCacheUse cache_use(&cache_.value(), kClientId);
    EXPECT_EQ(cache_->load(key), nullptr);
    cache_->store(key, shader);
    EXPECT_NE(cache_->load(key), nullptr);
  }

  static std::string EncodedKey(const SkData& key) {
    return base::Base64Encode(
        std::string(static_cast<const char*>(key.data()), key.size()));
  }

  base::test::ScopedFeatureList feature_list_;
  std::unordered_map<std::string, std::string> disk_cache_;
  std::vector<std::string> cache_hits_;
  size_t num_disk_writes_ = 0u;
  std::optional<GrShaderCache> cache_;
};

TEST_F(GrShaderCacheDeferredWritesTest, WritesOnlyOnFlush) {
  CreateCache(/*feature_enabled=*/true);
  auto key = SkData::MakeWithCString(kShaderKey);
  auto shader = SkData::MakeWithCString(kShader);

  StoreAndLoad(*key, *shader);
  EXPECT_EQ(num_disk_writes_, 0u);

  cache_->FlushPendingDiskWrites();
  EXPECT_EQ(num_disk_writes_, 1u);
  EXPECT_TRUE(cache_hits_.empty());
  ASSERT_EQ(disk_cache_.count(EncodedKey(*key)), 1u);
  EXPECT_EQ(
      disk_cache_[EncodedKey(*key)],
      std::string(static_cast<const char*>(shader->data()), shader->size()));

  // Entries are written only once.
  cache_->FlushPendingDiskWrites();
  EXPECT_EQ(num_disk_writes_, 1u);
}

TEST_F(GrShaderCacheDeferredWritesTest, DoesNotFlushEntriesLoadedFromDisk) {
  CreateCache(/*feature_enabled=*/true);
  auto key = SkData::MakeWithCString(kShaderKey);
  cache_->PopulateCache(EncodedKey(*key), kShader);
  {
    GrShaderCache::ScopedCacheUse cache_use(&cache_.value(), kClientId);
    EXPECT_NE(cache_->load(*key), nullptr);
  }

  cache_->FlushPendingDiskWrites();
  EXPECT_EQ(num_disk_writes_, 0u);
}

TEST_F(GrShaderCacheDeferredWritesTest,
       RecordsCacheHitsOnlyForUsedPreloadedEntries) {
  CreateCache(/*feature_enabled=*/true);
  auto key_unused = SkData::MakeWithCString("key_unused");
  auto key_used = SkData::MakeWithCString("key_used");

  cache_->PopulateCache(EncodedKey(*key_unused), kShader);
  cache_->PopulateCache(EncodedKey(*key_used), kShader);

  {
    GrShaderCache::ScopedCacheUse cache_use(&cache_.value(), kClientId);
    EXPECT_NE(cache_->load(*key_used), nullptr);
    // Repeated hits coalesce into a single touch per flush.
    EXPECT_NE(cache_->load(*key_used), nullptr);
  }

  cache_->FlushPendingDiskWrites();
  EXPECT_EQ(num_disk_writes_, 0u);
  // |key_unused| is never touched.
  EXPECT_EQ(cache_hits_, std::vector<std::string>{EncodedKey(*key_used)});

  cache_hits_.clear();
  cache_->FlushPendingDiskWrites();
  EXPECT_TRUE(cache_hits_.empty());
}

TEST_F(GrShaderCacheDeferredWritesTest, FlushesBeforeMemoryPressureEviction) {
  CreateCache(/*feature_enabled=*/true);
  auto key = SkData::MakeWithCString(kShaderKey);
  auto shader = SkData::MakeWithCString(kShader);
  StoreAndLoad(*key, *shader);
  EXPECT_EQ(num_disk_writes_, 0u);

  cache_->PurgeMemory(
      base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_CRITICAL);
  EXPECT_EQ(cache_->num_cache_entries(), 0u);
  EXPECT_EQ(num_disk_writes_, 1u);
  EXPECT_EQ(disk_cache_.count(EncodedKey(*key)), 1u);
}

// User journey: On a warm launch, Cobalt preloads shaders from disk and then
// receives an early foreground CRITICAL memory-pressure signal before Skia's
// first draw. Unread preloaded entries must survive so Skia still hits them on
// startup, while already-read and newly compiled entries are flushed and
// evicted; once the surviving entries are read, a later CRITICAL purge evicts
// them normally.
TEST_F(GrShaderCacheDeferredWritesTest,
       PreservesUnreadPreloadedEntriesOnForegroundCriticalPurge) {
  CreateCache(/*feature_enabled=*/true);
  auto key_unread_1 = SkData::MakeWithCString("unread_1");
  auto key_unread_2 = SkData::MakeWithCString("unread_2");
  auto key_read = SkData::MakeWithCString("preloaded_read");
  auto key_stored = SkData::MakeWithCString("newly_compiled");
  auto shader = SkData::MakeWithCString(kShader);

  cache_->PopulateCache(EncodedKey(*key_unread_1), kShader);
  cache_->PopulateCache(EncodedKey(*key_read), kShader);
  {
    GrShaderCache::ScopedCacheUse cache_use(&cache_.value(), kClientId);
    EXPECT_NE(cache_->load(*key_read), nullptr);
  }
  // Populate after load(*key_read) because load() promotes |key_read| to MRU,
  // keeping LRU-to-MRU order [unread_1, read, unread_2, stored] so the purge
  // loop exercises skipping an unread entry after an erase.
  cache_->PopulateCache(EncodedKey(*key_unread_2), kShader);
  {
    GrShaderCache::ScopedCacheUse cache_use(&cache_.value(), kClientId);
    cache_->store(*key_stored, *shader);
  }
  EXPECT_EQ(cache_->num_cache_entries(), 4u);

  cache_->PurgeMemory(
      base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_CRITICAL,
      /*is_backgrounded=*/false);

  // Already-read and newly compiled entries are flushed and evicted; both
  // unread preloaded entries stay in RAM.
  EXPECT_EQ(num_disk_writes_, 1u);
  EXPECT_EQ(disk_cache_.count(EncodedKey(*key_stored)), 1u);
  EXPECT_EQ(cache_hits_, std::vector<std::string>{EncodedKey(*key_read)});
  EXPECT_EQ(cache_->num_cache_entries(), 2u);
  EXPECT_EQ(cache_->curr_size_bytes_for_testing(), 2u * strlen(kShader));

  {
    GrShaderCache::ScopedCacheUse cache_use(&cache_.value(), kClientId);
    EXPECT_EQ(cache_->load(*key_read), nullptr);
    EXPECT_EQ(cache_->load(*key_stored), nullptr);

    auto loaded_1 = cache_->load(*key_unread_1);
    ASSERT_TRUE(loaded_1);
    EXPECT_EQ(std::string(static_cast<const char*>(loaded_1->data()),
                          loaded_1->size()),
              kShader);

    auto loaded_2 = cache_->load(*key_unread_2);
    ASSERT_TRUE(loaded_2);
    EXPECT_EQ(std::string(static_cast<const char*>(loaded_2->data()),
                          loaded_2->size()),
              kShader);
  }

  // Once Skia has read the preloaded entries, a subsequent foreground CRITICAL
  // purge flushes their disk-hit touches and evicts them down to 0 bytes.
  cache_hits_.clear();
  cache_->PurgeMemory(
      base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_CRITICAL,
      /*is_backgrounded=*/false);
  EXPECT_EQ(cache_->num_cache_entries(), 0u);
  EXPECT_EQ(cache_->curr_size_bytes_for_testing(), 0u);
  EXPECT_EQ(std::set<std::string>(cache_hits_.begin(), cache_hits_.end()),
            (std::set<std::string>{EncodedKey(*key_unread_1),
                                   EncodedKey(*key_unread_2)}));
}

// User journey: When Cobalt is backgrounded or concealed and receives CRITICAL
// memory pressure before all preloaded shaders were read, the cache must evict
// every entry down to 0 bytes to minimize background RAM footprint.
TEST_F(GrShaderCacheDeferredWritesTest,
       EvictsUnreadPreloadedEntriesOnBackgroundCriticalPurge) {
  CreateCache(/*feature_enabled=*/true);
  auto key_unread = SkData::MakeWithCString("unread_bg");
  cache_->PopulateCache(EncodedKey(*key_unread), kShader);
  EXPECT_EQ(cache_->num_cache_entries(), 1u);

  cache_->PurgeMemory(
      base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_CRITICAL,
      /*is_backgrounded=*/true);
  EXPECT_EQ(cache_->num_cache_entries(), 0u);
  EXPECT_EQ(cache_->curr_size_bytes_for_testing(), 0u);
}

// User journey: During foreground startup under MODERATE memory pressure, the
// cache trims LRU already-read/newly-stored entries down to the reduced limit
// while preserving unread preloaded entries for upcoming first-frame draws.
TEST_F(GrShaderCacheDeferredWritesTest,
       ModerateForegroundPurgePreservesUnreadPreloadedEntries) {
  CreateCache(/*feature_enabled=*/true);
  // kCacheLimit is 1024; MODERATE shrinks the target limit to 256 bytes.
  const std::string blob_100(100u, 'a');
  auto key_unread = SkData::MakeWithCString("unread_100");
  auto key_stored_old = SkData::MakeWithCString("stored_old_100");
  auto key_stored_new = SkData::MakeWithCString("stored_new_100");
  auto shader_100 = SkData::MakeWithCopy(blob_100.data(), blob_100.size());

  cache_->PopulateCache(EncodedKey(*key_unread), blob_100);
  {
    GrShaderCache::ScopedCacheUse cache_use(&cache_.value(), kClientId);
    cache_->store(*key_stored_old, *shader_100);
    cache_->store(*key_stored_new, *shader_100);
  }
  EXPECT_EQ(cache_->curr_size_bytes_for_testing(), 300u);

  cache_->PurgeMemory(
      base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_MODERATE,
      /*is_backgrounded=*/false);

  // Evicting only the older stored entry brings usage from 300 -> 200 <= 256,
  // skipping the unread preloaded entry at LRU and leaving the newer stored
  // entry intact while flushing both stored blobs beforehand.
  EXPECT_EQ(num_disk_writes_, 2u);
  EXPECT_EQ(cache_->num_cache_entries(), 2u);
  EXPECT_EQ(cache_->curr_size_bytes_for_testing(), 200u);
  {
    GrShaderCache::ScopedCacheUse cache_use(&cache_.value(), kClientId);
    auto loaded_unread = cache_->load(*key_unread);
    ASSERT_TRUE(loaded_unread);
    EXPECT_EQ(std::string(static_cast<const char*>(loaded_unread->data()),
                          loaded_unread->size()),
              blob_100);
    EXPECT_EQ(cache_->load(*key_stored_old), nullptr);
    auto loaded_new = cache_->load(*key_stored_new);
    ASSERT_TRUE(loaded_new);
    EXPECT_EQ(std::string(static_cast<const char*>(loaded_new->data()),
                          loaded_new->size()),
              blob_100);
  }
}

// User journey: When Cobalt is backgrounded or concealed while
// kAggressiveShaderCacheLimits is also enabled, FlushAndClear() must still
// flush pending disk writes and hit touches and clear every in-memory entry
// (including unread preloaded entries smaller than cache_limit / 4) to 0 bytes.
TEST_F(GrShaderCacheDeferredWritesTest,
       FlushAndClearEvictsAllEntriesEvenWithAggressiveLimits) {
  feature_list_.InitWithFeatures({::features::kCobaltGpuShaderDiskCache,
                                  ::features::kAggressiveShaderCacheLimits},
                                 {});
  cache_.emplace(kCacheLimit, this);

  // Use 100-byte blobs (< kCacheLimit / 4 = 256 bytes) so UpdateShaderCacheSize
  // under kAggressiveShaderCacheLimits would retain them on CRITICAL pressure.
  const std::string blob_100(100u, 'b');
  auto key_unread = SkData::MakeWithCString("unread_aggr");
  auto key_read = SkData::MakeWithCString("read_aggr");
  auto key_stored = SkData::MakeWithCString("stored_aggr");
  auto shader_100 = SkData::MakeWithCopy(blob_100.data(), blob_100.size());

  cache_->PopulateCache(EncodedKey(*key_unread), blob_100);
  cache_->PopulateCache(EncodedKey(*key_read), blob_100);
  {
    GrShaderCache::ScopedCacheUse cache_use(&cache_.value(), kClientId);
    EXPECT_NE(cache_->load(*key_read), nullptr);
    cache_->store(*key_stored, *shader_100);
  }
  EXPECT_EQ(cache_->num_cache_entries(), 3u);
  EXPECT_EQ(num_disk_writes_, 0u);

  cache_->FlushAndClear();

  EXPECT_EQ(num_disk_writes_, 1u);
  EXPECT_EQ(disk_cache_.count(EncodedKey(*key_stored)), 1u);
  EXPECT_EQ(cache_hits_, std::vector<std::string>{EncodedKey(*key_read)});
  EXPECT_EQ(cache_->num_cache_entries(), 0u);
  EXPECT_EQ(cache_->curr_size_bytes_for_testing(), 0u);
}

// User journey: When an experiment disables the startup preload entry cap
// (max_preload_entries <= 0), foreground CRITICAL memory pressure must not pin
// an unbounded preloaded shader set and instead evicts unread preloaded entries
// down to 0 bytes.
TEST_F(GrShaderCacheDeferredWritesTest,
       EvictsUnreadPreloadedEntriesWhenPreloadCapDisabled) {
  feature_list_.InitAndEnableFeatureWithParameters(
      ::features::kCobaltGpuShaderDiskCache,
      {{::features::kCobaltGpuShaderDiskCacheMaxPreloadEntries.name, "0"}});
  cache_.emplace(kCacheLimit, this);

  auto key_unread = SkData::MakeWithCString("unread_uncapped");
  cache_->PopulateCache(EncodedKey(*key_unread), kShader);
  EXPECT_EQ(cache_->num_cache_entries(), 1u);

  cache_->PurgeMemory(
      base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_CRITICAL,
      /*is_backgrounded=*/false);
  EXPECT_EQ(cache_->num_cache_entries(), 0u);
  EXPECT_EQ(cache_->curr_size_bytes_for_testing(), 0u);
}

// User journey: When kCobaltGpuShaderDiskCache is disabled (control arm),
// foreground CRITICAL memory pressure retains default Chromium eviction
// behavior for unread preloaded entries, and FlushAndClear() is a no-op.
TEST_F(GrShaderCacheDeferredWritesTest,
       EvictsUnreadPreloadedEntriesWhenFeatureDisabled) {
  CreateCache(/*feature_enabled=*/false);
  auto key_unread = SkData::MakeWithCString("unread_disabled");
  cache_->PopulateCache(EncodedKey(*key_unread), kShader);
  EXPECT_EQ(cache_->num_cache_entries(), 1u);

  cache_->FlushAndClear();
  EXPECT_EQ(cache_->num_cache_entries(), 1u);

  cache_->PurgeMemory(
      base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_CRITICAL,
      /*is_backgrounded=*/false);
  EXPECT_EQ(cache_->num_cache_entries(), 0u);
  EXPECT_EQ(cache_->curr_size_bytes_for_testing(), 0u);
}

TEST_F(GrShaderCacheDeferredWritesTest, DoesNotFlushForIncognito) {
  CreateCache(/*feature_enabled=*/true);
  auto key = SkData::MakeWithCString(kShaderKey);
  auto shader = SkData::MakeWithCString(kShader);

  base::CommandLine::ForCurrentProcess()->AppendSwitch("incognito");
  StoreAndLoad(*key, *shader);
  cache_->FlushPendingDiskWrites();
  base::CommandLine::ForCurrentProcess()->RemoveSwitch("incognito");

  EXPECT_EQ(num_disk_writes_, 0u);
}

TEST_F(GrShaderCacheDeferredWritesTest, WritesImmediatelyWhenFeatureDisabled) {
  CreateCache(/*feature_enabled=*/false);
  auto key = SkData::MakeWithCString(kShaderKey);
  auto shader = SkData::MakeWithCString(kShader);

  StoreAndLoad(*key, *shader);
  EXPECT_EQ(num_disk_writes_, 1u);
  EXPECT_EQ(disk_cache_.count(EncodedKey(*key)), 1u);

  cache_->FlushPendingDiskWrites();
  EXPECT_EQ(num_disk_writes_, 1u);
  EXPECT_TRUE(cache_hits_.empty());

  // Hits on preloaded entries aren't touched on disk either.
  auto preloaded_key = SkData::MakeWithCString("preloaded_key");
  cache_->PopulateCache(EncodedKey(*preloaded_key), kShader);
  {
    GrShaderCache::ScopedCacheUse cache_use(&cache_.value(), kClientId);
    EXPECT_NE(cache_->load(*preloaded_key), nullptr);
  }
  cache_->FlushPendingDiskWrites();
  EXPECT_TRUE(cache_hits_.empty());
}
#endif  // BUILDFLAG(IS_COBALT) &&
        // (BUILDFLAG(IS_ANDROID) || BUILDFLAG(IS_STARBOARD))

}  // namespace raster
}  // namespace gpu
