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

#include "cobalt/browser/cobalt_content_browser_client.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "base/base_paths.h"
#include "base/containers/span.h"
#include "base/features.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "base/metrics/field_trial_param_associator.h"
#include "base/metrics/persistent_histogram_allocator.h"
#include "base/numerics/safe_conversions.h"
#include "base/path_service.h"
#include "base/run_loop.h"
#include "base/synchronization/waitable_event.h"
#include "base/test/bind.h"
#include "base/test/metrics/histogram_tester.h"
#include "base/test/scoped_command_line.h"
#include "base/test/scoped_feature_list.h"
#include "base/test/scoped_path_override.h"
#include "base/test/task_environment.h"
#include "base/test/test_future.h"
#include "base/threading/thread_restrictions.h"
#include "base/values.h"
#include "build/build_config.h"
#include "cobalt/browser/client_hint_headers/cobalt_header_value_provider.h"
#include "cobalt/browser/cobalt_browser_interface_binders.h"
#include "cobalt/browser/cobalt_browser_main_parts.h"
#include "cobalt/browser/constants/cobalt_experiment_names.h"
#include "cobalt/browser/experiments/experiment_config_manager.h"
#include "cobalt/browser/features.h"
#include "cobalt/browser/global_features.h"
#include "cobalt/browser/h5vcc_platform_service/h5vcc_platform_service_manager_impl.h"
#include "cobalt/browser/h5vcc_platform_service/platform_service_impl.h"
#include "cobalt/browser/h5vcc_platform_service/public/mojom/h5vcc_platform_service.mojom.h"
#include "cobalt/browser/metrics/cobalt_stability_metrics_helper.h"
#include "cobalt/browser/switches.h"
#include "cobalt/shell/browser/shell_test_support.h"
#include "cobalt/shell/common/shell_paths.h"
#include "components/prefs/pref_service.h"
#include "components/services/storage/public/cpp/constants.h"
#include "components/variations/service/buildflags.h"
#include "components/variations/variations_switches.h"
#include "content/public/browser/browser_task_traits.h"
#include "content/public/browser/browser_thread.h"
#include "content/public/browser/overlay_window.h"
#include "content/public/browser/site_instance.h"
#include "content/test/test_web_contents.h"
#include "gpu/config/gpu_finch_features.h"
#include "gpu/config/gpu_switches.h"
#include "mojo/public/cpp/bindings/binder_map.h"
#include "mojo/public/cpp/bindings/generic_pending_receiver.h"
#include "mojo/public/cpp/bindings/receiver.h"
#include "mojo/public/cpp/bindings/remote.h"
#include "net/ssl/ssl_cipher_suite_names.h"
#include "services/network/public/mojom/network_context.mojom.h"
#include "services/network/public/mojom/ssl_config.mojom.h"
#include "sql/database.h"
#include "starboard/configuration_constants.h"
#include "starboard/extension/platform_service.h"
#include "storage/browser/quota/quota_device_info_helper.h"
#include "storage/browser/quota/quota_settings.h"
#include "testing/gmock/include/gmock/gmock.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "third_party/abseil-cpp/absl/types/optional.h"
#include "third_party/blink/public/common/web_preferences/web_preferences.h"
#include "third_party/blink/public/mojom/v8_cache_options.mojom.h"

#if !BUILDFLAG(COBALT_IS_RELEASE_BUILD)
#include "base/functional/callback_helpers.h"
#include "cobalt/browser/proxy_server_support.h"
#include "content/public/browser/render_process_host.h"
#include "gin/public/isolate_holder.h"
#include "gin/test/v8_test.h"
#include "mojo/public/cpp/bindings/pending_remote.h"
#include "net/base/net_errors.h"
#include "net/base/network_anonymization_key.h"
#include "net/proxy_resolution/proxy_config.h"
#include "net/proxy_resolution/proxy_info.h"
#include "services/proxy_resolver/public/mojom/proxy_resolver.mojom.h"
#include "url/gurl.h"
#endif  // !BUILDFLAG(COBALT_IS_RELEASE_BUILD)

namespace cobalt {
namespace {

class CobaltContentBrowserClientTest : public testing::Test {
 protected:
  base::test::TaskEnvironment task_environment_{
      base::test::TaskEnvironment::MainThreadType::DEFAULT,
      base::test::TaskEnvironment::ThreadPoolExecutionMode::QUEUED};
};

TEST_F(CobaltContentBrowserClientTest, ParseAndApplyH5vccSettingsForTesting) {
  auto* instance = GlobalFeatures::GetInstance();
  ASSERT_NE(instance, nullptr);

  ParseAndApplyH5vccSettingsForTesting("Foo=1234;Bar=Baz", instance);

  const auto settings = instance->GetSettings();
  auto it1 = settings.find("Foo");
  ASSERT_NE(it1, settings.end());
  EXPECT_EQ(std::get<int64_t>(it1->second), 1234);

  auto it2 = settings.find("Bar");
  ASSERT_NE(it2, settings.end());
  EXPECT_EQ(std::get<std::string>(it2->second), "Baz");
}

TEST_F(CobaltContentBrowserClientTest,
       CreateWindowForVideoPictureInPicturePlatformBehavior) {
  CobaltContentBrowserClient client(/*startup_timestamp=*/absl::nullopt,
                                    /*deep_link=*/"",
                                    /*is_visible=*/true);
  std::unique_ptr<content::VideoOverlayWindow> window =
      client.CreateWindowForVideoPictureInPicture(/*controller=*/nullptr);
// TODO: b/532158001 - Support PiP on Linux.
#if BUILDFLAG(IS_ANDROID)
  EXPECT_NE(window, nullptr);
#else
  EXPECT_EQ(window, nullptr);
#endif
}

#if BUILDFLAG(IS_ANDROID)
TEST_F(CobaltContentBrowserClientTest, GrShaderDiskCacheDirectory) {
  // The one-argument override creates a temp dir and registers its canonical
  // path, so the expectation below must be read back from PathService (a
  // ScopedTempDir path would differ on Android: /data/user/0 vs /data/data).
  base::ScopedPathOverride cache_override(base::DIR_CACHE);
  const base::FilePath cache_dir =
      base::PathService::CheckedGet(base::DIR_CACHE);
  CobaltContentBrowserClient client(/*startup_timestamp=*/absl::nullopt,
                                    /*deep_link=*/"",
                                    /*is_visible=*/true);

  // Feature off (the default): no directory, so no GPU disk cache can be
  // created even without --disable-gpu-shader-disk-cache.
  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndDisableFeature(::features::kCobaltGpuShaderDiskCache);
    EXPECT_TRUE(client.GetGrShaderDiskCacheDirectory().empty());
  }

  // Feature on: under base::DIR_CACHE, never under the user data directory.
  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndEnableFeature(::features::kCobaltGpuShaderDiskCache);
    EXPECT_EQ(client.GetGrShaderDiskCacheDirectory(),
              cache_dir.Append(FILE_PATH_LITERAL("GrShaderCache")));
  }
}
#endif  // BUILDFLAG(IS_ANDROID)

#if BUILDFLAG(IS_STARBOARD)
TEST_F(CobaltContentBrowserClientTest,
       GrShaderDiskCacheDirectoryIsAlwaysDirCache) {
  base::ScopedPathOverride user_data_override(content::SHELL_DIR_USER_DATA);
  base::ScopedPathOverride cache_override(base::DIR_CACHE);
  const base::FilePath user_data_dir =
      base::PathService::CheckedGet(content::SHELL_DIR_USER_DATA);
  const base::FilePath cache_dir =
      base::PathService::CheckedGet(base::DIR_CACHE);
  CobaltContentBrowserClient client(/*startup_timestamp=*/absl::nullopt,
                                    /*deep_link=*/"",
                                    /*is_visible=*/true);

  // DIR_CACHE regardless of kCobaltStorageCleanup; never under user data.
  for (const bool storage_cleanup_enabled : {false, true}) {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitWithFeatureState(base::features::kCobaltStorageCleanup,
                                      storage_cleanup_enabled);
    const base::FilePath dir = client.GetGrShaderDiskCacheDirectory();
    EXPECT_EQ(dir, cache_dir.Append(FILE_PATH_LITERAL("GrShaderCache")))
        << "kCobaltStorageCleanup=" << storage_cleanup_enabled;
    EXPECT_FALSE(user_data_dir.IsParent(dir));
  }
}
#endif  // BUILDFLAG(IS_STARBOARD)

#if !BUILDFLAG(IS_ANDROID)
TEST_F(CobaltContentBrowserClientTest, ResolveCacheQuotas) {
  using Outcome = CobaltContentBrowserClient::CacheQuotaAllocationOutcome;
  constexpr uint32_t kBudget24MiB = 24u * 1024 * 1024;
  constexpr uint32_t kBudget32MiB = 32u * 1024 * 1024;
#if BUILDFLAG(IS_STARBOARD)
  constexpr uint32_t kDefaultGpuBytes = 2u * 1024 * 1024;
  constexpr uint32_t kDefaultHttpOn24MiB = 9u * 1024 * 1024;
  constexpr Outcome kDefaultOutcomeOn24MiB = Outcome::kExactMatch;
#else
  constexpr uint32_t kDefaultGpuBytes = 0u;
  constexpr uint32_t kDefaultHttpOn24MiB = 11u * 1024 * 1024;
  constexpr Outcome kDefaultOutcomeOn24MiB = Outcome::kUnderBudgetAddedToHttp;
#endif

  // 1. Default 24 MiB budget: 9 MiB HTTP + 5 MiB JS + 1 MiB Wasm + 6 MiB
  // CacheStorage + 2 MiB GPU + 1 MiB headroom = 24 MiB on Starboard.
  {
    base::CommandLine command_line(base::CommandLine::NO_PROGRAM);
    const auto quotas = CobaltContentBrowserClient::ResolveCacheQuotas(
        kBudget24MiB, /*is_visible=*/false, command_line);
    EXPECT_EQ(quotas.http_cache_bytes, kDefaultHttpOn24MiB);
    EXPECT_EQ(quotas.js_code_cache_bytes, 5u * 1024 * 1024);
    EXPECT_EQ(quotas.gpu_shader_cache_bytes, kDefaultGpuBytes);
    EXPECT_EQ(quotas.outcome, kDefaultOutcomeOn24MiB);
  }

  // 2. Unsupported budget (< 24 MiB, including 0): treated as 24 MiB.
  for (uint32_t small_budget : {0u, 16u * 1024 * 1024}) {
    base::CommandLine command_line(base::CommandLine::NO_PROGRAM);
    const auto quotas = CobaltContentBrowserClient::ResolveCacheQuotas(
        small_budget, /*is_visible=*/false, command_line);
    EXPECT_EQ(quotas.platform_budget_bytes, small_budget);
    EXPECT_EQ(quotas.http_cache_bytes, kDefaultHttpOn24MiB);
    EXPECT_EQ(quotas.js_code_cache_bytes, 5u * 1024 * 1024);
    EXPECT_EQ(quotas.gpu_shader_cache_bytes, kDefaultGpuBytes);
    EXPECT_EQ(quotas.outcome, Outcome::kUnsupportedPlatformBudget);
  }

  // 3. Budget > 24 MiB (32 MiB): excess goes to HTTP cache.
  {
    base::CommandLine command_line(base::CommandLine::NO_PROGRAM);
    const auto quotas = CobaltContentBrowserClient::ResolveCacheQuotas(
        kBudget32MiB, /*is_visible=*/false, command_line);
    EXPECT_EQ(quotas.http_cache_bytes,
              kDefaultHttpOn24MiB + (kBudget32MiB - kBudget24MiB));
    EXPECT_EQ(quotas.excess_bytes, kBudget32MiB - kBudget24MiB +
                                       (2u * 1024 * 1024 - kDefaultGpuBytes));
    EXPECT_EQ(quotas.outcome, Outcome::kUnderBudgetAddedToHttp);
  }

#if BUILDFLAG(IS_STARBOARD)
  // 4. --disable-preload-gpu-shader-disk-cache omits GPU (2 MiB -> HTTP).
  {
    base::CommandLine command_line(base::CommandLine::NO_PROGRAM);
    command_line.AppendSwitch(::switches::kDisablePreloadGpuShaderDiskCache);
    const auto quotas = CobaltContentBrowserClient::ResolveCacheQuotas(
        kBudget24MiB, /*is_visible=*/false, command_line);
    EXPECT_EQ(quotas.gpu_shader_cache_bytes, 0u);
    EXPECT_EQ(quotas.http_cache_bytes, 11u * 1024 * 1024);
    EXPECT_EQ(quotas.excess_bytes, 2u * 1024 * 1024);
    EXPECT_EQ(quotas.outcome, Outcome::kUnderBudgetAddedToHttp);
  }

  // 5. Explicit --gpu-disk-cache-size-kb on preload is validated: 1024 KB fits
  // (excess 1 MiB -> HTTP), 8192 KB overflows (resets all to defaults).
  {
    base::CommandLine command_line(base::CommandLine::NO_PROGRAM);
    command_line.AppendSwitchASCII(::switches::kGpuDiskCacheSizeKB, "1024");
    const auto quotas = CobaltContentBrowserClient::ResolveCacheQuotas(
        kBudget24MiB, /*is_visible=*/false, command_line);
    EXPECT_EQ(quotas.gpu_shader_cache_bytes, 1024u * 1024);
    EXPECT_EQ(quotas.http_cache_bytes, 10u * 1024 * 1024);
    EXPECT_EQ(quotas.excess_bytes, 1024u * 1024);
    EXPECT_EQ(quotas.outcome, Outcome::kUnderBudgetAddedToHttp);
  }
  {
    base::CommandLine command_line(base::CommandLine::NO_PROGRAM);
    command_line.AppendSwitchASCII(::switches::kGpuDiskCacheSizeKB, "8192");
    command_line.AppendSwitchASCII(switches::kMaxHttpCacheSize, "4194304");
    const auto quotas = CobaltContentBrowserClient::ResolveCacheQuotas(
        kBudget24MiB, /*is_visible=*/false, command_line);
    EXPECT_EQ(quotas.gpu_shader_cache_bytes, 2u * 1024 * 1024);
    EXPECT_EQ(quotas.http_cache_bytes, 9u * 1024 * 1024);
    EXPECT_EQ(quotas.js_code_cache_bytes, 5u * 1024 * 1024);
    EXPECT_EQ(quotas.outcome, Outcome::kOverBudgetResetToDefaults);
  }

  // 6. Visible launches ignore --gpu-disk-cache-size-kb and count 2 MiB
  // unless --disable-preload-gpu-shader-disk-cache is set (in which case 0 B
  // is reserved and the 2 MiB goes to HTTP cache).
  {
    base::CommandLine command_line(base::CommandLine::NO_PROGRAM);
    command_line.AppendSwitchASCII(::switches::kGpuDiskCacheSizeKB, "8192");
    const auto quotas = CobaltContentBrowserClient::ResolveCacheQuotas(
        kBudget24MiB, /*is_visible=*/true, command_line);
    EXPECT_EQ(quotas.gpu_shader_cache_bytes, 2u * 1024 * 1024);
    EXPECT_EQ(quotas.http_cache_bytes, 9u * 1024 * 1024);
    EXPECT_EQ(quotas.outcome, Outcome::kExactMatch);
  }
  {
    base::CommandLine command_line(base::CommandLine::NO_PROGRAM);
    command_line.AppendSwitch(::switches::kDisablePreloadGpuShaderDiskCache);
    const auto quotas = CobaltContentBrowserClient::ResolveCacheQuotas(
        kBudget24MiB, /*is_visible=*/true, command_line);
    EXPECT_EQ(quotas.gpu_shader_cache_bytes, 0u);
    EXPECT_EQ(quotas.http_cache_bytes, 11u * 1024 * 1024);
    EXPECT_EQ(quotas.excess_bytes, 2u * 1024 * 1024);
    EXPECT_EQ(quotas.outcome, Outcome::kUnderBudgetAddedToHttp);
  }
#endif  // BUILDFLAG(IS_STARBOARD)

  // 7. Invalid / zero CLI switches log warning and fall back to
  // configured/default.
  {
    base::CommandLine command_line(base::CommandLine::NO_PROGRAM);
    command_line.AppendSwitchASCII(switches::kMaxHttpCacheSize, "0");
    command_line.AppendSwitchASCII(::switches::kGpuDiskCacheSizeKB, "bad");
    const auto quotas = CobaltContentBrowserClient::ResolveCacheQuotas(
        kBudget24MiB, /*is_visible=*/false, command_line);
    EXPECT_EQ(quotas.http_cache_bytes, kDefaultHttpOn24MiB);
    EXPECT_EQ(quotas.gpu_shader_cache_bytes, kDefaultGpuBytes);
    EXPECT_EQ(quotas.outcome, kDefaultOutcomeOn24MiB);
  }

  // 8. Over-budget on > 24 MiB (32 MiB) resets configurable quotas to defaults
  // and still adds the remaining excess to HTTP cache.
  {
    base::CommandLine command_line(base::CommandLine::NO_PROGRAM);
    command_line.AppendSwitchASCII(switches::kMaxHttpCacheSize, "33554432");
    const auto quotas = CobaltContentBrowserClient::ResolveCacheQuotas(
        kBudget32MiB, /*is_visible=*/false, command_line);
    EXPECT_EQ(quotas.http_cache_bytes,
              kDefaultHttpOn24MiB + (kBudget32MiB - kBudget24MiB));
    EXPECT_EQ(quotas.js_code_cache_bytes, 5u * 1024 * 1024);
    EXPECT_EQ(quotas.gpu_shader_cache_bytes, kDefaultGpuBytes);
    EXPECT_EQ(quotas.excess_bytes, kBudget32MiB - kBudget24MiB +
                                       (2u * 1024 * 1024 - kDefaultGpuBytes));
    EXPECT_EQ(quotas.outcome, Outcome::kOverBudgetResetToDefaults);
  }
}

