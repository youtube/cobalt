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

#include "content/browser/gpu/gpu_disk_cache_factory.h"

#include <memory>
#include <utility>
#include <vector>

#include "base/files/file_path.h"
#include "base/functional/callback_helpers.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/scoped_refptr.h"
#include "base/path_service.h"
#include "base/run_loop.h"
#include "base/test/scoped_feature_list.h"
#include "base/test/scoped_path_override.h"
#include "base/test/test_future.h"
#include "base/types/expected.h"
#include "build/build_config.h"
#include "content/public/browser/network_service_instance.h"
#include "content/public/browser/network_service_util.h"
#include "content/public/browser/storage_partition.h"
#include "content/public/common/content_client.h"
#include "content/public/test/browser_task_environment.h"
#include "content/public/test/test_browser_context.h"
#include "content/public/test/test_content_browser_client.h"
#include "content/public/test/test_content_client.h"
#include "gpu/ipc/common/gpu_disk_cache_type.h"
#include "gpu/ipc/host/gpu_disk_cache.h"
#include "net/base/net_errors.h"
#include "net/base/test_completion_callback.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "third_party/blink/public/common/storage_key/storage_key.h"

namespace content {
namespace {

#if BUILDFLAG(IS_COBALT)

TEST(GpuDiskCacheFactoryCobaltTest, GetCobaltGpuDiskCachePathUsesCacheDir) {
  base::ScopedPathOverride cache_override(base::DIR_CACHE);
  const base::FilePath cache_dir =
      base::PathService::CheckedGet(base::DIR_CACHE);

  // Subdirectories reserved by Chromium's host-side shader caches (display
  // compositor, Skia GrShaderCache, and Graphite Dawn) when placed under
  // base::DIR_CACHE. Hardcoded here rather than queried from
  // ContentBrowserClient so this test stays within content/browser/ and guards
  // against naming collisions with renderer GPU cache subdirectories (such as
  // DawnGraphiteCache vs. GraphiteDawnCache).
  const base::FilePath shader_cache_dir =
      cache_dir.Append(FILE_PATH_LITERAL("ShaderCache"));
  const base::FilePath gr_shader_cache_dir =
      cache_dir.Append(FILE_PATH_LITERAL("GrShaderCache"));
  const base::FilePath graphite_dawn_cache_dir =
      cache_dir.Append(FILE_PATH_LITERAL("GraphiteDawnCache"));

  for (const gpu::GpuDiskCacheType type : gpu::kGpuDiskCacheTypes) {
    base::FilePath gpu_cache_path = GetCobaltGpuDiskCachePath(type);
    EXPECT_EQ(gpu_cache_path,
              cache_dir.Append(gpu::GetGpuDiskCacheSubdir(type)));
    EXPECT_TRUE(cache_dir.IsParent(gpu_cache_path));

    // Renderer GPU cache paths must remain distinct from reserved host shader
    // cache paths since both share base::DIR_CACHE on Cobalt.
    EXPECT_NE(gpu_cache_path, shader_cache_dir);
    EXPECT_NE(gpu_cache_path, gr_shader_cache_dir);
    EXPECT_NE(gpu_cache_path, graphite_dawn_cache_dir);
  }
}

// Fixture for testing Cobalt's StoragePartition shader cache deletion against
// a real GpuDiskCacheFactory and in-process StoragePartition. Covers clearing
// all renderer GPU disk cache types under base::DIR_CACHE while leaving any
// cache under the StoragePartition's persistent user-data path untouched.
class GpuDiskCacheFactoryCobaltClearTest : public testing::Test {
 protected:
  GpuDiskCacheFactoryCobaltClearTest()
      : task_environment_(BrowserTaskEnvironment::IO_MAINLOOP) {
    scoped_feature_list_.InitAndDisableFeature(kNetworkServiceDedicatedThread);
    ForceInProcessNetworkService();
  }

  void SetUp() override {
    old_content_client_ = GetContentClientForTesting();
    SetContentClient(&test_content_client_);
    old_browser_client_ = SetBrowserClientForTesting(&test_browser_client_);
    clients_installed_ = true;

    if (!GetGpuDiskCacheFactorySingleton()) {
      InitGpuDiskCacheFactorySingleton();
    }
    factory_ = GetGpuDiskCacheFactorySingleton();
    ASSERT_NE(factory_, nullptr);

    browser_context_ = std::make_unique<TestBrowserContext>();
  }

  void TearDown() override {
    if (factory_) {
      for (auto& cache : dir_cache_caches_) {
        if (cache) {
          factory_->ReleaseCacheHandle(cache.get());
        }
      }
      if (user_data_cache_) {
        factory_->ReleaseCacheHandle(user_data_cache_.get());
      }
    }
    dir_cache_caches_.clear();
    user_data_cache_.reset();
    browser_context_.reset();
    task_environment_.RunUntilIdle();

    if (clients_installed_) {
      SetBrowserClientForTesting(old_browser_client_);
      SetContentClient(old_content_client_);
    }
  }