#if BUILDFLAG(IS_STARBOARD)
// Verifies the Starboard DIR_CACHE quota reconciliation journey when
// kCobaltGpuShaderDiskCache is enabled on both visible and preload launches:
// custom feature sizes and CLI overrides are honored within the 24 MiB budget,
// over-budget configurations reset to defaults, and 2 MiB stays reserved even
// when preload-only shader caching is disabled.
TEST_F(CobaltContentBrowserClientTest,
       ResolveCacheQuotasWithGpuShaderDiskCacheFeature) {
  using Outcome = CobaltContentBrowserClient::CacheQuotaAllocationOutcome;
  constexpr uint32_t kBudget24MiB = 24u * 1024 * 1024;

  // 1. Custom size_kb parameter (1024 KB) fits in 24 MiB (1 MiB excess ->
  // HTTP).
  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndEnableFeatureWithParameters(
        ::features::kCobaltGpuShaderDiskCache,
        {{::features::kCobaltGpuShaderDiskCacheSizeKb.name, "1024"}});
    base::CommandLine command_line(base::CommandLine::NO_PROGRAM);
    const auto quotas = CobaltContentBrowserClient::ResolveCacheQuotas(
        kBudget24MiB, /*is_visible=*/true, command_line);
    EXPECT_EQ(quotas.gpu_shader_cache_bytes, 1024u * 1024);
    EXPECT_EQ(quotas.http_cache_bytes, 10u * 1024 * 1024);
    EXPECT_EQ(quotas.excess_bytes, 1024u * 1024);
    EXPECT_EQ(quotas.outcome, Outcome::kUnderBudgetAddedToHttp);
  }

  // 2. Over-budget size_kb parameter (8192 KB) resets configurable quotas to
  // defaults.
  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndEnableFeatureWithParameters(
        ::features::kCobaltGpuShaderDiskCache,
        {{::features::kCobaltGpuShaderDiskCacheSizeKb.name, "8192"}});
    base::CommandLine command_line(base::CommandLine::NO_PROGRAM);
    const auto quotas = CobaltContentBrowserClient::ResolveCacheQuotas(
        kBudget24MiB, /*is_visible=*/true, command_line);
    EXPECT_EQ(quotas.gpu_shader_cache_bytes, 2u * 1024 * 1024);
    EXPECT_EQ(quotas.http_cache_bytes, 9u * 1024 * 1024);
    EXPECT_EQ(quotas.outcome, Outcome::kOverBudgetResetToDefaults);
  }

  // 3. Explicit --gpu-disk-cache-size-kb on a visible launch is validated when
  // the feature is enabled.
  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndEnableFeature(::features::kCobaltGpuShaderDiskCache);
    base::CommandLine command_line(base::CommandLine::NO_PROGRAM);
    command_line.AppendSwitchASCII(::switches::kGpuDiskCacheSizeKB, "1024");
    const auto quotas = CobaltContentBrowserClient::ResolveCacheQuotas(
        kBudget24MiB, /*is_visible=*/true, command_line);
    EXPECT_EQ(quotas.gpu_shader_cache_bytes, 1024u * 1024);
    EXPECT_EQ(quotas.http_cache_bytes, 10u * 1024 * 1024);
    EXPECT_EQ(quotas.outcome, Outcome::kUnderBudgetAddedToHttp);
  }
  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndEnableFeature(::features::kCobaltGpuShaderDiskCache);
    base::CommandLine command_line(base::CommandLine::NO_PROGRAM);
    command_line.AppendSwitchASCII(::switches::kGpuDiskCacheSizeKB, "8192");
    const auto quotas = CobaltContentBrowserClient::ResolveCacheQuotas(
        kBudget24MiB, /*is_visible=*/true, command_line);
    EXPECT_EQ(quotas.gpu_shader_cache_bytes, 2u * 1024 * 1024);
    EXPECT_EQ(quotas.http_cache_bytes, 9u * 1024 * 1024);
    EXPECT_EQ(quotas.outcome, Outcome::kOverBudgetResetToDefaults);
  }

  // 4. --disable-preload-gpu-shader-disk-cache does not drop the 2 MiB GPU
  // reservation while kCobaltGpuShaderDiskCache is enabled.
  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndEnableFeature(::features::kCobaltGpuShaderDiskCache);
    base::CommandLine command_line(base::CommandLine::NO_PROGRAM);
    command_line.AppendSwitch(::switches::kDisablePreloadGpuShaderDiskCache);
    const auto quotas = CobaltContentBrowserClient::ResolveCacheQuotas(
        kBudget24MiB, /*is_visible=*/true, command_line);
    EXPECT_EQ(quotas.gpu_shader_cache_bytes, 2u * 1024 * 1024);
    EXPECT_EQ(quotas.http_cache_bytes, 9u * 1024 * 1024);
    EXPECT_EQ(quotas.outcome, Outcome::kExactMatch);
  }

  // 5. Non-positive size_kb parameter retains the 2 MiB default.
  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndEnableFeatureWithParameters(
        ::features::kCobaltGpuShaderDiskCache,
        {{::features::kCobaltGpuShaderDiskCacheSizeKb.name, "0"}});
    base::CommandLine command_line(base::CommandLine::NO_PROGRAM);
    const auto quotas = CobaltContentBrowserClient::ResolveCacheQuotas(
        kBudget24MiB, /*is_visible=*/true, command_line);
    EXPECT_EQ(quotas.gpu_shader_cache_bytes, 2u * 1024 * 1024);
    EXPECT_EQ(quotas.http_cache_bytes, 9u * 1024 * 1024);
    EXPECT_EQ(quotas.outcome, Outcome::kExactMatch);
  }

  // 6. Invalid --gpu-disk-cache-size-kb preserves a valid custom feature size.
  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndEnableFeatureWithParameters(
        ::features::kCobaltGpuShaderDiskCache,
        {{::features::kCobaltGpuShaderDiskCacheSizeKb.name, "1024"}});
    base::CommandLine command_line(base::CommandLine::NO_PROGRAM);
    command_line.AppendSwitchASCII(::switches::kGpuDiskCacheSizeKB, "invalid");
    const auto quotas = CobaltContentBrowserClient::ResolveCacheQuotas(
        kBudget24MiB, /*is_visible=*/true, command_line);
    EXPECT_EQ(quotas.gpu_shader_cache_bytes, 1024u * 1024);
    EXPECT_EQ(quotas.http_cache_bytes, 10u * 1024 * 1024);
    EXPECT_EQ(quotas.outcome, Outcome::kUnderBudgetAddedToHttp);
  }

  // 7. Preload launches (is_visible=false) with the feature enabled reserve
  // 2 MiB by default and honor custom size_kb / CLI overrides.
  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndEnableFeature(::features::kCobaltGpuShaderDiskCache);
    base::CommandLine command_line(base::CommandLine::NO_PROGRAM);
    const auto quotas = CobaltContentBrowserClient::ResolveCacheQuotas(
        kBudget24MiB, /*is_visible=*/false, command_line);
    EXPECT_EQ(quotas.gpu_shader_cache_bytes, 2u * 1024 * 1024);
    EXPECT_EQ(quotas.http_cache_bytes, 9u * 1024 * 1024);
    EXPECT_EQ(quotas.outcome, Outcome::kExactMatch);
  }
  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndEnableFeatureWithParameters(
        ::features::kCobaltGpuShaderDiskCache,
        {{::features::kCobaltGpuShaderDiskCacheSizeKb.name, "1024"}});
    base::CommandLine command_line(base::CommandLine::NO_PROGRAM);
    const auto quotas = CobaltContentBrowserClient::ResolveCacheQuotas(
        kBudget24MiB, /*is_visible=*/false, command_line);
    EXPECT_EQ(quotas.gpu_shader_cache_bytes, 1024u * 1024);
    EXPECT_EQ(quotas.http_cache_bytes, 10u * 1024 * 1024);
    EXPECT_EQ(quotas.outcome, Outcome::kUnderBudgetAddedToHttp);

    command_line.AppendSwitchASCII(::switches::kGpuDiskCacheSizeKB, "512");
    const auto cli_quotas = CobaltContentBrowserClient::ResolveCacheQuotas(
        kBudget24MiB, /*is_visible=*/false, command_line);
    EXPECT_EQ(cli_quotas.gpu_shader_cache_bytes, 512u * 1024);
    EXPECT_EQ(cli_quotas.http_cache_bytes, 10u * 1024 * 1024 + 512u * 1024);
    EXPECT_EQ(cli_quotas.outcome, Outcome::kUnderBudgetAddedToHttp);
  }

  // 8. Preload launches (is_visible=false) with --disable-preload-gpu-shader-
  // disk-cache still reserve 2 MiB and honor custom size_kb / CLI overrides
  // while kCobaltGpuShaderDiskCache is enabled.
  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndEnableFeature(::features::kCobaltGpuShaderDiskCache);
    base::CommandLine command_line(base::CommandLine::NO_PROGRAM);
    command_line.AppendSwitch(::switches::kDisablePreloadGpuShaderDiskCache);
    const auto quotas = CobaltContentBrowserClient::ResolveCacheQuotas(
        kBudget24MiB, /*is_visible=*/false, command_line);
    EXPECT_EQ(quotas.gpu_shader_cache_bytes, 2u * 1024 * 1024);
    EXPECT_EQ(quotas.http_cache_bytes, 9u * 1024 * 1024);
    EXPECT_EQ(quotas.outcome, Outcome::kExactMatch);
  }
  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndEnableFeatureWithParameters(
        ::features::kCobaltGpuShaderDiskCache,
        {{::features::kCobaltGpuShaderDiskCacheSizeKb.name, "1024"}});
    base::CommandLine command_line(base::CommandLine::NO_PROGRAM);
    command_line.AppendSwitch(::switches::kDisablePreloadGpuShaderDiskCache);
    const auto quotas = CobaltContentBrowserClient::ResolveCacheQuotas(
        kBudget24MiB, /*is_visible=*/false, command_line);
    EXPECT_EQ(quotas.gpu_shader_cache_bytes, 1024u * 1024);
    EXPECT_EQ(quotas.http_cache_bytes, 10u * 1024 * 1024);
    EXPECT_EQ(quotas.outcome, Outcome::kUnderBudgetAddedToHttp);

    command_line.AppendSwitchASCII(::switches::kGpuDiskCacheSizeKB, "512");
    const auto cli_quotas = CobaltContentBrowserClient::ResolveCacheQuotas(
        kBudget24MiB, /*is_visible=*/false, command_line);
    EXPECT_EQ(cli_quotas.gpu_shader_cache_bytes, 512u * 1024);
    EXPECT_EQ(cli_quotas.http_cache_bytes, 10u * 1024 * 1024 + 512u * 1024);
    EXPECT_EQ(cli_quotas.outcome, Outcome::kUnderBudgetAddedToHttp);
  }
}
#endif  // BUILDFLAG(IS_STARBOARD)
#endif  // !BUILDFLAG(IS_ANDROID)

TEST_F(CobaltContentBrowserClientTest, GetGeneratedCodeCacheSettings) {
  base::ScopedPathOverride cache_override(base::DIR_CACHE);
  const base::FilePath cache_dir =
      base::PathService::CheckedGet(base::DIR_CACHE);
  CobaltContentBrowserClient client(/*startup_timestamp=*/absl::nullopt,
                                    /*deep_link=*/"",
                                    /*is_visible=*/true);

  // 1. Feature disabled (default): 5242880 bytes (5 MiB).
  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndDisableFeature(features::kCobaltCodeCacheOptimization);
    content::GeneratedCodeCacheSettings settings =
        client.GetGeneratedCodeCacheSettings(/*context=*/nullptr);
    EXPECT_TRUE(settings.enabled());
    EXPECT_EQ(settings.size_in_bytes(), 5242880u);
    EXPECT_EQ(settings.path(), cache_dir);
  }

#if BUILDFLAG(IS_ANDROID)
  // 2. Feature enabled (default parameter): 10485760 bytes (10 MiB).
  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndEnableFeature(features::kCobaltCodeCacheOptimization);
    content::GeneratedCodeCacheSettings settings =
        client.GetGeneratedCodeCacheSettings(/*context=*/nullptr);
    EXPECT_TRUE(settings.enabled());
    EXPECT_EQ(settings.size_in_bytes(), 10485760u);
    EXPECT_EQ(settings.path(), cache_dir);
  }

  // 3. Custom byte parameter & [1048576, 1073741824] clamping.
  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndEnableFeatureWithParameters(
        features::kCobaltCodeCacheOptimization,
        {{features::kCobaltGeneratedCodeCacheSizeBytes.name, "8388608"}});
    content::GeneratedCodeCacheSettings settings =
        client.GetGeneratedCodeCacheSettings(/*context=*/nullptr);
    EXPECT_EQ(settings.size_in_bytes(), 8388608u);
  }
  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndEnableFeatureWithParameters(
        features::kCobaltCodeCacheOptimization,
        {{features::kCobaltGeneratedCodeCacheSizeBytes.name, "0"}});
    content::GeneratedCodeCacheSettings settings =
        client.GetGeneratedCodeCacheSettings(/*context=*/nullptr);
    EXPECT_EQ(settings.size_in_bytes(), 1048576u);
  }
  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndEnableFeatureWithParameters(
        features::kCobaltCodeCacheOptimization,
        {{features::kCobaltGeneratedCodeCacheSizeBytes.name, "2147483647"}});
    content::GeneratedCodeCacheSettings settings =
        client.GetGeneratedCodeCacheSettings(/*context=*/nullptr);
    EXPECT_EQ(settings.size_in_bytes(), 1073741824u);
  }
#else
  // 2. Enabling kCobaltCodeCacheOptimization (10 MiB) alone overflows budgets
  // below 29 MiB on Starboard (27 MiB on non-Starboard, where no preload GPU
  // shader cache is reserved) and resets JS to 5 MiB; larger budgets keep
  // 10 MiB.
  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndEnableFeature(features::kCobaltCodeCacheOptimization);
    content::GeneratedCodeCacheSettings settings =
        client.GetGeneratedCodeCacheSettings(/*context=*/nullptr);
#if BUILDFLAG(IS_STARBOARD)
    constexpr uint32_t kNeededForDefault10MiBJs = 29u * 1024 * 1024;
#else
    constexpr uint32_t kNeededForDefault10MiBJs = 27u * 1024 * 1024;
#endif
    const int64_t expected_bytes =
        kSbMaxSystemPathCacheDirectorySize >= kNeededForDefault10MiBJs
            ? 10u * 1024 * 1024
            : 5u * 1024 * 1024;
    EXPECT_EQ(settings.size_in_bytes(), expected_bytes);
  }

  // 3. Combined with kCobaltHttpCacheQuota lowering HTTP to 4 MiB fits in
  // 24 MiB, so JS stays 10 MiB.
  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitWithFeaturesAndParameters(
        {{features::kCobaltCodeCacheOptimization, {}},
         {features::kCobaltHttpCacheQuota,
          {{"cobalt_http_cache_size_bytes", "4194304"}}}},
        {});
    content::GeneratedCodeCacheSettings settings =
        client.GetGeneratedCodeCacheSettings(/*context=*/nullptr);
    EXPECT_EQ(settings.size_in_bytes(), 10485760u);
  }

  // 4. Lower clamping (0 -> 1 MiB fits in 24 MiB) and overflow clamping
  // (2147483647 -> 1024 MiB exceeds 24 MiB -> resets to 5 MiB).
  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndEnableFeatureWithParameters(
        features::kCobaltCodeCacheOptimization,
        {{features::kCobaltGeneratedCodeCacheSizeBytes.name, "0"}});
    content::GeneratedCodeCacheSettings settings =
        client.GetGeneratedCodeCacheSettings(/*context=*/nullptr);
    EXPECT_EQ(settings.size_in_bytes(), 1048576u);
  }
  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndEnableFeatureWithParameters(
        features::kCobaltCodeCacheOptimization,
        {{features::kCobaltGeneratedCodeCacheSizeBytes.name, "2147483647"}});
    content::GeneratedCodeCacheSettings settings =
        client.GetGeneratedCodeCacheSettings(/*context=*/nullptr);
    EXPECT_EQ(settings.size_in_bytes(), 5242880u);
  }
#endif  // BUILDFLAG(IS_ANDROID)
}

class CobaltWebPrefsTest : public content::ShellTestBase {};

TEST_F(CobaltWebPrefsTest, OverrideWebPreferencesV8CacheOptions) {
  content::WebContents::CreateParams create_params(browser_context());
  std::unique_ptr<content::WebContents> web_contents(
      content::TestWebContents::Create(create_params));
  ASSERT_NE(web_contents->GetSiteInstance(), nullptr);

  CobaltContentBrowserClient client(/*startup_timestamp=*/absl::nullopt,
                                    /*deep_link=*/"",
                                    /*is_visible=*/true);

  // 1. Disabled by default: keeps upstream V8CacheOptions::kDefault.
  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndDisableFeature(features::kCobaltCodeCacheOptimization);
    blink::web_pref::WebPreferences prefs;
    client.OverrideWebPreferences(web_contents.get(),
                                  *web_contents->GetSiteInstance(), &prefs);
    EXPECT_EQ(prefs.v8_cache_options, blink::mojom::V8CacheOptions::kDefault);
  }

  // 2. Enabled (default bypass_heat_check = true): sets kCodeWithoutHeatCheck.
  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndEnableFeature(features::kCobaltCodeCacheOptimization);
    blink::web_pref::WebPreferences prefs;
    client.OverrideWebPreferences(web_contents.get(),
                                  *web_contents->GetSiteInstance(), &prefs);
    EXPECT_EQ(prefs.v8_cache_options,
              blink::mojom::V8CacheOptions::kCodeWithoutHeatCheck);
  }

  // 3. Enabled with CobaltCodeCacheOptimization_bypass_heat_check = false:
  // keeps kDefault.
  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndEnableFeatureWithParameters(
        features::kCobaltCodeCacheOptimization,
        {{features::kCobaltV8CodeCacheBypassHeatCheck.name, "false"}});
    blink::web_pref::WebPreferences prefs;
    client.OverrideWebPreferences(web_contents.get(),
                                  *web_contents->GetSiteInstance(), &prefs);
    EXPECT_EQ(prefs.v8_cache_options, blink::mojom::V8CacheOptions::kDefault);
  }
}

#if !BUILDFLAG(IS_ANDROID)
TEST_F(CobaltContentBrowserClientTest,
       ConfigureHttpCacheMaxSizeStarboardQuota) {
  constexpr uint32_t kBudget24MiB = 24u * 1024 * 1024;
  constexpr uint32_t kBudget32MiB = 32u * 1024 * 1024;
#if BUILDFLAG(IS_STARBOARD)
  constexpr int kExpectedDefaultHttp = 9 * 1024 * 1024;      // 9437184
  constexpr int kExpectedHttpWith10MiBJs = 4 * 1024 * 1024;  // 4194304
#else
  constexpr int kExpectedDefaultHttp = 11 * 1024 * 1024;     // 11534336
  constexpr int kExpectedHttpWith10MiBJs = 6 * 1024 * 1024;  // 6291456
#endif

  // 1. Default 24 MiB platform: 9 MiB HTTP on Starboard (11 MiB without GPU).
  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndDisableFeature(features::kCobaltHttpCacheQuota);
    auto params = network::mojom::NetworkContextParams::New();
    CobaltContentBrowserClient::ConfigureHttpCacheMaxSize(
        /*in_memory=*/false, kBudget24MiB, params.get());
    EXPECT_EQ(params->http_cache_max_size, kExpectedDefaultHttp);
  }
  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndEnableFeature(features::kCobaltHttpCacheQuota);
    auto params = network::mojom::NetworkContextParams::New();
    CobaltContentBrowserClient::ConfigureHttpCacheMaxSize(
        /*in_memory=*/false, kBudget24MiB, params.get());
    EXPECT_EQ(params->http_cache_max_size, kExpectedDefaultHttp);
  }

  // 2. Combined kCobaltCodeCacheOptimization (10 MiB JS) + default HTTP (9 MiB)
  // overflows 24 MiB -> resets to defaults (9 MiB HTTP).
  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitWithFeatures({features::kCobaltCodeCacheOptimization,
                                   features::kCobaltHttpCacheQuota},
                                  {});
    auto params = network::mojom::NetworkContextParams::New();
    CobaltContentBrowserClient::ConfigureHttpCacheMaxSize(
        /*in_memory=*/false, kBudget24MiB, params.get());
    EXPECT_EQ(params->http_cache_max_size, kExpectedDefaultHttp);
  }

  // 3. Combined kCobaltCodeCacheOptimization (10 MiB JS) +
  // kCobaltHttpCacheQuota configured to 4 MiB fits in 24 MiB -> 4 MiB HTTP (6
  // MiB without GPU).
  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitWithFeaturesAndParameters(
        {{features::kCobaltCodeCacheOptimization, {}},
         {features::kCobaltHttpCacheQuota,
          {{"cobalt_http_cache_size_bytes", "4194304"}}}},
        {});
    auto params = network::mojom::NetworkContextParams::New();
    CobaltContentBrowserClient::ConfigureHttpCacheMaxSize(
        /*in_memory=*/false, kBudget24MiB, params.get());
    EXPECT_EQ(params->http_cache_max_size, kExpectedHttpWith10MiBJs);
  }

  // 4. Configuring HTTP smaller (8 MiB or clamped 1 MiB) adds excess to HTTP.
  for (const char* param_val : {"8388608", "0"}) {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndEnableFeatureWithParameters(
        features::kCobaltHttpCacheQuota,
        {{"cobalt_http_cache_size_bytes", param_val}});
    auto params = network::mojom::NetworkContextParams::New();
    CobaltContentBrowserClient::ConfigureHttpCacheMaxSize(
        /*in_memory=*/false, kBudget24MiB, params.get());
    EXPECT_EQ(params->http_cache_max_size, kExpectedDefaultHttp);
  }

  // 5. Unsupported budget (0) assumes 24 MiB is available.
  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndDisableFeature(features::kCobaltHttpCacheQuota);
    auto params = network::mojom::NetworkContextParams::New();
    CobaltContentBrowserClient::ConfigureHttpCacheMaxSize(
        /*in_memory=*/false, /*total_dir_budget_bytes=*/0, params.get());
    EXPECT_EQ(params->http_cache_max_size, kExpectedDefaultHttp);
  }

  // 6. Larger budget (32 MiB) adds excess 8 MiB to HTTP.
  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndEnableFeatureWithParameters(
        features::kCobaltHttpCacheQuota,
        {{"cobalt_http_cache_size_bytes", "10485760"}});
    auto params = network::mojom::NetworkContextParams::New();
    CobaltContentBrowserClient::ConfigureHttpCacheMaxSize(
        /*in_memory=*/false, kBudget32MiB, params.get());
    EXPECT_EQ(params->http_cache_max_size,
              kExpectedDefaultHttp + 8 * 1024 * 1024);
  }

  // 7. In-memory profile stays 0; oversized --max-http-cache-size resets to
  // default; within-budget --max-http-cache-size on 32 MiB + excess fits.
  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndEnableFeature(features::kCobaltHttpCacheQuota);
    auto params = network::mojom::NetworkContextParams::New();
    CobaltContentBrowserClient::ConfigureHttpCacheMaxSize(
        /*in_memory=*/true, kBudget24MiB, params.get());
    EXPECT_EQ(params->http_cache_max_size, 0);
  }
  {
    base::test::ScopedCommandLine scoped_command_line;
    scoped_command_line.GetProcessCommandLine()->AppendSwitchASCII(
        switches::kMaxHttpCacheSize, "16777216");
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndEnableFeature(features::kCobaltHttpCacheQuota);
    auto params = network::mojom::NetworkContextParams::New();
    CobaltContentBrowserClient::ConfigureHttpCacheMaxSize(
        /*in_memory=*/false, kBudget24MiB, params.get());
    EXPECT_EQ(params->http_cache_max_size, kExpectedDefaultHttp);
  }

  // 8. Very large platform budgets (> INT_MAX) saturate rather than crashing.
  {
    auto params = network::mojom::NetworkContextParams::New();
    CobaltContentBrowserClient::ConfigureHttpCacheMaxSize(
        /*in_memory=*/false, std::numeric_limits<uint32_t>::max(),
        params.get());
    EXPECT_EQ(params->http_cache_max_size, std::numeric_limits<int>::max());
  }
}
#endif  // !BUILDFLAG(IS_ANDROID)

#if BUILDFLAG(IS_STARBOARD)
// Test fixture providing a BrowserContext for ConfigureNetworkContextParams().
class CobaltStartupCacheQuotasTest : public content::ShellTestBase {};

// Verifies the preload launch journey where an over-budget
// --gpu-disk-cache-size-kb switch is resolved and cached before
// ApplyGpuShaderDiskCache() rewrites the process command line,
// ensuring NetworkContext, JS code cache, and startup UMAs still observe
// the pre-mutation reset quotas.
TEST_F(CobaltStartupCacheQuotasTest,
       StartupCacheQuotasSurvivePreloadSwitchRewrite) {
  base::ScopedPathOverride cache_override(base::DIR_CACHE);
  base::test::ScopedFeatureList feature_list;
  feature_list.InitAndEnableFeature(features::kCobaltCodeCacheOptimization);

  base::test::ScopedCommandLine scoped_command_line;
  scoped_command_line.GetProcessCommandLine()->AppendSwitchASCII(
      ::switches::kGpuDiskCacheSizeKB, "8192");
  scoped_command_line.GetProcessCommandLine()->AppendSwitchASCII(
      switches::kMaxHttpCacheSize, "4194304");

  CobaltContentBrowserClient client(/*startup_timestamp=*/std::nullopt,
                                    /*deep_link=*/"",
                                    /*is_visible=*/false);
  client.SetStartupCacheQuotas(CobaltContentBrowserClient::ResolveCacheQuotas(
      24u * 1024 * 1024, /*is_visible=*/false,
      *scoped_command_line.GetProcessCommandLine()));

  // Simulate ApplyGpuShaderDiskCache() rewriting the switch to 2048 KB.
  // Without cached startup quotas, re-resolving would fit in 24 MiB (4 MiB
  // HTTP + 10 MiB JS + 2 MiB GPU + 8 MiB fixed).
  scoped_command_line.GetProcessCommandLine()->RemoveSwitch(
      ::switches::kGpuDiskCacheSizeKB);
  scoped_command_line.GetProcessCommandLine()->AppendSwitchASCII(
      ::switches::kGpuDiskCacheSizeKB, "2048");

  EXPECT_EQ(client.GetResolvedCacheQuotas().outcome,
            CobaltContentBrowserClient::CacheQuotaAllocationOutcome::
                kOverBudgetResetToDefaults);
  EXPECT_EQ(
      client.GetGeneratedCodeCacheSettings(/*context=*/nullptr).size_in_bytes(),
      5u * 1024 * 1024);

  auto params = network::mojom::NetworkContextParams::New();
  client.ConfigureNetworkContextParams(
      browser_context(), /*in_memory=*/false, base::FilePath(), params.get(),
      /*cert_verifier_creation_params=*/nullptr);
  EXPECT_EQ(params->http_cache_max_size, 9 * 1024 * 1024);
}
#endif  // BUILDFLAG(IS_STARBOARD)

#if BUILDFLAG(IS_ANDROID)
TEST_F(CobaltContentBrowserClientTest, ConfigureHttpCacheMaxSizeAndroidQuota) {
  // 1. Disabled by default: Android baseline is 26214400 bytes (25 MiB).
  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndDisableFeature(features::kCobaltHttpCacheQuota);
    auto params = network::mojom::NetworkContextParams::New();
    CobaltContentBrowserClient::ConfigureHttpCacheMaxSize(
        /*in_memory=*/false, kSbMaxSystemPathCacheDirectorySize, params.get());
    EXPECT_EQ(params->http_cache_max_size, 26214400);
  }

  // 2. Enabling kCobaltHttpCacheQuota configures 12582912 bytes (12 MiB).
  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndEnableFeature(features::kCobaltHttpCacheQuota);
    auto params = network::mojom::NetworkContextParams::New();
    CobaltContentBrowserClient::ConfigureHttpCacheMaxSize(
        /*in_memory=*/false, kSbMaxSystemPathCacheDirectorySize, params.get());
    EXPECT_EQ(params->http_cache_max_size, 12582912);
  }

  // 3. Custom cobalt_http_cache_size_bytes & [1048576, 1073741824] clamping.
  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndEnableFeatureWithParameters(
        features::kCobaltHttpCacheQuota,
        {{"cobalt_http_cache_size_bytes", "10485760"}});
    auto params = network::mojom::NetworkContextParams::New();
    CobaltContentBrowserClient::ConfigureHttpCacheMaxSize(
        /*in_memory=*/false, kSbMaxSystemPathCacheDirectorySize, params.get());
    EXPECT_EQ(params->http_cache_max_size, 10485760);
  }
  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndEnableFeatureWithParameters(
        features::kCobaltHttpCacheQuota,
        {{"cobalt_http_cache_size_bytes", "0"}});
    auto params = network::mojom::NetworkContextParams::New();
    CobaltContentBrowserClient::ConfigureHttpCacheMaxSize(
        /*in_memory=*/false, kSbMaxSystemPathCacheDirectorySize, params.get());
    EXPECT_EQ(params->http_cache_max_size, 1048576);
  }
  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndEnableFeatureWithParameters(
        features::kCobaltHttpCacheQuota,
        {{"cobalt_http_cache_size_bytes", "2147483647"}});
    auto params = network::mojom::NetworkContextParams::New();
    CobaltContentBrowserClient::ConfigureHttpCacheMaxSize(
        /*in_memory=*/false, kSbMaxSystemPathCacheDirectorySize, params.get());
    EXPECT_EQ(params->http_cache_max_size, 1073741824);
  }

  // 4. In-memory profile and explicit --max-http-cache-size CLI override.
  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndEnableFeature(features::kCobaltHttpCacheQuota);
    auto params = network::mojom::NetworkContextParams::New();
    CobaltContentBrowserClient::ConfigureHttpCacheMaxSize(
        /*in_memory=*/true, kSbMaxSystemPathCacheDirectorySize, params.get());
    EXPECT_EQ(params->http_cache_max_size, 0);
  }
  {
    base::test::ScopedCommandLine scoped_command_line;
    scoped_command_line.GetProcessCommandLine()->AppendSwitchASCII(
        switches::kMaxHttpCacheSize, "16777216");
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndEnableFeature(features::kCobaltHttpCacheQuota);
    auto params = network::mojom::NetworkContextParams::New();
    CobaltContentBrowserClient::ConfigureHttpCacheMaxSize(
        /*in_memory=*/false, kSbMaxSystemPathCacheDirectorySize, params.get());
    EXPECT_EQ(params->http_cache_max_size, 16777216);
  }
}
#endif  // BUILDFLAG(IS_ANDROID)