  int32_t GetCacheSize(gpu::GpuDiskCache* cache) {
    base::test::TestFuture<int32_t> future;
    base::expected<int32_t, net::Error> result =
        cache->Size(future.GetCallback());
    if (result.has_value()) {
      return result.value();
    }
    CHECK_EQ(result.error(), net::ERR_IO_PENDING);
    return future.Get();
  }

  // Declared before `task_environment_` so the temporary cache directory
  // outlives any asynchronous cache backend cleanup tasks on the ThreadPool.
  base::ScopedPathOverride cache_override_{base::DIR_CACHE};
  base::test::ScopedFeatureList scoped_feature_list_;
  BrowserTaskEnvironment task_environment_;

  TestContentClient test_content_client_;
  TestContentBrowserClient test_browser_client_;
  raw_ptr<ContentClient> old_content_client_ = nullptr;
  raw_ptr<ContentBrowserClient> old_browser_client_ = nullptr;
  bool clients_installed_ = false;
  raw_ptr<gpu::GpuDiskCacheFactory> factory_ = nullptr;
  std::unique_ptr<TestBrowserContext> browser_context_;
  std::vector<scoped_refptr<gpu::GpuDiskCache>> dir_cache_caches_;
  scoped_refptr<gpu::GpuDiskCache> user_data_cache_;
};

TEST_F(GpuDiskCacheFactoryCobaltClearTest,
       StoragePartitionShaderCacheClearsCacheDirectory) {
  StoragePartition* partition = browser_context_->GetDefaultStoragePartition();
  const base::FilePath cache_dir =
      base::PathService::CheckedGet(base::DIR_CACHE);
  ASSERT_NE(partition->GetPath(), cache_dir);

  // Populate GPU disk caches under base::DIR_CACHE (where Cobalt registers
  // renderer GPU disk caches via GetCobaltGpuDiskCachePath) and under the
  // StoragePartition path (where non-Cobalt builds would place them).
  for (const gpu::GpuDiskCacheType type : gpu::kGpuDiskCacheTypes) {
    auto handle =
        factory_->GetCacheHandle(type, GetCobaltGpuDiskCachePath(type));
    scoped_refptr<gpu::GpuDiskCache> cache =
        factory_->Create(handle, base::DoNothing());
    ASSERT_NE(cache, nullptr);

    net::TestCompletionCallback available_cb;
    int rv = cache->SetAvailableCallback(available_cb.callback());
    ASSERT_EQ(net::OK, available_cb.GetResult(rv));

    cache->Cache("shader_key", "shader_blob");
    net::TestCompletionCallback complete_cb;
    rv = cache->SetCacheCompleteCallback(complete_cb.callback());
    ASSERT_EQ(net::OK, complete_cb.GetResult(rv));
    EXPECT_EQ(1, GetCacheSize(cache.get()));
    dir_cache_caches_.push_back(std::move(cache));
  }

  auto user_data_handle = factory_->GetCacheHandle(
      gpu::GpuDiskCacheType::kGlShaders,
      partition->GetPath().Append(
          gpu::GetGpuDiskCacheSubdir(gpu::GpuDiskCacheType::kGlShaders)));
  user_data_cache_ = factory_->Create(user_data_handle, base::DoNothing());
  ASSERT_NE(user_data_cache_, nullptr);
  {
    net::TestCompletionCallback available_cb;
    int rv = user_data_cache_->SetAvailableCallback(available_cb.callback());
    ASSERT_EQ(net::OK, available_cb.GetResult(rv));
    user_data_cache_->Cache("shader_key", "shader_blob");
    net::TestCompletionCallback complete_cb;
    rv = user_data_cache_->SetCacheCompleteCallback(complete_cb.callback());
    ASSERT_EQ(net::OK, complete_cb.GetResult(rv));
    EXPECT_EQ(1, GetCacheSize(user_data_cache_.get()));
  }

  base::RunLoop run_loop;
  partition->ClearData(StoragePartition::REMOVE_DATA_MASK_SHADER_CACHE,
                       blink::StorageKey(), base::Time(), base::Time::Max(),
                       run_loop.QuitClosure());
  run_loop.Run();

  // All renderer GPU disk caches under base::DIR_CACHE should be cleared by
  // REMOVE_DATA_MASK_SHADER_CACHE because Cobalt resolves them via
  // GetCobaltGpuDiskCachePath().
  for (const auto& cache : dir_cache_caches_) {
    EXPECT_EQ(0, GetCacheSize(cache.get()));
  }
  // The sentinel cache under the StoragePartition path should remain intact,
  // confirming ClearData() targeted base::DIR_CACHE rather than the upstream
  // user-data path.
  EXPECT_EQ(1, GetCacheSize(user_data_cache_.get()));
}

#endif  // BUILDFLAG(IS_COBALT)

}  // namespace
}  // namespace content