#if BUILDFLAG(IS_ANDROID)
TEST_F(CobaltContentBrowserClientTest, ShaderDiskCacheDirectoriesUseDirCache) {
  base::ScopedPathOverride user_data_override(content::SHELL_DIR_USER_DATA);
  base::ScopedPathOverride cache_override(base::DIR_CACHE);
  const base::FilePath user_data_dir =
      base::PathService::CheckedGet(content::SHELL_DIR_USER_DATA);
  const base::FilePath cache_dir =
      base::PathService::CheckedGet(base::DIR_CACHE);

  CobaltContentBrowserClient client(/*startup_timestamp=*/absl::nullopt,
                                    /*deep_link=*/"",
                                    /*is_visible=*/true);
  // By default (kCobaltStorageCleanup disabled), the shader disk cache
  // directory remains in SHELL_DIR_USER_DATA. GetGrShaderDiskCacheDirectory()
  // is gated on kCobaltGpuShaderDiskCache instead; see the
  // GrShaderDiskCacheDirectory test.
  EXPECT_EQ(client.GetShaderDiskCacheDirectory(),
            user_data_dir.Append(FILE_PATH_LITERAL("ShaderCache")));

  // When kCobaltStorageCleanup is enabled, the shader disk cache directory uses
  // base::DIR_CACHE.
  base::test::ScopedFeatureList feature_list(
      base::features::kCobaltStorageCleanup);
  EXPECT_EQ(client.GetShaderDiskCacheDirectory(),
            cache_dir.Append(FILE_PATH_LITERAL("ShaderCache")));
}
#endif

TEST_F(CobaltContentBrowserClientTest, DeleteOrphanedUserDataCacheDirectories) {
  base::ScopedTempDir temp_user_data_dir;
  base::ScopedTempDir temp_cache_dir;
  ASSERT_TRUE(temp_user_data_dir.CreateUniqueTempDir());
  ASSERT_TRUE(temp_cache_dir.CreateUniqueTempDir());

  const base::FilePath& user_data = temp_user_data_dir.GetPath();
  const base::FilePath& cache_dir = temp_cache_dir.GetPath();

  // Create orphaned cache directories and a persistent Local Storage directory
  // in user_data, plus live cache directories in cache_dir.
  for (const char* name :
       {"Cache", "Code Cache", "ShaderCache", "GrShaderCache"}) {
    ASSERT_TRUE(base::CreateDirectory(user_data.AppendASCII(name)));
    ASSERT_TRUE(base::WriteFile(
        user_data.AppendASCII(name).AppendASCII("entry"), "stale"));
    ASSERT_TRUE(base::CreateDirectory(cache_dir.AppendASCII(name)));
    ASSERT_TRUE(base::WriteFile(
        cache_dir.AppendASCII(name).AppendASCII("entry"), "live"));
  }
  ASSERT_TRUE(base::CreateDirectory(user_data.AppendASCII("Local Storage")));

  // Safety check: when user_data == cache_dir, nothing is deleted.
  DeleteOrphanedUserDataCacheDirectories(user_data, user_data);
  EXPECT_TRUE(base::PathExists(user_data.AppendASCII("Cache")));

  // Safety check: when cache_dir is nested inside user_data (e.g.,
  // user_data/Cache), user_data/Cache is preserved while other orphaned
  // directories (e.g., Code Cache) are cleaned up.
  DeleteOrphanedUserDataCacheDirectories(user_data,
                                         user_data.AppendASCII("Cache"));
  EXPECT_TRUE(base::PathExists(user_data.AppendASCII("Cache")));
  EXPECT_FALSE(base::PathExists(user_data.AppendASCII("Code Cache")));

  // Normal execution: all remaining orphaned cache directories in user_data are
  // renamed to old_<name>_000 and deleted via
  // disk_cache::CleanupDirectorySync(), while cache_dir and persistent
  // user_data subdirectories remain intact.
  DeleteOrphanedUserDataCacheDirectories(user_data, cache_dir);
  for (const char* name :
       {"Cache", "Code Cache", "ShaderCache", "GrShaderCache"}) {
    EXPECT_FALSE(base::PathExists(user_data.AppendASCII(name)));
    EXPECT_TRUE(base::PathExists(cache_dir.AppendASCII(name)));
  }

  // Run queued BEST_EFFORT tasks posted by disk_cache::CleanupDirectorySync()
  // and verify old_<name>_000 temporary directories are deleted.
  task_environment_.RunUntilIdle();
  for (const char* name :
       {"Cache", "Code Cache", "ShaderCache", "GrShaderCache"}) {
    EXPECT_FALSE(base::PathExists(
        user_data.AppendASCII(std::string("old_") + name + "_000")));
  }
  EXPECT_TRUE(base::PathExists(user_data.AppendASCII("Local Storage")));
}

TEST_F(CobaltContentBrowserClientTest,
       AllowCompressionDictionaryTransportIsDisabled) {
  CobaltContentBrowserClient client(/*startup_timestamp=*/absl::nullopt,
                                    /*deep_link=*/"",
                                    /*is_visible=*/true);
  EXPECT_TRUE(client.AllowCompressionDictionaryTransport(/*context=*/nullptr));

  base::test::ScopedFeatureList feature_list(
      base::features::kCobaltStorageCleanup);
  EXPECT_FALSE(client.AllowCompressionDictionaryTransport(/*context=*/nullptr));
}

TEST_F(CobaltContentBrowserClientTest, DeleteUnusedChromiumStoragePaths) {
  // Safe no-op on empty or non-existent directories.
  DeleteUnusedChromiumStoragePaths(base::FilePath());

  base::ScopedTempDir temp_user_data_dir;
  ASSERT_TRUE(temp_user_data_dir.CreateUniqueTempDir());
  const base::FilePath& user_data = temp_user_data_dir.GetPath();
  DeleteUnusedChromiumStoragePaths(user_data.AppendASCII("non_existent"));

  const base::FilePath trust_tokens_db = user_data.Append(kTrustTokenFilename);
  const base::FilePath shared_storage_db =
      user_data.Append(::storage::kSharedStoragePath);
  const base::FilePath unused_files[] = {
      user_data.Append(kSCTAuditingPendingReportsFileName),
      trust_tokens_db,
      sql::Database::JournalPath(trust_tokens_db),
      sql::Database::SharedMemoryFilePath(trust_tokens_db),
      sql::Database::WriteAheadLogPath(trust_tokens_db),
      shared_storage_db,
      sql::Database::JournalPath(shared_storage_db),
      sql::Database::SharedMemoryFilePath(shared_storage_db),
      sql::Database::WriteAheadLogPath(shared_storage_db),
  };

  // Populate legacy unused files and directories alongside active persistent
  // storage files and directories.
  for (const base::FilePath& file_path : unused_files) {
    ASSERT_TRUE(base::WriteFile(file_path, "legacy"));
  }
  for (const char* dir_name : {
           "Shared Dictionary",
           ::storage::kSessionStorageDirectory,
           "VideoDecodeStats",
           "shared_proto_db",
       }) {
    base::FilePath dir_path = user_data.AppendASCII(dir_name);
    ASSERT_TRUE(base::CreateDirectory(dir_path));
    ASSERT_TRUE(base::WriteFile(dir_path.AppendASCII("LOCK"), "legacy"));
  }

  ASSERT_TRUE(base::WriteFile(user_data.AppendASCII("Cookies"), "active"));
  ASSERT_TRUE(
      base::WriteFile(user_data.AppendASCII("TransportSecurity"), "active"));
  ASSERT_TRUE(
      base::CreateDirectory(user_data.Append(::storage::kLocalStoragePath)));
  ASSERT_TRUE(base::WriteFile(
      user_data.Append(::storage::kLocalStoragePath).AppendASCII("CURRENT"),
      "active"));
  ASSERT_TRUE(
      base::CreateDirectory(user_data.Append(::storage::kWebStorageDirectory)));

  DeleteUnusedChromiumStoragePaths(user_data);

  for (const base::FilePath& file_path : unused_files) {
    EXPECT_FALSE(base::PathExists(file_path))
        << "Expected unused file to be deleted: " << file_path;
  }
  for (const char* dir_name : {
           "Shared Dictionary",
           ::storage::kSessionStorageDirectory,
           "VideoDecodeStats",
           "shared_proto_db",
       }) {
    EXPECT_FALSE(base::PathExists(user_data.AppendASCII(dir_name)))
        << "Expected unused directory to be deleted: " << dir_name;
  }

  // Active persistent files and directories must remain untouched.
  EXPECT_TRUE(base::PathExists(user_data.AppendASCII("Cookies")));
  EXPECT_TRUE(base::PathExists(user_data.AppendASCII("TransportSecurity")));
  EXPECT_TRUE(base::PathExists(
      user_data.Append(::storage::kLocalStoragePath).AppendASCII("CURRENT")));
  EXPECT_TRUE(
      base::DirectoryExists(user_data.Append(::storage::kWebStorageDirectory)));

  // Subsequent runs when unused paths are already absent must be a safe no-op.
  DeleteUnusedChromiumStoragePaths(user_data);
  EXPECT_TRUE(base::PathExists(user_data.AppendASCII("Cookies")));
}

class MockQuotaDeviceInfoHelper : public storage::QuotaDeviceInfoHelper {
 public:
  MockQuotaDeviceInfoHelper() = default;
  MOCK_METHOD(int64_t,
              AmountOfTotalDiskSpace,
              (const base::FilePath&),
              (const, override));
  MOCK_METHOD(uint64_t, AmountOfPhysicalMemory, (), (const, override));
};

// Per-origin CacheStorage quota is capped at 6 MiB (matching the reserve
// accounted for in ResolveCacheQuotas()), and pool_size is 2x the per-origin
// quota (12 MiB) so single-origin usage never exceeds
// QuotaTemporaryStorageEvictor's kUsageRatioToStartEviction (0.7).
constexpr int64_t kExpectedCacheStorageQuota =
    CobaltContentBrowserClient::kCacheStorageQuotaBytes;
constexpr int64_t kExpectedCacheStoragePoolSize =
    CobaltContentBrowserClient::kCacheStoragePoolSizeBytes;
constexpr double kUsageRatioToStartEviction = 0.7;

TEST_F(CobaltContentBrowserClientTest, GetCacheQuotaSettings_LargeDiskSpace) {
  MockQuotaDeviceInfoHelper device_info_helper;
  const int64_t kTotalDiskSpace = 500LL * 1024 * 1024 * 1024;  // 500 GB
  EXPECT_CALL(device_info_helper, AmountOfTotalDiskSpace(testing::_))
      .WillRepeatedly(testing::Return(kTotalDiskSpace));

  auto settings =
      CobaltContentBrowserClient::CalculateCacheQuotaSettingsForTesting(
          base::FilePath(FILE_PATH_LITERAL("/dummy/cache")),
          &device_info_helper);

  ASSERT_TRUE(settings.has_value());
  EXPECT_EQ(settings->pool_size, kExpectedCacheStoragePoolSize);
  EXPECT_EQ(settings->per_storage_key_quota, kExpectedCacheStorageQuota);
  EXPECT_EQ(settings->session_only_per_storage_key_quota,
            kExpectedCacheStorageQuota);
  EXPECT_LE(
      settings->per_storage_key_quota,
      static_cast<int64_t>(settings->pool_size * kUsageRatioToStartEviction));
  // Must remain available should be min(1GB, 500GB * 0.01 = 5GB) = 1GB.
  EXPECT_EQ(settings->must_remain_available, 1024LL * 1024 * 1024);
  // Disk-pressure eviction is disabled.
  EXPECT_EQ(settings->should_remain_available, 0);
}

TEST_F(CobaltContentBrowserClientTest, GetCacheQuotaSettings_SmallDiskSpace) {
  MockQuotaDeviceInfoHelper device_info_helper;
  const int64_t kTotalDiskSpace = 10LL * 1024 * 1024;  // 10 MB (< 24 MiB)
  EXPECT_CALL(device_info_helper, AmountOfTotalDiskSpace(testing::_))
      .WillRepeatedly(testing::Return(kTotalDiskSpace));

  auto settings =
      CobaltContentBrowserClient::CalculateCacheQuotaSettingsForTesting(
          base::FilePath(FILE_PATH_LITERAL("/dummy/cache")),
          &device_info_helper);

  ASSERT_TRUE(settings.has_value());
  EXPECT_EQ(settings->pool_size, kExpectedCacheStoragePoolSize);
  EXPECT_EQ(settings->per_storage_key_quota, kExpectedCacheStorageQuota);
  EXPECT_EQ(settings->session_only_per_storage_key_quota,
            kExpectedCacheStorageQuota);
  EXPECT_LE(
      settings->per_storage_key_quota,
      static_cast<int64_t>(settings->pool_size * kUsageRatioToStartEviction));
  // Must remain available should be min(1GB, 10MB * 0.01) = 104857 bytes
  // (~100 KB).
  EXPECT_EQ(settings->must_remain_available,
            static_cast<int64_t>(kTotalDiskSpace * 0.01));
  // Disk-pressure eviction is disabled.
  EXPECT_EQ(settings->should_remain_available, 0);
}

TEST_F(CobaltContentBrowserClientTest, GetCacheQuotaSettings_TinyDiskSpace) {
  MockQuotaDeviceInfoHelper device_info_helper;
  const int64_t kTotalDiskSpace = 4LL * 1024 * 1024;  // 4 MiB (< 6 MiB)
  EXPECT_CALL(device_info_helper, AmountOfTotalDiskSpace(testing::_))
      .WillRepeatedly(testing::Return(kTotalDiskSpace));

  auto settings =
      CobaltContentBrowserClient::CalculateCacheQuotaSettingsForTesting(
          base::FilePath(FILE_PATH_LITERAL("/dummy/cache")),
          &device_info_helper);

  ASSERT_TRUE(settings.has_value());
  EXPECT_EQ(settings->pool_size, kTotalDiskSpace * 2);
  EXPECT_EQ(settings->per_storage_key_quota, kTotalDiskSpace);
  EXPECT_EQ(settings->session_only_per_storage_key_quota, kTotalDiskSpace);
  EXPECT_LE(
      settings->per_storage_key_quota,
      static_cast<int64_t>(settings->pool_size * kUsageRatioToStartEviction));
}

TEST_F(CobaltContentBrowserClientTest, GetCacheQuotaSettings_DiskSpaceError) {
  MockQuotaDeviceInfoHelper device_info_helper;
  EXPECT_CALL(device_info_helper, AmountOfTotalDiskSpace(testing::_))
      .WillRepeatedly(testing::Return(-1));

  auto settings =
      CobaltContentBrowserClient::CalculateCacheQuotaSettingsForTesting(
          base::FilePath(FILE_PATH_LITERAL("/dummy/cache")),
          &device_info_helper);

  EXPECT_FALSE(settings.has_value());
}

TEST_F(CobaltContentBrowserClientTest, GetCacheQuotaSettings_AsyncDispatch) {
  base::ScopedTempDir temp_dir;
  ASSERT_TRUE(temp_dir.CreateUniqueTempDir());

  CobaltContentBrowserClient client(/*startup_timestamp=*/absl::nullopt,
                                    /*deep_link=*/"",
                                    /*is_visible=*/true);
  base::test::TestFuture<std::optional<storage::QuotaSettings>> future;
  client.GetCacheQuotaSettings(/*browser_context=*/nullptr, temp_dir.GetPath(),
                               future.GetCallback());
  task_environment_.RunUntilIdle();
  auto settings = future.Take();
  ASSERT_TRUE(settings.has_value());
  EXPECT_EQ(settings->pool_size, kExpectedCacheStoragePoolSize);
  EXPECT_EQ(settings->per_storage_key_quota, kExpectedCacheStorageQuota);
  EXPECT_LE(
      settings->per_storage_key_quota,
      static_cast<int64_t>(settings->pool_size * kUsageRatioToStartEviction));
}

// Verifies that when Cobalt initializes its NetworkContext for HTTPS web app
// navigation and media playback, ConfigureSSLConfig() populates
// disabled_cipher_suites so the TLS ClientHello never advertises obsolete
// static-RSA or CBC-mode cipher suites while keeping modern ECDHE AEAD suites
// enabled.
TEST_F(CobaltContentBrowserClientTest,
       ConfigureNetworkContextParamsDisablesObsoleteCipherSuites) {
  auto params = network::mojom::NetworkContextParams::New();
  CobaltContentBrowserClient::ConfigureSSLConfig(params.get());

  ASSERT_TRUE(params->initial_ssl_config);
  const auto& disabled = params->initial_ssl_config->disabled_cipher_suites;
  EXPECT_FALSE(disabled.empty());
  for (uint16_t cipher_suite : disabled) {
    EXPECT_FALSE(net::IsTLSCipherSuiteAllowedByHTTP2(cipher_suite));
  }

  // Static RSA (kRSA) and non-AEAD CBC-mode cipher suites must be disabled.
  EXPECT_THAT(disabled, testing::IsSupersetOf(
                            {0x002f, 0x0035, 0x009c, 0x009d, 0xc013, 0xc014}));

  // Modern ECDHE AEAD cipher suites must not be disabled.
  EXPECT_THAT(disabled, testing::Not(testing::Contains(0xc02b)));
  EXPECT_THAT(disabled, testing::Not(testing::Contains(0xc02f)));
  EXPECT_THAT(disabled, testing::Not(testing::Contains(0xcca8)));
  EXPECT_THAT(disabled, testing::Not(testing::Contains(0xcca9)));
}

class CobaltContentBrowserClientHeaderTest
    : public CobaltContentBrowserClientTest {
 protected:
  void SetUp() override {
    browser::CobaltHeaderValueProvider::GetInstance()
        ->ClearHeaderValuesForTesting();
  }

  void TearDown() override {
    browser::CobaltHeaderValueProvider::GetInstance()
        ->ClearHeaderValuesForTesting();
  }

  network::mojom::NetworkContextParamsPtr ConfigureNetworkContextParams() {
    auto params = network::mojom::NetworkContextParams::New();
    CobaltContentBrowserClient::PopulateCobaltExtraRequestHeaders(params.get());
    return params;
  }
};

TEST_F(CobaltContentBrowserClientHeaderTest, NetworkContextParamsHaveHeaders) {
  auto* provider = browser::CobaltHeaderValueProvider::GetInstance();
  provider->SetHeaderValue(browser::kAndroidOSExperienceHeaderName, "Amati");
  provider->SetHeaderValue(browser::kBuildFingerprintHeaderName,
                           "test/fingerprint");

  EXPECT_THAT(
      ConfigureNetworkContextParams()->cobalt_extra_request_headers,
      testing::UnorderedElementsAre(
          testing::Pair(browser::kAndroidOSExperienceHeaderName, "Amati"),
          testing::Pair(browser::kBuildFingerprintHeaderName,
                        "test/fingerprint")));
}

// A helper observer implementation for PlatformServiceObserver that captures
// received data and signals a closure when data is received.
//
// Lifetime: Owned by the test method, typically matching the duration of the
// test.
// Threading: Affine to the thread where it is constructed (the UI thread in
// these tests).
class TestPlatformServiceObserver
    : public h5vcc_platform_service::mojom::PlatformServiceObserver {
 public:
  explicit TestPlatformServiceObserver(base::OnceClosure on_received)
      : on_received_(std::move(on_received)) {}

  void OnDataReceived(base::span<const uint8_t> data) override {
    received_data_.assign(data.begin(), data.end());
    if (on_received_) {
      std::move(on_received_).Run();
    }
  }

  const std::vector<uint8_t>& received_data() const { return received_data_; }

 private:
  std::vector<uint8_t> received_data_;
  base::OnceClosure on_received_;
};

// Test fixture for testing H5vccPlatformService binding and execution,
// verifying both UI-thread and off-UI-thread configurations.
//
// Lifetime: Created and destroyed by the gtest framework for each test case.
// Threading: Affine to the main test thread (UI thread).
class CobaltPlatformServiceBinderTest : public content::ShellTestBase {
 protected:
  struct FakeServiceState {
    void* context = nullptr;
    ReceiveMessageCallback receive_callback = nullptr;
    bool has_on_ui_thread = false;
    bool has_on_service_thread = false;
    bool open_on_ui_thread = false;
    bool open_on_service_thread = false;
    bool send_on_ui_thread = false;
    bool send_on_service_thread = false;
    bool close_on_ui_thread = false;
    bool close_on_service_thread = false;
    bool wait_for_ui_thread_in_send = false;
    bool ui_thread_task_ran_during_send = false;
    bool fail_open = false;
    bool fail_send_invalid_state = false;
    std::vector<uint8_t> sync_message_on_open;
    base::OnceClosure on_close;
  };

  static FakeServiceState*& CurrentState() {
    static FakeServiceState* s_state = nullptr;
    return s_state;
  }

  static bool FakeHas(const char* name) {
    auto* state = CurrentState();
    state->has_on_ui_thread =
        content::BrowserThread::CurrentlyOn(content::BrowserThread::UI);
    state->has_on_service_thread =
        h5vcc_platform_service::GetPlatformServiceTaskRunner()
            ->BelongsToCurrentThread();
    return std::strcmp(name, "test.Service") == 0;
  }

  static CobaltExtensionPlatformService FakeOpen(
      void* context,
      const char* /*name*/,
      ReceiveMessageCallback receive_callback) {
    auto* state = CurrentState();
    state->context = context;
    state->receive_callback = receive_callback;
    state->open_on_ui_thread =
        content::BrowserThread::CurrentlyOn(content::BrowserThread::UI);
    state->open_on_service_thread =
        h5vcc_platform_service::GetPlatformServiceTaskRunner()
            ->BelongsToCurrentThread();
    if (state->fail_open) {
      return kCobaltExtensionPlatformServiceInvalid;
    }
    if (!state->sync_message_on_open.empty() && receive_callback) {
      receive_callback(context, state->sync_message_on_open.data(),
                       state->sync_message_on_open.size());
    }
    return reinterpret_cast<CobaltExtensionPlatformService>(state);
  }

  static void FakeClose(CobaltExtensionPlatformService /*service*/) {
    auto* state = CurrentState();
    state->close_on_ui_thread =
        content::BrowserThread::CurrentlyOn(content::BrowserThread::UI);
    state->close_on_service_thread =
        h5vcc_platform_service::GetPlatformServiceTaskRunner()
            ->BelongsToCurrentThread();
    if (state->on_close) {
      std::move(state->on_close).Run();
    }
  }

  static void* FakeSend(CobaltExtensionPlatformService /*service*/,
                        const void* data,
                        uint64_t length,
                        uint64_t* output_length,
                        bool* invalid_state) {
    auto* state = CurrentState();
    state->send_on_ui_thread =
        content::BrowserThread::CurrentlyOn(content::BrowserThread::UI);
    state->send_on_service_thread =
        h5vcc_platform_service::GetPlatformServiceTaskRunner()
            ->BelongsToCurrentThread();
    if (state->fail_send_invalid_state) {
      *invalid_state = true;
      const char kErr[] = "custom invalid state";
      *output_length = sizeof(kErr) - 1;
      void* out = malloc(*output_length);
      std::memcpy(out, kErr, *output_length);
      return out;
    }
    if (state->wait_for_ui_thread_in_send && !state->send_on_ui_thread) {
      base::WaitableEvent ui_event;
      content::GetUIThreadTaskRunner({})->PostTask(
          FROM_HERE, base::BindLambdaForTesting([&] {
            state->ui_thread_task_ran_during_send = true;
            ui_event.Signal();
          }));
      base::ScopedAllowBaseSyncPrimitivesForTesting allow_wait;
      ui_event.Wait();
    }
    if (state->receive_callback && length > 0) {
      state->receive_callback(state->context, data, length);
    }
    *invalid_state = false;
    *output_length = length;
    if (length == 0) {
      return nullptr;
    }
    void* out = malloc(length);
    std::memcpy(out, data, length);
    return out;
  }

  void SetUp() override {
    content::ShellTestBase::SetUp();
    CurrentState() = &state_;
    h5vcc_platform_service::PlatformServiceImpl::
        SetPlatformServiceApiForTesting(&kFakeApi);
    content::WebContents::CreateParams create_params(browser_context());
    web_contents_.reset(content::TestWebContents::Create(create_params));
  }

  void TearDown() override {
    web_contents_.reset();
    base::RunLoop flush_loop;
    h5vcc_platform_service::GetPlatformServiceTaskRunner()->PostTask(
        FROM_HERE, flush_loop.QuitClosure());
    flush_loop.Run();
    h5vcc_platform_service::PlatformServiceImpl::
        SetPlatformServiceApiForTesting(nullptr);
    h5vcc_platform_service::ResetPlatformServiceTaskRunnerForTesting();
    CurrentState() = nullptr;
    content::ShellTestBase::TearDown();
  }

  mojo::Remote<h5vcc_platform_service::mojom::H5vccPlatformServiceManager>
  BindManager() {
    content::RenderFrameHost* rfh = web_contents_->GetPrimaryMainFrame();
    mojo::BinderMapWithContext<content::RenderFrameHost*> binder_map;
    PopulateCobaltFrameBinders(std::nullopt, rfh, &binder_map);

    mojo::Remote<h5vcc_platform_service::mojom::H5vccPlatformServiceManager>
        manager;
    mojo::GenericPendingReceiver generic_receiver(
        manager.BindNewPipeAndPassReceiver());
    EXPECT_TRUE(binder_map.TryBind(rfh, &generic_receiver));
    return manager;
  }

  void ExercisePlatformService(bool wait_for_ui_thread_in_send) {
    base::HistogramTester histogram_tester;
    auto manager = BindManager();

    base::RunLoop has_loop;
    bool exists = false;
    manager->Has("test.Service", base::BindLambdaForTesting([&](bool result) {
                   exists = result;
                   has_loop.Quit();
                 }));
    has_loop.Run();
    EXPECT_TRUE(exists);
    histogram_tester.ExpectTotalCount("Cobalt.PlatformService.Has.DurationUs",
                                      1);

    base::RunLoop receive_loop;
    TestPlatformServiceObserver observer_impl(receive_loop.QuitClosure());
    mojo::Receiver<h5vcc_platform_service::mojom::PlatformServiceObserver>
        observer_receiver(&observer_impl);
    mojo::Remote<h5vcc_platform_service::mojom::PlatformService> service;

    base::RunLoop open_loop;
    manager->Open("test.Service", observer_receiver.BindNewPipeAndPassRemote(),
                  service.BindNewPipeAndPassReceiver(),
                  open_loop.QuitClosure());
    open_loop.Run();
    histogram_tester.ExpectUniqueSample("Cobalt.PlatformService.Open.Success",
                                        true, 1);
    histogram_tester.ExpectTotalCount("Cobalt.PlatformService.Open.DurationUs",
                                      1);

    state_.wait_for_ui_thread_in_send = wait_for_ui_thread_in_send;
    const std::vector<uint8_t> payload = {1, 2, 3};
    base::RunLoop send_loop;
    service->Send(payload, base::BindLambdaForTesting(
                               [&](std::optional<mojo_base::BigBuffer> response,
                                   const std::optional<std::string>& error) {
                                 EXPECT_TRUE(response.has_value());
                                 EXPECT_FALSE(error.has_value());
                                 send_loop.Quit();
                               }));
    send_loop.Run();
    receive_loop.Run();
    EXPECT_EQ(observer_impl.received_data(), payload);
    histogram_tester.ExpectUniqueSample(
        "Cobalt.PlatformService.Send.Status",
        h5vcc_platform_service::PlatformServiceSendStatus::kSuccess, 1);
    histogram_tester.ExpectTotalCount("Cobalt.PlatformService.Send.DurationUs",
                                      1);

    base::RunLoop close_loop;
    state_.on_close = close_loop.QuitClosure();
    service.reset();
    close_loop.Run();
  }

  static constexpr CobaltExtensionPlatformServiceApi kFakeApi = {
      kCobaltExtensionPlatformServiceName,
      1,
      &FakeHas,
      &FakeOpen,
      &FakeClose,
      &FakeSend,
  };

  FakeServiceState state_;
  std::unique_ptr<content::WebContents> web_contents_;
};

TEST_F(CobaltPlatformServiceBinderTest, RunsOnUiThreadByDefault) {
  base::test::ScopedFeatureList feature_list;
  feature_list.InitAndDisableFeature(
      features::kCobaltPlatformServicesOffUiThread);

  ExercisePlatformService(/*wait_for_ui_thread_in_send=*/false);

  EXPECT_TRUE(state_.has_on_ui_thread);
  EXPECT_FALSE(state_.has_on_service_thread);
  EXPECT_TRUE(state_.open_on_ui_thread);
  EXPECT_FALSE(state_.open_on_service_thread);
  EXPECT_TRUE(state_.send_on_ui_thread);
  EXPECT_FALSE(state_.send_on_service_thread);
  EXPECT_TRUE(state_.close_on_ui_thread);
  EXPECT_FALSE(state_.close_on_service_thread);
}

TEST_F(CobaltPlatformServiceBinderTest, RunsOnServiceThreadWhenEnabled) {
  base::test::ScopedFeatureList feature_list(
      features::kCobaltPlatformServicesOffUiThread);

  ExercisePlatformService(/*wait_for_ui_thread_in_send=*/true);

  EXPECT_FALSE(state_.has_on_ui_thread);
  EXPECT_TRUE(state_.has_on_service_thread);
  EXPECT_FALSE(state_.open_on_ui_thread);
  EXPECT_TRUE(state_.open_on_service_thread);
  EXPECT_FALSE(state_.send_on_ui_thread);
  EXPECT_TRUE(state_.send_on_service_thread);
  EXPECT_TRUE(state_.ui_thread_task_ran_during_send);
  EXPECT_FALSE(state_.close_on_ui_thread);
  EXPECT_TRUE(state_.close_on_service_thread);
}

TEST_F(CobaltPlatformServiceBinderTest,
       ClosesOpenServiceWhenWebContentsDestroyedOffUiThread) {
  base::test::ScopedFeatureList feature_list(
      features::kCobaltPlatformServicesOffUiThread);

  auto manager = BindManager();
  TestPlatformServiceObserver observer_impl{base::DoNothing()};
  mojo::Receiver<h5vcc_platform_service::mojom::PlatformServiceObserver>
      observer_receiver(&observer_impl);
  mojo::Remote<h5vcc_platform_service::mojom::PlatformService> service;

  base::RunLoop open_loop;
  manager->Open("test.Service", observer_receiver.BindNewPipeAndPassRemote(),
                service.BindNewPipeAndPassReceiver(), open_loop.QuitClosure());
  open_loop.Run();
  EXPECT_TRUE(state_.open_on_service_thread);

  base::RunLoop close_loop;
  state_.on_close = close_loop.QuitClosure();
  // Destroy the WebContents while |service| and |manager| remotes remain bound.
  web_contents_.reset();
  close_loop.Run();

  EXPECT_FALSE(state_.close_on_ui_thread);
  EXPECT_TRUE(state_.close_on_service_thread);
}

TEST_F(CobaltPlatformServiceBinderTest,
       DisconnectsPipeWhenOpenStarboardServiceFails) {
  for (bool off_ui_thread : {false, true}) {
    base::test::ScopedFeatureList feature_list;
    if (off_ui_thread) {
      feature_list.InitAndEnableFeature(
          features::kCobaltPlatformServicesOffUiThread);
    } else {
      feature_list.InitAndDisableFeature(
          features::kCobaltPlatformServicesOffUiThread);
    }

    content::WebContents::CreateParams create_params(browser_context());
    web_contents_.reset(content::TestWebContents::Create(create_params));
    state_ = FakeServiceState{};
    state_.fail_open = true;
    base::HistogramTester histogram_tester;

    auto manager = BindManager();
    TestPlatformServiceObserver observer_impl{base::DoNothing()};
    mojo::Receiver<h5vcc_platform_service::mojom::PlatformServiceObserver>
        observer_receiver(&observer_impl);
    mojo::Remote<h5vcc_platform_service::mojom::PlatformService> service;
    auto service_receiver = service.BindNewPipeAndPassReceiver();

    base::RunLoop disconnect_loop;
    service.set_disconnect_handler(disconnect_loop.QuitClosure());

    base::RunLoop open_loop;
    manager->Open("test.Service", observer_receiver.BindNewPipeAndPassRemote(),
                  std::move(service_receiver), open_loop.QuitClosure());
    open_loop.Run();
    disconnect_loop.Run();

    EXPECT_FALSE(service.is_connected());
    histogram_tester.ExpectUniqueSample("Cobalt.PlatformService.Open.Success",
                                        false, 1);
  }
}

TEST_F(CobaltPlatformServiceBinderTest, RejectsNullRenderFrameHostBinding) {
  for (bool off_ui_thread : {false, true}) {
    base::test::ScopedFeatureList feature_list;
    if (off_ui_thread) {
      feature_list.InitAndEnableFeature(
          features::kCobaltPlatformServicesOffUiThread);
    } else {
      feature_list.InitAndDisableFeature(
          features::kCobaltPlatformServicesOffUiThread);
    }

    mojo::Remote<h5vcc_platform_service::mojom::H5vccPlatformServiceManager>
        manager;
    auto manager_receiver = manager.BindNewPipeAndPassReceiver();
    base::RunLoop disconnect_loop;
    manager.set_disconnect_handler(disconnect_loop.QuitClosure());

    h5vcc_platform_service::H5vccPlatformServiceManagerImpl::GetOrCreate(
        /*render_frame_host=*/nullptr, std::move(manager_receiver));
    disconnect_loop.Run();
    EXPECT_FALSE(manager.is_connected());
  }
}

TEST_F(CobaltPlatformServiceBinderTest,
       HandlesSendEdgeCasesAndSynchronousReceiveInOpen) {
  base::test::ScopedFeatureList feature_list(
      features::kCobaltPlatformServicesOffUiThread);
  base::HistogramTester histogram_tester;

  state_.sync_message_on_open = {9, 8, 7};
  base::RunLoop sync_receive_loop;
  TestPlatformServiceObserver observer_impl(sync_receive_loop.QuitClosure());
  mojo::Receiver<h5vcc_platform_service::mojom::PlatformServiceObserver>
      observer_receiver(&observer_impl);
  mojo::Remote<h5vcc_platform_service::mojom::PlatformService> service;

  auto manager = BindManager();
  base::RunLoop open_loop;
  manager->Open("test.Service", observer_receiver.BindNewPipeAndPassRemote(),
                service.BindNewPipeAndPassReceiver(), open_loop.QuitClosure());
  open_loop.Run();
  sync_receive_loop.Run();
  EXPECT_EQ(observer_impl.received_data(), state_.sync_message_on_open);

  // 1. Zero-length Send payload / response returns an empty BigBuffer.
  {
    base::RunLoop send_loop;
    service->Send({}, base::BindLambdaForTesting(
                          [&](std::optional<mojo_base::BigBuffer> response,
                              const std::optional<std::string>& error) {
                            ASSERT_TRUE(response.has_value());
                            EXPECT_EQ(response->size(), 0u);
                            EXPECT_FALSE(error.has_value());
                            send_loop.Quit();
                          }));
    send_loop.Run();
  }

  // 2. Payload exceeding kCobaltExtensionPlatformServiceMaxMessageLength is
  // rejected with "Message too large".
  {
    std::vector<uint8_t> oversized(
        kCobaltExtensionPlatformServiceMaxMessageLength + 1, 0x42);
    base::RunLoop send_loop;
    service->Send(
        oversized,
        base::BindLambdaForTesting(
            [&](std::optional<mojo_base::BigBuffer> response,
                const std::optional<std::string>& error) {
              EXPECT_FALSE(response.has_value());
              EXPECT_EQ(error, std::optional<std::string>("Message too large"));
              send_loop.Quit();
            }));
    send_loop.Run();
  }

  // 3. Starboard invalid_state propagates custom error message.
  {
    state_.fail_send_invalid_state = true;
    base::RunLoop send_loop;
    service->Send(std::vector<uint8_t>{1},
                  base::BindLambdaForTesting(
                      [&](std::optional<mojo_base::BigBuffer> response,
                          const std::optional<std::string>& error) {
                        EXPECT_FALSE(response.has_value());
                        EXPECT_EQ(error, std::optional<std::string>(
                                             "custom invalid state"));
                        send_loop.Quit();
                      }));
    send_loop.Run();
  }

  histogram_tester.ExpectBucketCount(
      "Cobalt.PlatformService.Send.Status",
      h5vcc_platform_service::PlatformServiceSendStatus::kSuccess, 1);
  histogram_tester.ExpectBucketCount(
      "Cobalt.PlatformService.Send.Status",
      h5vcc_platform_service::PlatformServiceSendStatus::kMessageTooLarge, 1);
  histogram_tester.ExpectBucketCount(
      "Cobalt.PlatformService.Send.Status",
      h5vcc_platform_service::PlatformServiceSendStatus::kStarboardInvalidState,
      1);

  base::RunLoop close_loop;
  state_.on_close = close_loop.QuitClosure();
  service.reset();
  close_loop.Run();
}

// Verifies that when a platform exposes a partial Starboard platform service
// extension with null function pointers, web app calls to Has(), Open(),
// Send(), and page teardown degrade safely without crashing.
TEST_F(CobaltPlatformServiceBinderTest, HandlesNullExtensionFunctionPointers) {
  // Run on the UI thread so SetPlatformServiceApiForTesting() does not race
  // with GetPlatformServiceApi() on the dedicated service thread.
  base::test::ScopedFeatureList feature_list;
  feature_list.InitAndDisableFeature(
      features::kCobaltPlatformServicesOffUiThread);
  base::HistogramTester histogram_tester;
  auto manager = BindManager();

  static constexpr CobaltExtensionPlatformServiceApi kNullHasApi = {
      kCobaltExtensionPlatformServiceName,
      1,
      /*Has=*/nullptr,
      &FakeOpen,
      &FakeClose,
      &FakeSend,
  };
  static constexpr CobaltExtensionPlatformServiceApi kNullOpenApi = {
      kCobaltExtensionPlatformServiceName,
      1,
      &FakeHas,
      /*Open=*/nullptr,
      &FakeClose,
      &FakeSend,
  };
  static constexpr CobaltExtensionPlatformServiceApi kNullCloseApi = {
      kCobaltExtensionPlatformServiceName,
      1,
      &FakeHas,
      &FakeOpen,
      /*Close=*/nullptr,
      &FakeSend,
  };
  static constexpr CobaltExtensionPlatformServiceApi kNullSendApi = {
      kCobaltExtensionPlatformServiceName,
      1,
      &FakeHas,
      &FakeOpen,
      &FakeClose,
      /*Send=*/nullptr,
  };

  static constexpr CobaltExtensionPlatformServiceApi kNullNameApi = {
      /*name=*/nullptr, 1, &FakeHas, &FakeOpen, &FakeClose, &FakeSend,
  };
  static constexpr CobaltExtensionPlatformServiceApi kWrongNameApi = {
      "dev.cobalt.extension.Other",
      1,
      &FakeHas,
      &FakeOpen,
      &FakeClose,
      &FakeSend,
  };
  static constexpr CobaltExtensionPlatformServiceApi kZeroVersionApi = {
      kCobaltExtensionPlatformServiceName,
      /*version=*/0,
      &FakeHas,
      &FakeOpen,
      &FakeClose,
      &FakeSend,
  };

  // 1. Any invalid or partial extension table (missing/mismatched name,
  // version 0, or null Has, Open, Close, or Send) is rejected upfront:
  // Has() returns false and Open() disconnects the pipe.
  const CobaltExtensionPlatformServiceApi* kInvalidApis[] = {
      &kNullHasApi,  &kNullOpenApi,  &kNullCloseApi,   &kNullSendApi,
      &kNullNameApi, &kWrongNameApi, &kZeroVersionApi,
  };
  for (const auto* partial_api : kInvalidApis) {
    h5vcc_platform_service::PlatformServiceImpl::
        SetPlatformServiceApiForTesting(partial_api);

    bool exists = true;
    base::RunLoop has_loop;
    manager->Has("test.Service", base::BindLambdaForTesting([&](bool result) {
                   exists = result;
                   has_loop.Quit();
                 }));
    has_loop.Run();
    EXPECT_FALSE(exists);

    TestPlatformServiceObserver observer_impl{base::DoNothing()};
    mojo::Receiver<h5vcc_platform_service::mojom::PlatformServiceObserver>
        observer_receiver(&observer_impl);
    mojo::Remote<h5vcc_platform_service::mojom::PlatformService> service;
    auto service_receiver = service.BindNewPipeAndPassReceiver();
    base::RunLoop disconnect_loop;
    service.set_disconnect_handler(disconnect_loop.QuitClosure());

    base::RunLoop open_loop;
    manager->Open("test.Service", observer_receiver.BindNewPipeAndPassRemote(),
                  std::move(service_receiver), open_loop.QuitClosure());
    open_loop.Run();
    disconnect_loop.Run();
    EXPECT_FALSE(service.is_connected());
  }
  histogram_tester.ExpectTotalCount("Cobalt.PlatformService.Has.DurationUs", 7);
  histogram_tester.ExpectUniqueSample("Cobalt.PlatformService.Open.Success",
                                      false, 7);

  // 2. If the extension becomes unavailable after Open(), Send() returns an
  // error and teardown skips Close() without crashing.
  h5vcc_platform_service::PlatformServiceImpl::SetPlatformServiceApiForTesting(
      &kFakeApi);
  TestPlatformServiceObserver observer_impl{base::DoNothing()};
  mojo::Receiver<h5vcc_platform_service::mojom::PlatformServiceObserver>
      observer_receiver(&observer_impl);
  mojo::Remote<h5vcc_platform_service::mojom::PlatformService> service;
  base::RunLoop open_loop;
  manager->Open("test.Service", observer_receiver.BindNewPipeAndPassRemote(),
                service.BindNewPipeAndPassReceiver(), open_loop.QuitClosure());
  open_loop.Run();
  EXPECT_TRUE(service.is_connected());

  h5vcc_platform_service::PlatformServiceImpl::SetPlatformServiceApiForTesting(
      &kNullSendApi);
  base::RunLoop send_loop;
  service->Send(std::vector<uint8_t>{1},
                base::BindLambdaForTesting(
                    [&](std::optional<mojo_base::BigBuffer> response,
                        const std::optional<std::string>& error) {
                      EXPECT_FALSE(response.has_value());
                      EXPECT_EQ(error, std::optional<std::string>(
                                           "Platform service extension not "
                                           "implemented"));
                      send_loop.Quit();
                    }));
  send_loop.Run();
  histogram_tester.ExpectUniqueSample(
      "Cobalt.PlatformService.Send.Status",
      h5vcc_platform_service::PlatformServiceSendStatus::
          kExtensionNotImplemented,
      1);

  h5vcc_platform_service::PlatformServiceImpl::SetPlatformServiceApiForTesting(
      &kNullCloseApi);
  web_contents_.reset();
  EXPECT_FALSE(state_.close_on_ui_thread);
}

#if !BUILDFLAG(COBALT_IS_RELEASE_BUILD)
TEST_F(CobaltContentBrowserClientTest, ConfigureProxyFromCommandLine) {
  // Default: no proxy switches leaves NetworkContextParams unchanged.
  {
    base::test::ScopedCommandLine scoped_command_line;
    auto params = network::mojom::NetworkContextParams::New();
    browser::ConfigureProxyFromCommandLineIfNeeded(params.get());
    EXPECT_FALSE(params->initial_proxy_config.has_value());
    EXPECT_FALSE(params->proxy_resolver_factory.is_valid());
  }

  // Invalid --proxy-pac-url is ignored.
  {
    base::test::ScopedCommandLine scoped_command_line;
    scoped_command_line.GetProcessCommandLine()->AppendSwitchASCII(
        browser::kProxyPacUrlSwitch, "not a valid url");
    auto params = network::mojom::NetworkContextParams::New();
    browser::ConfigureProxyFromCommandLineIfNeeded(params.get());
    EXPECT_FALSE(params->initial_proxy_config.has_value());
    EXPECT_FALSE(params->proxy_resolver_factory.is_valid());
  }

  // Valid --proxy-pac-url takes precedence over --proxy-server and binds the
  // in-process proxy resolver factory.
  {
    constexpr char kPacUrl[] = "http://localhost:10610/google/pac";
    base::test::ScopedCommandLine scoped_command_line;
    scoped_command_line.GetProcessCommandLine()->AppendSwitchASCII(
        browser::kProxyPacUrlSwitch, kPacUrl);
    scoped_command_line.GetProcessCommandLine()->AppendSwitchASCII(
        browser::kProxyServerSwitch, "localhost:8080");
    auto params = network::mojom::NetworkContextParams::New();
    browser::ConfigureProxyFromCommandLineIfNeeded(params.get());
    ASSERT_TRUE(params->initial_proxy_config.has_value());
    EXPECT_TRUE(params->initial_proxy_config->value().has_pac_url());
    EXPECT_EQ(params->initial_proxy_config->value().pac_url(), GURL(kPacUrl));
    EXPECT_TRUE(params->proxy_resolver_factory.is_valid());
    params->proxy_resolver_factory.reset();
    task_environment_.RunUntilIdle();
  }

  // Manual --proxy-server without --proxy-pac-url does not bind PAC resolver.
  {
    base::test::ScopedCommandLine scoped_command_line;
    scoped_command_line.GetProcessCommandLine()->AppendSwitchASCII(
        browser::kProxyServerSwitch, "localhost:8080");
    scoped_command_line.GetProcessCommandLine()->AppendSwitchASCII(
        browser::kProxyBypassListSwitch, "localhost");
    auto params = network::mojom::NetworkContextParams::New();
    browser::ConfigureProxyFromCommandLineIfNeeded(params.get());
    ASSERT_TRUE(params->initial_proxy_config.has_value());
    const net::ProxyConfig& config = params->initial_proxy_config->value();
    EXPECT_FALSE(config.has_pac_url());
    EXPECT_EQ(config.proxy_rules().type,
              net::ProxyConfig::ProxyRules::Type::PROXY_LIST);
    EXPECT_FALSE(config.proxy_rules().bypass_rules.rules().empty());
    EXPECT_FALSE(params->proxy_resolver_factory.is_valid());
  }
}

class CobaltContentBrowserClientProxyPacTest : public gin::V8Test {
 protected:
  struct FactoryClient
      : proxy_resolver::mojom::ProxyResolverFactoryRequestClient {
    void ReportResult(int32_t error) override { future.SetValue(error); }
    void Alert(const std::string&) override {}
    void OnError(int32_t, const std::string&) override {}
    void ResolveDns(
        const std::string&,
        net::ProxyResolveDnsOperation,
        const net::NetworkAnonymizationKey&,
        mojo::PendingRemote<proxy_resolver::mojom::HostResolverRequestClient>)
        override {}
    base::test::TestFuture<int32_t> future;
  };

  struct RequestClient : proxy_resolver::mojom::ProxyResolverRequestClient {
    void ReportResult(int32_t error, const net::ProxyInfo& info) override {
      future.SetValue(error, info);
    }
    void Alert(const std::string&) override {}
    void OnError(int32_t, const std::string&) override {}
    void ResolveDns(
        const std::string&,
        net::ProxyResolveDnsOperation,
        const net::NetworkAnonymizationKey&,
        mojo::PendingRemote<proxy_resolver::mojom::HostResolverRequestClient>)
        override {}
    base::test::TestFuture<int32_t, net::ProxyInfo> future;
  };
};

TEST_F(CobaltContentBrowserClientProxyPacTest,
       DefersUntilV8InitializedAndResolvesPacScript) {
  ASSERT_TRUE(gin::IsolateHolder::Initialized());

  base::test::ScopedCommandLine scoped_command_line;
  // Set --lang before SetRunRendererInProcess(true) so it does not query
  // GetContentClient()->browser()->GetApplicationLocale() in this unit test.
  scoped_command_line.GetProcessCommandLine()->AppendSwitchASCII("lang",
                                                                 "en-US");
  scoped_command_line.GetProcessCommandLine()->AppendSwitchASCII(
      browser::kProxyPacUrlSwitch, "http://localhost:10610/google/pac");

  const bool was_in_process =
      content::RenderProcessHost::run_renderer_in_process();
  content::RenderProcessHost::SetRunRendererInProcess(true);
  base::ScopedClosureRunner reset_in_process(base::BindOnce(
      &content::RenderProcessHost::SetRunRendererInProcess, was_in_process));

  auto params = network::mojom::NetworkContextParams::New();
  browser::ConfigureProxyFromCommandLineIfNeeded(params.get());
  ASSERT_TRUE(params->proxy_resolver_factory.is_valid());

  int v8_init_checks = 0;
  bool v8_ready = false;
  base::RunLoop deferred_loop;
  browser::SetIsV8InitializedForTesting(base::BindLambdaForTesting([&] {
    if (++v8_init_checks == 2) {
      deferred_loop.Quit();
    }
    return v8_ready && gin::IsolateHolder::Initialized();
  }));
  base::ScopedClosureRunner reset_v8_override(
      base::BindOnce(&browser::SetIsV8InitializedForTesting,
                     base::RepeatingCallback<bool()>()));

  mojo::Remote<proxy_resolver::mojom::ProxyResolverFactory> factory(
      std::move(params->proxy_resolver_factory));
  mojo::Remote<proxy_resolver::mojom::ProxyResolver> resolver;

  constexpr char kPacScript[] = R"js(
    function FindProxyForURL(url, host) {
      if (host === 'localhost') return 'DIRECT';
      return 'PROXY localhost:11849; DIRECT';
    }
  )js";
  FactoryClient factory_client;
  mojo::Receiver<proxy_resolver::mojom::ProxyResolverFactoryRequestClient>
      factory_client_receiver(&factory_client);
  factory->CreateResolver(kPacScript, resolver.BindNewPipeAndPassReceiver(),
                          factory_client_receiver.BindNewPipeAndPassRemote());

  // Verify CreateResolver defers and retries across the 10ms delay while V8 is
  // not yet initialized in --single-process mode.
  deferred_loop.Run();
  EXPECT_GE(v8_init_checks, 2);
  EXPECT_FALSE(factory_client.future.IsReady());

  // Once V8 is initialized, the next delayed retry proceeds and creates the
  // resolver without re-initializing V8.
  v8_ready = true;
  ASSERT_EQ(factory_client.future.Get(), net::OK);

  {
    RequestClient client;
    mojo::Receiver<proxy_resolver::mojom::ProxyResolverRequestClient> receiver(
        &client);
    resolver->GetProxyForUrl(GURL("https://www.youtube.com/tv"),
                             net::NetworkAnonymizationKey(),
                             receiver.BindNewPipeAndPassRemote());
    ASSERT_EQ(client.future.Get<0>(), net::OK);
    EXPECT_EQ(client.future.Get<1>().ToPacString(),
              "PROXY localhost:11849;DIRECT");
  }

  {
    RequestClient client;
    mojo::Receiver<proxy_resolver::mojom::ProxyResolverRequestClient> receiver(
        &client);
    resolver->GetProxyForUrl(GURL("http://localhost:58525/"),
                             net::NetworkAnonymizationKey(),
                             receiver.BindNewPipeAndPassRemote());
    ASSERT_EQ(client.future.Get<0>(), net::OK);
    EXPECT_TRUE(client.future.Get<1>().is_direct());
  }
}

TEST_F(CobaltContentBrowserClientProxyPacTest,
       DeferralStopsOnTimeoutAndClientDisconnect) {
  base::test::ScopedCommandLine scoped_command_line;
  scoped_command_line.GetProcessCommandLine()->AppendSwitchASCII("lang",
                                                                 "en-US");
  scoped_command_line.GetProcessCommandLine()->AppendSwitchASCII(
      browser::kProxyPacUrlSwitch, "http://localhost:10610/google/pac");

  const bool was_in_process =
      content::RenderProcessHost::run_renderer_in_process();
  content::RenderProcessHost::SetRunRendererInProcess(true);
  base::ScopedClosureRunner reset_in_process(base::BindOnce(
      &content::RenderProcessHost::SetRunRendererInProcess, was_in_process));

  auto params = network::mojom::NetworkContextParams::New();
  browser::ConfigureProxyFromCommandLineIfNeeded(params.get());
  ASSERT_TRUE(params->proxy_resolver_factory.is_valid());

  mojo::Remote<proxy_resolver::mojom::ProxyResolverFactory> factory(
      std::move(params->proxy_resolver_factory));

  // 1. Times out with ERR_TIMED_OUT when V8 never initializes.
  {
    int v8_init_checks = 0;
    browser::SetIsV8InitializedForTesting(base::BindLambdaForTesting([&] {
      ++v8_init_checks;
      return false;
    }));
    browser::SetV8InitWaitTimeoutForTesting(base::Milliseconds(25));
    base::ScopedClosureRunner reset_overrides(base::BindLambdaForTesting([] {
      browser::SetIsV8InitializedForTesting(base::RepeatingCallback<bool()>());
      browser::SetV8InitWaitTimeoutForTesting(std::nullopt);
    }));

    mojo::Remote<proxy_resolver::mojom::ProxyResolver> resolver;
    FactoryClient factory_client;
    mojo::Receiver<proxy_resolver::mojom::ProxyResolverFactoryRequestClient>
        factory_client_receiver(&factory_client);
    factory->CreateResolver("function FindProxyForURL() { return 'DIRECT'; }",
                            resolver.BindNewPipeAndPassReceiver(),
                            factory_client_receiver.BindNewPipeAndPassRemote());

    EXPECT_EQ(factory_client.future.Get(), net::ERR_TIMED_OUT);
    EXPECT_GE(v8_init_checks, 2);
  }

  // 2. Stops polling when the request client disconnects while waiting.
  {
    int v8_init_checks = 0;
    base::RunLoop first_check_loop;
    browser::SetIsV8InitializedForTesting(base::BindLambdaForTesting([&] {
      if (++v8_init_checks == 1) {
        first_check_loop.Quit();
      }
      return false;
    }));
    base::ScopedClosureRunner reset_override(
        base::BindOnce(&browser::SetIsV8InitializedForTesting,
                       base::RepeatingCallback<bool()>()));

    mojo::Remote<proxy_resolver::mojom::ProxyResolver> resolver;
    FactoryClient factory_client;
    mojo::Receiver<proxy_resolver::mojom::ProxyResolverFactoryRequestClient>
        factory_client_receiver(&factory_client);
    factory->CreateResolver("function FindProxyForURL() { return 'DIRECT'; }",
                            resolver.BindNewPipeAndPassReceiver(),
                            factory_client_receiver.BindNewPipeAndPassRemote());
    first_check_loop.Run();
    ASSERT_EQ(v8_init_checks, 1);

    // Drop the client before the 10ms retry fires; subsequent ticks must not
    // keep polling V8 initialization.
    factory_client_receiver.reset();
    base::RunLoop wait_loop;
    base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
        FROM_HERE, wait_loop.QuitClosure(), base::Milliseconds(25));
    wait_loop.Run();
    EXPECT_EQ(v8_init_checks, 1);
  }
}
#endif  // !BUILDFLAG(COBALT_IS_RELEASE_BUILD)

TEST(CobaltAfterStartupTaskTest,
     DefaultDisabledPostsImmediatelyAndReportsStartupComplete) {
  base::test::TaskEnvironment task_environment{
      base::test::TaskEnvironment::TimeSource::MOCK_TIME};
  base::test::ScopedFeatureList feature_list;
  feature_list.InitAndDisableFeature(features::kCobaltDeferAfterStartupTasks);

  CobaltContentBrowserClient client(/*startup_timestamp=*/absl::nullopt,
                                    /*deep_link=*/"",
                                    /*is_visible=*/true);
  EXPECT_TRUE(client.IsBrowserStartupComplete());

  bool ran = false;
  client.PostAfterStartupTask(
      FROM_HERE, base::SequencedTaskRunner::GetCurrentDefault(),
      base::BindLambdaForTesting([&]() { ran = true; }));
  task_environment.RunUntilIdle();
  EXPECT_TRUE(ran);
}

TEST(CobaltAfterStartupTaskTest,
     EnabledQueuesTasksAcrossThreadsUntilOnMainReadyInFifoOrder) {
  base::test::TaskEnvironment task_environment{
      base::test::TaskEnvironment::TimeSource::MOCK_TIME};
  base::test::ScopedFeatureList feature_list;
  feature_list.InitAndEnableFeature(features::kCobaltDeferAfterStartupTasks);

  CobaltContentBrowserClient client(/*startup_timestamp=*/absl::nullopt,
                                    /*deep_link=*/"",
                                    /*is_visible=*/true);
  EXPECT_FALSE(client.IsBrowserStartupComplete());

  std::vector<int> execution_order;
  auto main_runner = base::SequencedTaskRunner::GetCurrentDefault();

  client.PostAfterStartupTask(
      FROM_HERE, main_runner,
      base::BindLambdaForTesting([&]() { execution_order.push_back(1); }));

  // Post a second after-startup task from a background ThreadPool worker to
  // verify cross-thread queuing safety.
  base::WaitableEvent worker_queued;
  base::ThreadPool::PostTask(FROM_HERE, base::BindLambdaForTesting([&]() {
                               EXPECT_FALSE(client.IsBrowserStartupComplete());
                               client.PostAfterStartupTask(
                                   FROM_HERE, main_runner,
                                   base::BindLambdaForTesting([&]() {
                                     execution_order.push_back(2);
                                   }));
                               worker_queued.Signal();
                             }));
  worker_queued.Wait();

  task_environment.RunUntilIdle();
  EXPECT_TRUE(execution_order.empty());
  EXPECT_FALSE(client.IsBrowserStartupComplete());

  // Signal WebApp readiness (`h5vcc.system.notifyMainReady()`).
  client.OnBrowserStartupComplete();
  EXPECT_TRUE(client.IsBrowserStartupComplete());
  task_environment.RunUntilIdle();
  EXPECT_EQ(execution_order, (std::vector<int>{1, 2}));

  // Subsequent PostAfterStartupTask calls post immediately without re-queuing.
  client.PostAfterStartupTask(
      FROM_HERE, main_runner,
      base::BindLambdaForTesting([&]() { execution_order.push_back(3); }));
  task_environment.RunUntilIdle();
  EXPECT_EQ(execution_order, (std::vector<int>{1, 2, 3}));
}

TEST(CobaltAfterStartupTaskTest,
     FailsafeTimerReleasesFenceBeforeTenSecondMetricsAndClampsUpperBound) {
  base::test::TaskEnvironment task_environment{
      base::test::TaskEnvironment::TimeSource::MOCK_TIME};
  // Configure an oversized 30s parameter to verify clamping to 9500ms (< 10s
  // CobaltStorageMetricsHelper delay).
  base::test::ScopedFeatureList feature_list;
  feature_list.InitAndEnableFeatureWithParameters(
      features::kCobaltDeferAfterStartupTasks,
      {{features::kCobaltDeferAfterStartupTasksFailsafeDelay.name, "30s"}});

  CobaltContentBrowserClient client(/*startup_timestamp=*/absl::nullopt,
                                    /*deep_link=*/"",
                                    /*is_visible=*/true);
  client.StartAfterStartupTaskFailsafeTimer();

  bool ran = false;
  client.PostAfterStartupTask(
      FROM_HERE, base::SequencedTaskRunner::GetCurrentDefault(),
      base::BindLambdaForTesting([&]() { ran = true; }));

  task_environment.FastForwardBy(base::Milliseconds(9499));
  EXPECT_FALSE(client.IsBrowserStartupComplete());
  EXPECT_FALSE(ran);

  task_environment.FastForwardBy(base::Milliseconds(1));
  EXPECT_TRUE(client.IsBrowserStartupComplete());
  EXPECT_TRUE(ran);
}

TEST(CobaltAfterStartupTaskTest,
     SetBrowserStartupIsCompleteForTestingReleases) {
  base::test::TaskEnvironment task_environment;
  base::test::ScopedFeatureList feature_list;
  feature_list.InitAndEnableFeature(features::kCobaltDeferAfterStartupTasks);

  CobaltContentBrowserClient client(/*startup_timestamp=*/absl::nullopt,
                                    /*deep_link=*/"",
                                    /*is_visible=*/true);
  bool ran = false;
  client.PostAfterStartupTask(
      FROM_HERE, base::SequencedTaskRunner::GetCurrentDefault(),
      base::BindLambdaForTesting([&]() { ran = true; }));
  task_environment.RunUntilIdle();
  EXPECT_FALSE(ran);

  client.SetBrowserStartupIsCompleteForTesting();
  EXPECT_TRUE(client.IsBrowserStartupComplete());
  task_environment.RunUntilIdle();
  EXPECT_TRUE(ran);
}

TEST(CobaltAfterStartupTaskTest,
     CancelDeferredAfterStartupTasksDiscardsWithoutRunning) {
  base::test::TaskEnvironment task_environment{
      base::test::TaskEnvironment::TimeSource::MOCK_TIME};
  base::test::ScopedFeatureList feature_list;
  feature_list.InitAndEnableFeature(features::kCobaltDeferAfterStartupTasks);

  CobaltContentBrowserClient client(/*startup_timestamp=*/absl::nullopt,
                                    /*deep_link=*/"",
                                    /*is_visible=*/true);
  client.StartAfterStartupTaskFailsafeTimer();

  bool main_ran = false;
  bool worker_ran = false;
  client.PostAfterStartupTask(
      FROM_HERE, base::SequencedTaskRunner::GetCurrentDefault(),
      base::BindLambdaForTesting([&]() { main_ran = true; }));
  scoped_refptr<base::SequencedTaskRunner> worker_runner =
      base::ThreadPool::CreateSequencedTaskRunner({});
  client.PostAfterStartupTask(
      FROM_HERE, worker_runner,
      base::BindLambdaForTesting([&]() { worker_ran = true; }));

  // Simulate early browser shutdown before `notifyMainReady()` or the failsafe
  // timer fires: queued startup tasks must be discarded without executing.
  client.CancelDeferredAfterStartupTasks();
  EXPECT_TRUE(client.IsBrowserStartupComplete());

  task_environment.FastForwardBy(base::Seconds(10));
  EXPECT_FALSE(main_ran);
  EXPECT_FALSE(worker_ran);
}

TEST(CobaltAfterStartupTaskTest,
     HoldThreadPoolBestEffortFenceHaltsWorkerTasksUntilStartupComplete) {
  base::test::TaskEnvironment task_environment;
  base::test::ScopedFeatureList feature_list;
  feature_list.InitAndEnableFeature(features::kCobaltDeferAfterStartupTasks);

  CobaltContentBrowserClient client(/*startup_timestamp=*/absl::nullopt,
                                    /*deep_link=*/"",
                                    /*is_visible=*/true);
  client.HoldThreadPoolBestEffortFenceIfDeferred();

  std::atomic<bool> best_effort_ran{false};
  base::ThreadPool::PostTask(
      FROM_HERE, {base::TaskPriority::BEST_EFFORT},
      base::BindLambdaForTesting(
          [&]() { best_effort_ran.store(true, std::memory_order_release); }));

  // `USER_VISIBLE` worker tasks must continue running unblocked while
  // `BEST_EFFORT` tasks remain held behind the startup fence.
  base::WaitableEvent user_visible_ran;
  base::ThreadPool::PostTask(
      FROM_HERE, {base::TaskPriority::USER_VISIBLE},
      base::BindLambdaForTesting([&]() { user_visible_ran.Signal(); }));
  user_visible_ran.Wait();
  EXPECT_FALSE(best_effort_ran.load(std::memory_order_acquire));

  client.OnBrowserStartupComplete();
  task_environment.RunUntilIdle();
  EXPECT_TRUE(best_effort_ran.load(std::memory_order_acquire));
}

TEST(CobaltAfterStartupTaskTest,
     HoldThreadPoolBestEffortFenceReleasesOnFailsafeBeforeTenSecondMetrics) {
  base::test::TaskEnvironment task_environment{
      base::test::TaskEnvironment::TimeSource::MOCK_TIME};
  base::test::ScopedFeatureList feature_list;
  feature_list.InitAndEnableFeature(features::kCobaltDeferAfterStartupTasks);

  CobaltContentBrowserClient client(/*startup_timestamp=*/absl::nullopt,
                                    /*deep_link=*/"",
                                    /*is_visible=*/true);
  client.HoldThreadPoolBestEffortFenceIfDeferred();
  client.StartAfterStartupTaskFailsafeTimer();

  // Models `ScheduleCobaltStorageMetricsRecording()` (+10s `BEST_EFFORT`
  // `ThreadPool` delayed task) on a page that never calls `notifyMainReady()`.
  bool ten_second_metrics_ran = false;
  base::ThreadPool::PostDelayedTask(
      FROM_HERE, {base::TaskPriority::BEST_EFFORT},
      base::BindLambdaForTesting([&]() { ten_second_metrics_ran = true; }),
      base::Seconds(10));

  task_environment.FastForwardBy(base::Milliseconds(8500));
  EXPECT_TRUE(client.IsBrowserStartupComplete());
  EXPECT_FALSE(ten_second_metrics_ran);

  task_environment.FastForwardBy(base::Milliseconds(1500));
  EXPECT_TRUE(ten_second_metrics_ran);
}

void WaitForPmaBackgroundRunner(
    scoped_refptr<base::SequencedTaskRunner> runner) {
  base::RunLoop run_loop;
  runner->PostTaskAndReply(FROM_HERE, base::DoNothing(),
                           run_loop.QuitClosure());
  run_loop.Run();
}

TEST(CobaltStabilityPmaClientTest, HiddenPreloadStartsPausedUntilResumed) {
  base::test::TaskEnvironment task_environment{
      base::test::TaskEnvironment::TimeSource::MOCK_TIME};
  base::ScopedTempDir temp_dir;
  ASSERT_TRUE(temp_dir.CreateUniqueTempDir());
  base::FilePath pma_file = temp_dir.GetPath().AppendASCII("preload.pma");
  base::GlobalHistogramAllocator::CreateWithLocalMemory(
      128 * 1024, 1, "BrowserStabilityMetrics");
  base::GlobalHistogramAllocator::Get()->SetPersistentLocation(pma_file);

  CobaltContentBrowserClient client(/*startup_timestamp=*/absl::nullopt,
                                    /*deep_link=*/"", /*is_visible=*/false);
  StabilityPmaFlushController* controller =
      client.InitStabilityPmaFlushController();
  ASSERT_NE(controller, nullptr);
  EXPECT_EQ(client.stability_pma_flush_controller(), controller);
  scoped_refptr<base::SequencedTaskRunner> bg_runner =
      controller->background_task_runner();

  controller->OnMetricsLogCloseStarted();
  controller->OnMetricsLogClosed(base::Minutes(5));
  task_environment.FastForwardBy(base::Minutes(10));
  WaitForPmaBackgroundRunner(bg_runner);
  EXPECT_FALSE(base::PathExists(pma_file));

  client.ResumeStabilityPmaFlushTimer();
  task_environment.FastForwardBy(base::Seconds(149));
  WaitForPmaBackgroundRunner(bg_runner);
  EXPECT_FALSE(base::PathExists(pma_file));
  task_environment.FastForwardBy(base::Seconds(1));
  WaitForPmaBackgroundRunner(bg_runner);
  EXPECT_TRUE(base::PathExists(pma_file));

  client.DestroyStabilityPmaFlushController();
  EXPECT_EQ(client.stability_pma_flush_controller(), nullptr);
  WaitForPmaBackgroundRunner(bg_runner);
  base::GlobalHistogramAllocator::ReleaseForTesting();
}

TEST(CobaltStabilityPmaClientTest,
     PauseBeforeAndAfterInitUpdatesControllerState) {
  base::test::TaskEnvironment task_environment{
      base::test::TaskEnvironment::TimeSource::MOCK_TIME};
  base::ScopedTempDir temp_dir;
  ASSERT_TRUE(temp_dir.CreateUniqueTempDir());
  base::FilePath pma_file = temp_dir.GetPath().AppendASCII("pause.pma");
  base::GlobalHistogramAllocator::CreateWithLocalMemory(
      128 * 1024, 1, "BrowserStabilityMetrics");
  base::GlobalHistogramAllocator::Get()->SetPersistentLocation(pma_file);

  CobaltContentBrowserClient client(/*startup_timestamp=*/absl::nullopt,
                                    /*deep_link=*/"", /*is_visible=*/true);
  // Pausing before controller initialization must carry paused state forward.
  client.FlushCookiesAndLocalStorageOnPause();
  StabilityPmaFlushController* controller =
      client.InitStabilityPmaFlushController();
  ASSERT_NE(controller, nullptr);
  scoped_refptr<base::SequencedTaskRunner> bg_runner =
      controller->background_task_runner();

  controller->OnMetricsLogCloseStarted();
  controller->OnMetricsLogClosed(base::Minutes(5));
  task_environment.FastForwardBy(base::Minutes(10));
  WaitForPmaBackgroundRunner(bg_runner);
  EXPECT_FALSE(base::PathExists(pma_file));

  // Focusing clears paused state and arms the midpoint timer (150 s).
  client.DispatchFocus();
  task_environment.FastForwardBy(base::Seconds(100));
  WaitForPmaBackgroundRunner(bg_runner);
  EXPECT_FALSE(base::PathExists(pma_file));

  // Pausing after init stops the pending midpoint timer and queues a flush once
  // cookie flushing completes (synchronous here with no StoragePartition).
  client.FlushCookiesAndLocalStorageOnPause();
  WaitForPmaBackgroundRunner(bg_runner);
  EXPECT_TRUE(base::PathExists(pma_file));
  ASSERT_TRUE(base::DeleteFile(pma_file));

  // Wait past the old midpoint deadline while paused to verify it was stopped.
  task_environment.FastForwardBy(base::Minutes(10));
  WaitForPmaBackgroundRunner(bg_runner);
  EXPECT_FALSE(base::PathExists(pma_file));

  client.DestroyStabilityPmaFlushController();
  EXPECT_EQ(client.stability_pma_flush_controller(), nullptr);
  WaitForPmaBackgroundRunner(bg_runner);
  base::GlobalHistogramAllocator::ReleaseForTesting();
}

#if BUILDFLAG(FIELDTRIAL_TESTING_ENABLED)
class CobaltContentBrowserClientFieldTrialConfigTest
    : public CobaltContentBrowserClientTest {
 protected:
  void SetUp() override {
    CobaltContentBrowserClientTest::SetUp();
    ResetGlobalState();
  }

  void TearDown() override {
    ResetGlobalState();
    CobaltContentBrowserClientTest::TearDown();
  }

  void ResetGlobalState() {
    auto* global_features = GlobalFeatures::GetInstance();
    ASSERT_NE(global_features, nullptr);
    global_features->experiment_config()->ClearPref(kExperimentConfigFeatures);
    global_features->experiment_config()->ClearPref(
        kExperimentConfigFeatureParams);
    global_features->experiment_config()->ClearPref(
        kExperimentConfigActiveConfigData);
    global_features->InitializeActiveConfigData(
        ExperimentConfigType::kEmptyConfig);
    global_features->experiment_config_manager()->ResetForTesting();
    base::FieldTrialParamAssociator::GetInstance()->ClearAllParamsForTesting();
  }

  void PopulateCachedExperimentConfig() {
    auto* experiment_config =
        GlobalFeatures::GetInstance()->experiment_config();
    base::DictValue feature_map;
    feature_map.Set(features::kTestFinchFeature.name, true);
    experiment_config->SetDict(kExperimentConfigFeatures,
                               std::move(feature_map));
    base::DictValue param_map;
    param_map.Set(features::kTestFinchFeatureParam.name, "CachedConfigValue");
    experiment_config->SetDict(kExperimentConfigFeatureParams,
                               std::move(param_map));
    experiment_config->SetString(kExperimentConfigActiveConfigData,
                                 "cached_active_config_data");
  }

  base::test::ScopedCommandLine scoped_command_line_;
  CobaltContentBrowserClient client_{/*startup_timestamp=*/std::nullopt,
                                     /*deep_link=*/""};
};

TEST_F(CobaltContentBrowserClientFieldTrialConfigTest,
       SetUpCobaltFeaturesAndParamsAppliesFieldTrialTestingConfig) {
  scoped_command_line_.GetProcessCommandLine()->AppendSwitch(
      variations::switches::kEnableFieldTrialTestingConfig);
  PopulateCachedExperimentConfig();

  base::HistogramTester histogram_tester;
  auto feature_list = std::make_unique<base::FeatureList>();
  client_.SetUpCobaltFeaturesAndParams(feature_list.get());

  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitWithFeatureList(std::move(feature_list));

  auto* global_features = GlobalFeatures::GetInstance();
  EXPECT_TRUE(global_features->active_config_data().empty());
  EXPECT_TRUE(base::FeatureList::IsEnabled(features::kTestFinchFeature));
  EXPECT_EQ(features::kTestFinchFeatureParam.Get(), "1");
  EXPECT_EQ(
      global_features->experiment_config_manager()->GetExperimentConfigType(),
      ExperimentConfigType::kEmptyConfig);
  global_features->experiment_config_manager()->StoreSafeConfig();
  EXPECT_FALSE(global_features->experiment_config_manager()
                   ->has_called_store_safe_config_for_testing());
  histogram_tester.ExpectUniqueSample(
      "Cobalt.Finch.ConfigOutcome",
      static_cast<int>(FinchConfigOutcome::kFieldTrialTestingConfig), 1);
}

TEST_F(CobaltContentBrowserClientFieldTrialConfigTest,
       SetUpCobaltFeaturesAndParamsDisableFieldTrialTestingConfigUsesCache) {
  scoped_command_line_.GetProcessCommandLine()->AppendSwitch(
      variations::switches::kDisableFieldTrialTestingConfig);
  PopulateCachedExperimentConfig();

  base::HistogramTester histogram_tester;
  auto feature_list = std::make_unique<base::FeatureList>();
  client_.SetUpCobaltFeaturesAndParams(feature_list.get());

  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitWithFeatureList(std::move(feature_list));

  auto* global_features = GlobalFeatures::GetInstance();
  EXPECT_EQ(
      global_features->experiment_config_manager()->GetExperimentConfigType(),
      ExperimentConfigType::kRegularConfig);
  EXPECT_EQ(global_features->active_config_data(), "cached_active_config_data");
  EXPECT_TRUE(base::FeatureList::IsEnabled(features::kTestFinchFeature));
  EXPECT_EQ(features::kTestFinchFeatureParam.Get(), "CachedConfigValue");
  histogram_tester.ExpectUniqueSample(
      "Cobalt.Finch.ConfigOutcome",
      static_cast<int>(FinchConfigOutcome::kRegularConfig), 1);
}

TEST_F(CobaltContentBrowserClientFieldTrialConfigTest,
       SetUpCobaltFeaturesAndParamsDefaultBehaviorWithoutSwitches) {
  PopulateCachedExperimentConfig();

  base::HistogramTester histogram_tester;
  auto feature_list = std::make_unique<base::FeatureList>();
  client_.SetUpCobaltFeaturesAndParams(feature_list.get());

  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitWithFeatureList(std::move(feature_list));

  auto* global_features = GlobalFeatures::GetInstance();
  EXPECT_TRUE(base::FeatureList::IsEnabled(features::kTestFinchFeature));
#if defined(OFFICIAL_BUILD)
  // Official builds only apply the testing config when explicitly enabled, so
  // the cached experiment config is used.
  EXPECT_EQ(
      global_features->experiment_config_manager()->GetExperimentConfigType(),
      ExperimentConfigType::kRegularConfig);
  EXPECT_EQ(global_features->active_config_data(), "cached_active_config_data");
  EXPECT_EQ(features::kTestFinchFeatureParam.Get(), "CachedConfigValue");
  histogram_tester.ExpectUniqueSample(
      "Cobalt.Finch.ConfigOutcome",
      static_cast<int>(FinchConfigOutcome::kRegularConfig), 1);
#else
  // Non-official builds apply the testing config by default.
  EXPECT_TRUE(global_features->active_config_data().empty());
  EXPECT_EQ(features::kTestFinchFeatureParam.Get(), "1");
  histogram_tester.ExpectUniqueSample(
      "Cobalt.Finch.ConfigOutcome",
      static_cast<int>(FinchConfigOutcome::kFieldTrialTestingConfig), 1);
#endif  // defined(OFFICIAL_BUILD)
}

TEST_F(CobaltContentBrowserClientFieldTrialConfigTest,
       SetUpCobaltFeaturesAndParamsRespectsFeatureOverridePrecedence) {
  scoped_command_line_.GetProcessCommandLine()->AppendSwitch(
      variations::switches::kEnableFieldTrialTestingConfig);

  // 1. Command-line overrides (1st) should take precedence over extra feature
  // overrides (2nd) and FieldTrialTestingConfig (3rd).
  {
    auto feature_list = std::make_unique<base::FeatureList>();
    feature_list->InitFromCommandLine(
        /*enable_features=*/"",
        /*disable_features=*/features::kTestFinchFeature.name);
    feature_list->RegisterExtraFeatureOverrides(
        {{std::cref(features::kTestFinchFeature),
          base::FeatureList::OVERRIDE_ENABLE_FEATURE}});
    client_.SetUpCobaltFeaturesAndParams(feature_list.get());

    base::test::ScopedFeatureList scoped_feature_list;
    scoped_feature_list.InitWithFeatureList(std::move(feature_list));

    EXPECT_FALSE(base::FeatureList::IsEnabled(features::kTestFinchFeature));
    EXPECT_EQ(features::kTestFinchFeatureParam.Get(), "");
  }

  ResetGlobalState();

  // 2. Extra feature overrides (2nd) should take precedence over
  // FieldTrialTestingConfig (3rd).
  {
    auto feature_list = std::make_unique<base::FeatureList>();
    feature_list->InitFromCommandLine(/*enable_features=*/"",
                                      /*disable_features=*/"");
    feature_list->RegisterExtraFeatureOverrides(
        {{std::cref(features::kTestFinchFeature),
          base::FeatureList::OVERRIDE_DISABLE_FEATURE}});
    client_.SetUpCobaltFeaturesAndParams(feature_list.get());

    base::test::ScopedFeatureList scoped_feature_list;
    scoped_feature_list.InitWithFeatureList(std::move(feature_list));

    EXPECT_FALSE(base::FeatureList::IsEnabled(features::kTestFinchFeature));
    EXPECT_EQ(features::kTestFinchFeatureParam.Get(), "");
  }
}
#endif  // BUILDFLAG(FIELDTRIAL_TESTING_ENABLED)
}  // namespace
}  // namespace cobalt
