// Copyright 2024 The Cobalt Authors. All Rights Reserved.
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
#include <string>
#include <utility>

#include "base/base_switches.h"
#include "base/command_line.h"
#include "base/debug/dump_without_crashing.h"
#include "base/feature_list.h"
#include "base/features.h"
#include "base/files/file_path.h"
#include "base/functional/bind.h"
#include "base/functional/callback.h"
#include "base/hash/hash.h"
#include "base/i18n/rtl.h"
#include "base/memory/raw_ptr.h"
#include "base/metrics/field_trial_params.h"
#include "base/metrics/histogram_functions.h"
#include "base/metrics/histogram_macros.h"
#include "base/no_destructor.h"
#include "base/numerics/safe_conversions.h"
#include "base/path_service.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_split.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/thread_pool.h"
#include "base/threading/scoped_blocking_call.h"
#include "base/time/time.h"
#include "base/timer/elapsed_timer.h"
#include "base/trace_event/trace_event.h"
#include "cobalt/browser/client_hint_headers/cobalt_header_value_provider.h"
#include "cobalt/browser/cobalt_browser_interface_binders.h"
#include "cobalt/browser/cobalt_browser_main_parts.h"
#include "cobalt/browser/cobalt_secure_navigation_throttle.h"
#include "cobalt/browser/cobalt_web_contents_observer.h"
#include "cobalt/browser/command_line_logger.h"
#include "cobalt/browser/constants/cobalt_experiment_names.h"
#include "cobalt/browser/features.h"
#include "cobalt/browser/global_features.h"
#include "cobalt/browser/h5vcc_settings_impl.h"
#include "cobalt/browser/lifecycle/cobalt_lifecycle_manager.h"
#include "cobalt/browser/metrics/cobalt_metrics_services_manager_client.h"
#include "cobalt/browser/metrics/cobalt_stability_metrics_helper.h"
#include "cobalt/browser/mojom/h5vcc_settings.mojom.h"
#include "cobalt/browser/page_load_metrics/cobalt_page_load_metrics_initialize.h"
#include "cobalt/browser/switches.h"
#include "cobalt/browser/user_agent/user_agent_platform_info.h"
#include "cobalt/build/configs/buildflags.h"
#include "cobalt/common/features/starboard_features_initialization.h"
#include "cobalt/common/page_load_metrics/features.h"
#include "cobalt/media/service/platform_window_provider_service.h"
#include "cobalt/shell/browser/shell.h"
#include "cobalt/shell/common/shell_paths.h"
#include "cobalt/shell/common/shell_switches.h"
#include "cobalt/shell/common/url_constants.h"
#include "cobalt/version.h"
#include "components/embedder_support/user_agent_utils.h"
#include "components/metrics/metrics_state_manager.h"
#include "components/metrics_services_manager/metrics_services_manager.h"
#include "components/page_load_metrics/browser/metrics_navigation_throttle.h"
#include "components/page_load_metrics/browser/metrics_web_contents_observer.h"
#include "components/page_load_metrics/common/page_load_metrics.mojom.h"
#include "components/prefs/pref_registry_simple.h"
#include "components/prefs/pref_service.h"
#include "components/prefs/pref_service_factory.h"
#include "components/variations/pref_names.h"
#include "components/variations/service/buildflags.h"
#include "components/variations/service/variations_service.h"
#include "components/variations/variations_switches.h"
#include "content/public/browser/browser_task_traits.h"
#include "content/public/browser/browser_thread.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/overlay_window.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/render_process_host.h"
#include "content/public/browser/render_view_host.h"
#include "content/public/browser/render_widget_host.h"
#include "content/public/browser/storage_partition.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_contents_observer.h"
#include "content/public/common/content_constants.h"
#include "content/public/common/content_switch_dependent_feature_overrides.h"
#include "gpu/config/gpu_finch_features.h"
#include "gpu/config/gpu_switches.h"
#include "mojo/public/cpp/bindings/self_owned_receiver.h"
#include "net/ssl/ssl_cipher_suite_names.h"
#include "services/network/public/cpp/features.h"
#include "services/network/public/mojom/network_context.mojom.h"
#include "services/network/public/mojom/ssl_config.mojom.h"
#include "services/service_manager/public/cpp/binder_registry.h"
#include "starboard/configuration_constants.h"
#include "storage/browser/quota/quota_device_info_helper.h"
#include "storage/browser/quota/quota_features.h"
#include "storage/browser/quota/quota_settings.h"
#include "third_party/blink/public/common/associated_interfaces/associated_interface_registry.h"
#include "third_party/blink/public/common/web_preferences/web_preferences.h"
#include "third_party/blink/public/mojom/v8_cache_options.mojom-shared.h"
#include "third_party/boringssl/src/include/openssl/ssl.h"

#if BUILDFLAG(FIELDTRIAL_TESTING_ENABLED)
#include "base/functional/callback_helpers.h"
#include "components/variations/client_filterable_state.h"
#include "components/variations/field_trial_config/field_trial_util.h"
#include "components/variations/proto/study.pb.h"
#endif  // BUILDFLAG(FIELDTRIAL_TESTING_ENABLED)

#if BUILDFLAG(IS_STARBOARD)
#include "cobalt/browser/h5vcc_system/h5vcc_system_impl_base.h"
#include "cobalt/browser/media_session/media_session_extension_bridge.h"
#endif

#if BUILDFLAG(USE_EVERGREEN)
#include "cobalt/updater/updater_module.h"  //nogncheck
#include "starboard/extension/installation_manager.h"
#include "starboard/system.h"
#endif  // BUILDFLAG(USE_EVERGREEN)

#if BUILDFLAG(IS_ANDROID)
#include "base/android/locale_utils.h"
#include "cobalt/android/browser_jni_headers/CobaltContentBrowserClient_jni.h"
#endif  // BUILDFLAG(IS_ANDROID)

#if !BUILDFLAG(IS_ANDROIDTV)
#if BUILDFLAG(IS_STARBOARD)
#include "starboard/extension/crash_handler.h"
#include "starboard/system.h"
#elif BUILDFLAG(IS_IOS_TVOS)
#include "cobalt/browser/cobalt_crash_annotations.h"  // nogncheck
#endif                                                // BUILDFLAG(IS_STARBOARD)
#endif  // !BUILDFLAG(IS_ANDROIDTV)

#if !BUILDFLAG(COBALT_IS_RELEASE_BUILD)
#include "cobalt/browser/proxy_server_support.h"
#endif

namespace cobalt {

namespace {

constexpr base::FilePath::CharType kCacheDirname[] = FILE_PATH_LITERAL("Cache");
constexpr base::FilePath::CharType kCookieFilename[] =
    FILE_PATH_LITERAL("Cookies");
constexpr base::FilePath::CharType kNetworkDataDirname[] =
    FILE_PATH_LITERAL("Network");
constexpr base::FilePath::CharType kNetworkPersistentStateFilename[] =
    FILE_PATH_LITERAL("Network Persistent State");
constexpr base::FilePath::CharType kTransportSecurityPersisterFilename[] =
    FILE_PATH_LITERAL("TransportSecurity");

constexpr int kMiB = 1024 * 1024;

// Default DIR_CACHE quota budgets on non-Android platforms (summing to 24 MiB:
// 9 MiB HTTP + 5 MiB JS + 1 MiB Wasm + 6 MiB CacheStorage + 2 MiB GPU + 1 MiB
// headroom). See ResolveCacheQuotas().
constexpr uint32_t kDefaultHttpCacheBytes = 9u * kMiB;
constexpr int kMinHttpCacheQuotaBytes = 1 * kMiB;
constexpr int kMaxHttpCacheQuotaBytes = 1024 * kMiB;
constexpr uint32_t kGeneratedCodeCacheBytes = 5u * kMiB;
constexpr int kMinCodeCacheQuotaBytes = 1 * kMiB;
constexpr int kMaxCodeCacheQuotaBytes = 1024 * kMiB;
constexpr uint32_t kPreloadGrShaderDiskCacheBytes = 2u * kMiB;
// Directory headroom for index files, persistent metrics, and metadata
// (matching Cobalt 25's 1 << 20 reserve).
constexpr uint32_t kCacheDirectoryHeadroomBytes = 1u * kMiB;
constexpr uint32_t kMinPlatformCacheBudgetBytes = 24u * kMiB;

uint32_t GetConfiguredGeneratedCodeCacheBytes() {
  if (base::FeatureList::IsEnabled(features::kCobaltCodeCacheOptimization)) {
    return static_cast<uint32_t>(
        std::clamp(features::kCobaltGeneratedCodeCacheSizeBytes.Get(),
                   kMinCodeCacheQuotaBytes, kMaxCodeCacheQuotaBytes));
  }
  return kGeneratedCodeCacheBytes;
}

bool IsPreloadGpuShaderDiskCacheEnabled(const base::CommandLine& command_line) {
#if BUILDFLAG(IS_STARBOARD)
  // On Starboard, preload launches enable GrShaderCache in DIR_CACHE (2 MiB
  // default) unless --disable-preload-gpu-shader-disk-cache is passed. Count
  // this reservation on all Starboard launches so visible runs do not
  // oversubscribe DIR_CACHE while cached shaders from a prior preload remain
  // on disk.
  return !command_line.HasSwitch(::switches::kDisablePreloadGpuShaderDiskCache);
#else
  // Non-Starboard non-Android platforms (such as tvOS) do not use Starboard's
  // preload GrShaderCache path, so no GPU shader cache quota is reserved.
  return false;
#endif
}

uint32_t GetConfiguredHttpCacheBytes(const base::CommandLine& command_line,
                                     bool log_warnings_and_errors) {
  uint32_t http_bytes = kDefaultHttpCacheBytes;
  if (base::FeatureList::IsEnabled(features::kCobaltHttpCacheQuota)) {
    http_bytes = static_cast<uint32_t>(
        std::clamp(features::kCobaltMaxHttpCacheSizeBytes.Get(),
                   kMinHttpCacheQuotaBytes, kMaxHttpCacheQuotaBytes));
  }
  if (command_line.HasSwitch(switches::kMaxHttpCacheSize)) {
    const std::string size_str =
        command_line.GetSwitchValueASCII(switches::kMaxHttpCacheSize);
    int parsed_size = 0;
    if (base::StringToInt(size_str, &parsed_size) && parsed_size > 0) {
      http_bytes = static_cast<uint32_t>(parsed_size);
    } else if (log_warnings_and_errors) {
      LOG(WARNING) << "Ignoring invalid --" << switches::kMaxHttpCacheSize
                   << "=" << size_str;
    }
  }
  return http_bytes;
}

uint32_t GetConfiguredGpuShaderCacheBytes(bool gpu_preload_enabled,
                                          bool is_visible,
                                          const base::CommandLine& command_line,
                                          bool log_warnings_and_errors) {
  uint32_t gpu_bytes =
      gpu_preload_enabled ? kPreloadGrShaderDiskCacheBytes : 0u;
  if (gpu_preload_enabled && !is_visible &&
      command_line.HasSwitch(::switches::kGpuDiskCacheSizeKB)) {
    const std::string size_kb_str =
        command_line.GetSwitchValueASCII(::switches::kGpuDiskCacheSizeKB);
    size_t parsed_kb = 0;
    if (base::StringToSizeT(size_kb_str, &parsed_kb) && parsed_kb > 0) {
      if (parsed_kb <= (UINT32_MAX / 1024)) {
        gpu_bytes = static_cast<uint32_t>(parsed_kb * 1024);
      } else {
        gpu_bytes = UINT32_MAX;
      }
    } else if (log_warnings_and_errors) {
      LOG(WARNING) << "Ignoring invalid --" << ::switches::kGpuDiskCacheSizeKB
                   << "=" << size_kb_str;
    }
  }
  return gpu_bytes;
}

void ReconcileCacheQuotas(uint64_t effective_budget,
                          uint32_t default_gpu_bytes,
                          bool log_warnings_and_errors,
                          CobaltContentBrowserClient::CacheQuotas* quotas) {
  using Outcome = CobaltContentBrowserClient::CacheQuotaAllocationOutcome;

  constexpr uint64_t kFixedBytes =
      static_cast<uint64_t>(content::kGeneratedWasmCodeCacheBytes) +
      CobaltContentBrowserClient::kCacheStorageQuotaBytes +
      kCacheDirectoryHeadroomBytes;

  uint64_t http_bytes = quotas->http_cache_bytes;
  uint64_t js_bytes = quotas->js_code_cache_bytes;
  uint64_t gpu_bytes = quotas->gpu_shader_cache_bytes;
  uint64_t sum = http_bytes + js_bytes + gpu_bytes + kFixedBytes;
  Outcome outcome = Outcome::kExactMatch;

  if (sum > effective_budget) {
    outcome = Outcome::kOverBudgetResetToDefaults;
    if (log_warnings_and_errors) {
      LOG(ERROR) << "Configured DIR_CACHE quotas sum to " << sum
                 << " bytes (HTTP=" << http_bytes << ", JS=" << js_bytes
                 << ", GPU=" << gpu_bytes << ", fixed=" << kFixedBytes
                 << "), exceeding budget of " << effective_budget
                 << " bytes; resetting configurable quotas to defaults.";
    }
    http_bytes = kDefaultHttpCacheBytes;
    js_bytes = kGeneratedCodeCacheBytes;
    gpu_bytes = default_gpu_bytes;
    sum = http_bytes + js_bytes + gpu_bytes + kFixedBytes;
  } else if (sum < effective_budget) {
    outcome = Outcome::kUnderBudgetAddedToHttp;
    if (log_warnings_and_errors) {
      LOG(WARNING) << "Configured DIR_CACHE quotas sum to " << sum
                   << " bytes, which is less than budget of "
                   << effective_budget << " bytes; adding excess "
                   << (effective_budget - sum) << " bytes to HTTP cache.";
    }
  }

  // Kept outside the `else if` above because resetting to defaults after an
  // over-budget configuration can still leave `sum < effective_budget` (for
  // example on > 24 MiB platforms or when GPU preload is disabled).
  uint64_t excess_bytes = 0;
  if (sum < effective_budget) {
    excess_bytes = effective_budget - sum;
    http_bytes += excess_bytes;
  }

  quotas->http_cache_bytes = base::saturated_cast<uint32_t>(http_bytes);
  quotas->js_code_cache_bytes = base::saturated_cast<uint32_t>(js_bytes);
  quotas->gpu_shader_cache_bytes = base::saturated_cast<uint32_t>(gpu_bytes);
  quotas->excess_bytes = base::saturated_cast<uint32_t>(excess_bytes);
  if (quotas->outcome != Outcome::kUnsupportedPlatformBudget) {
    quotas->outcome = outcome;
  }
}

#if !BUILDFLAG(IS_ANDROIDTV)
// This value is expected by offline data processing and should not be changed.
constexpr const char kUserAgentAnnotationKey[] = "user_agent_string";
#endif  // !BUILDFLAG(IS_ANDROIDTV)

void BindPlatformWindowProviderService(
    uint64_t window_handle,
    mojo::PendingReceiver<cobalt::media::mojom::PlatformWindowProvider>
        receiver) {
  mojo::MakeSelfOwnedReceiver(
      std::make_unique<cobalt::media::PlatformWindowProviderService>(
          base::BindRepeating([](uint64_t handle) { return handle; },
                              window_handle)),
      std::move(receiver));
}

void ParseAndApplyH5vccSettings(std::string_view settings_value,
                                GlobalFeatures* global_features) {
  std::vector<std::string> pairs = base::SplitString(
      settings_value, ";", base::TRIM_WHITESPACE, base::SPLIT_WANT_NONEMPTY);
  for (const std::string& pair : pairs) {
    size_t eq_pos = pair.find('=');
    if (eq_pos == std::string::npos || eq_pos == 0) {
      LOG(WARNING) << "Skipping value: pair=" << pair;
      continue;
    }
    std::string_view pair_view(pair);
    std::string_view key =
        base::TrimWhitespaceASCII(pair_view.substr(0, eq_pos), base::TRIM_ALL);
    std::string_view val_str =
        base::TrimWhitespaceASCII(pair_view.substr(eq_pos + 1), base::TRIM_ALL);
    int64_t int_val = 0;
    if (base::StringToInt64(val_str, &int_val)) {
      global_features->SetSettings(key, int_val);
    } else {
      global_features->SetSettings(key, std::string(val_str));
    }
  }
}

}  // namespace

void ParseAndApplyH5vccSettingsForTesting(std::string_view settings_value,
                                          GlobalFeatures* global_features) {
  ParseAndApplyH5vccSettings(settings_value, global_features);
}

#if BUILDFLAG(IS_ANDROID)
class FreezeStorageFlushObserver : public CobaltLifecycleManagerObserver,
                                   public content::WebContentsObserver {
 public:
  static FreezeStorageFlushObserver* GetInstance() {
    static base::NoDestructor<FreezeStorageFlushObserver> instance;
    return instance.get();
  }

  void FreezeAndFlush(CobaltContentBrowserClient* client,
                      content::WebContents* web_contents) {
    if (!client) {
      return;
    }
    if (!web_contents) {
      client->FlushCookiesAndLocalStorage(base::DoNothing());
      return;
    }
    client_ = client;
    pending_web_contents_ = web_contents;
    Observe(web_contents);
    if (!observing_) {
      CobaltLifecycleManager::GetInstance()->AddObserver(this);
      observing_ = true;
    }
    CobaltLifecycleManager::GetInstance()->StartWaitingForAck(
        web_contents, PendingAck::kFreeze);
    web_contents->SetPageFrozen(true);
  }

  // CobaltLifecycleManagerObserver:
  void OnAllFramesVisible(content::WebContents* web_contents) override {}

  void OnAllFramesFrozen(content::WebContents* web_contents) override {
    if (web_contents != pending_web_contents_) {
      return;
    }
    FlushAndReset();
  }

  // content::WebContentsObserver:
  void WebContentsDestroyed() override { FlushAndReset(); }

 private:
  friend class base::NoDestructor<FreezeStorageFlushObserver>;
  FreezeStorageFlushObserver() = default;
  ~FreezeStorageFlushObserver() override = default;

  void FlushAndReset() {
    CobaltContentBrowserClient* client = client_;
    pending_web_contents_ = nullptr;
    Observe(nullptr);
    if (observing_) {
      CobaltLifecycleManager::GetInstance()->RemoveObserver(this);
      observing_ = false;
    }
    if (client) {
      client->FlushCookiesAndLocalStorage(base::DoNothing());
    }
  }

  raw_ptr<CobaltContentBrowserClient> client_ = nullptr;
  raw_ptr<content::WebContents> pending_web_contents_ = nullptr;
  bool observing_ = false;
};

static void JNI_CobaltContentBrowserClient_FlushCookiesAndLocalStorage(
    JNIEnv*) {
  auto* client = CobaltContentBrowserClient::Get();
  if (!client) {
    return;
  }
  client->FlushCookiesAndLocalStorage(base::DoNothing());
}

static void JNI_CobaltContentBrowserClient_FreezeAndFlushCookiesAndLocalStorage(
    JNIEnv*,
    const base::android::JavaParamRef<jobject>& jweb_contents) {
  auto* client = CobaltContentBrowserClient::Get();
  if (!client) {
    return;
  }
  content::WebContents* web_contents =
      jweb_contents ? content::WebContents::FromJavaWebContents(jweb_contents)
                    : nullptr;
  FreezeStorageFlushObserver::GetInstance()->FreezeAndFlush(client,
                                                            web_contents);
}

static void JNI_CobaltContentBrowserClient_DispatchBlur(JNIEnv*) {
  auto* client = CobaltContentBrowserClient::Get();
  if (!client) {
    return;
  }
  client->DispatchBlur();
}

static void JNI_CobaltContentBrowserClient_DispatchFocus(JNIEnv*) {
  auto* client = CobaltContentBrowserClient::Get();
  if (!client) {
    return;
  }
  client->DispatchFocus();
}

static jboolean JNI_CobaltContentBrowserClient_IsFreezeOnBackgroundEnabled(
    JNIEnv*) {
  return base::FeatureList::IsEnabled(features::kCobaltFreezeOnBackground);
}

static jint JNI_CobaltContentBrowserClient_GetFreezeOnBackgroundDelayMs(
    JNIEnv*) {
  return std::max(0, features::kCobaltFreezeOnBackgroundDelayMs.Get());
}

static jboolean JNI_CobaltContentBrowserClient_IsFlushStorageOnFreezeEnabled(
    JNIEnv*) {
  return base::FeatureList::IsEnabled(features::kCobaltFlushStorageOnFreeze);
}

static jboolean
JNI_CobaltContentBrowserClient_IsPlatformServicesOffUiThreadEnabled(JNIEnv*) {
  return base::FeatureList::IsEnabled(
      features::kCobaltPlatformServicesOffUiThread);
}
#endif  // BUILDFLAG(IS_ANDROID)

std::string GetCobaltUserAgent() {
  const UserAgentPlatformInfo platform_info;
  static const std::string user_agent_str = platform_info.ToString();
  return user_agent_str;
}

blink::UserAgentMetadata GetCobaltUserAgentMetadata() {
  blink::UserAgentMetadata metadata;
  const UserAgentPlatformInfo platform_info;
  metadata.brand_version_list.emplace_back(platform_info.brand().value_or(""),
                                           COBALT_MAJOR_VERSION);
  metadata.brand_full_version_list.emplace_back(
      platform_info.brand().value_or(""), platform_info.cobalt_version());
  metadata.full_version = platform_info.cobalt_version();
  metadata.platform = "Starboard";
  metadata.architecture = embedder_support::GetCpuArchitecture();
  metadata.model = embedder_support::BuildModelInfo();

  metadata.bitness = embedder_support::GetCpuBitness();
  metadata.wow64 = embedder_support::IsWoW64();

  return metadata;
}

std::optional<storage::QuotaSettings> CalculateCobaltCacheQuotaSettings(
    const base::FilePath& cache_path,
    storage::QuotaDeviceInfoHelper* device_info_helper) {
  base::ScopedBlockingCall scoped_blocking_call(FROM_HERE,
                                                base::BlockingType::MAY_BLOCK);

  int64_t total = device_info_helper->AmountOfTotalDiskSpace(cache_path);
  if (total <= 0) {
    LOG(ERROR) << "Unable to compute QuotaSettings for cache path: "
               << cache_path;
    return std::nullopt;
  }

  // CacheStorage gets a fixed slice of the Starboard cache directory budget.
  // Quotas are validated additively against the platform budget in
  // ResolveCacheQuotas().
  // Cobalt only needs to cache data from a single origin (youtube.com), so
  // allocate the full 6 MiB CacheStorage budget to the per-origin quota.
  // However, QuotaTemporaryStorageEvictor triggers whole-bucket eviction when
  // global usage exceeds `pool_size * kUsageRatioToStartEviction` (0.7), which
  // would wipe CacheStorage and unregister the Service Worker above ~4.2 MiB if
  // `pool_size == per_storage_key_quota`. Sizing `pool_size` to 2x the per-key
  // quota ensures `per_storage_key_quota` is the binding write limit and
  // single-origin usage never crosses the 70% pool eviction threshold.
  int64_t storage_key_quota =
      std::min(total, static_cast<int64_t>(
                          CobaltContentBrowserClient::kCacheStorageQuotaBytes));
  int64_t pool_size = storage_key_quota *
                      CobaltContentBrowserClient::kCacheStoragePoolToQuotaRatio;

  const int64_t kMustRemainAvailableFixed =
      static_cast<int64_t>(storage::features::kMustRemainAvailableBytes.Get());
  const double kMustRemainAvailableRatio =
      storage::features::kMustRemainAvailableRatio.Get();

  storage::QuotaSettings settings;
  settings.pool_size = pool_size;
  settings.per_storage_key_quota = storage_key_quota;
  settings.session_only_per_storage_key_quota = storage_key_quota;
  // Disable disk-pressure eviction. QuotaTemporaryStorageEvictor evicts whole
  // buckets when free space on the cache volume drops below
  // `should_remain_available`. Chromium's default (10% of the volume, capped
  // at 2 GiB) is 2.4 MiB on a 24 MiB cache partition, more than the
  // kCacheDirectoryHeadroomBytes left free by the cache directory budget (see
  // ResolveCacheQuotas()). With the default, a full but within-budget
  // cache directory would evict YouTube's only bucket, deleting CacheStorage
  // and unregistering the Service Worker.
  settings.should_remain_available = 0;
  settings.must_remain_available =
      std::min(kMustRemainAvailableFixed,
               static_cast<int64_t>(total * kMustRemainAvailableRatio));
  settings.refresh_interval = base::Seconds(60);

  return settings;
}

CobaltContentBrowserClient::CobaltContentBrowserClient(
    std::optional<int64_t> startup_timestamp,
    const std::string& deep_link,
    bool is_visible)
    : startup_timestamp_(startup_timestamp),
      deep_link_(deep_link),
      is_visible_(is_visible),
      stability_pma_paused_(!is_visible) {
  COBALT_DETACH_FROM_THREAD(thread_checker_);
#if BUILDFLAG(IS_STARBOARD)
  // TODO: b/476434249 - Revisit if Cobalt supports multiple tabs/windows.
  ui::PlatformWindowStarboard::SetWindowCreatedCallback(
      base::BindRepeating(&CobaltContentBrowserClient::OnSbWindowCreated,
                          weak_factory_.GetWeakPtr()));
  ui::PlatformWindowStarboard::SetWindowDestroyedCallback(
      base::BindRepeating(&CobaltContentBrowserClient::OnSbWindowDestroyed,
                          weak_factory_.GetWeakPtr()));
#endif  // BUILDFLAG(IS_STARBOARD)
}

// Modeled on upstream `ChromeContentBrowserClient::PostAfterStartupTask()`
// (`chrome/browser/after_startup_task_utils.cc`) and
// `AwContentBrowserClient::PostAfterStartupTask()`
// (`android_webview/browser/aw_content_browser_client.cc`). Base
// `ContentBrowserClient` (inherited by `ShellContentBrowserClient`) posts
// immediately at t=0ms; here we queue onto a lock-protected per-instance deque
// until `h5vcc.system.notifyMainReady()` or the failsafe timer fires.
CobaltContentBrowserClient::AfterStartupTask::AfterStartupTask(
    const base::Location& from_here,
    scoped_refptr<base::SequencedTaskRunner> task_runner,
    base::OnceClosure task)
    : from_here(from_here),
      task_runner(std::move(task_runner)),
      task(std::move(task)) {}

CobaltContentBrowserClient::AfterStartupTask::AfterStartupTask(
    AfterStartupTask&&) noexcept = default;

CobaltContentBrowserClient::AfterStartupTask&
CobaltContentBrowserClient::AfterStartupTask::operator=(
    AfterStartupTask&&) noexcept = default;

CobaltContentBrowserClient::AfterStartupTask::~AfterStartupTask() = default;

CobaltContentBrowserClient::~CobaltContentBrowserClient() {
  CancelDeferredAfterStartupTasks();
  ReleaseThreadPoolBestEffortFence();
#if BUILDFLAG(IS_STARBOARD)
  ui::PlatformWindowStarboard::ClearWindowCreatedCallback();
  ui::PlatformWindowStarboard::ClearWindowDestroyedCallback();
#endif  // BUILDFLAG(IS_STARBOARD)
}

// static
CobaltContentBrowserClient* CobaltContentBrowserClient::Get() {
  return static_cast<CobaltContentBrowserClient*>(
      content::ShellContentBrowserClient::Get());
}

bool CobaltContentBrowserClient::ShouldDeferAfterStartupTasks() const {
  if (browser_startup_complete_.load(std::memory_order_acquire)) {
    return false;
  }
  return base::FeatureList::GetInstance() &&
         base::FeatureList::IsEnabled(features::kCobaltDeferAfterStartupTasks);
}

void CobaltContentBrowserClient::PostAfterStartupTask(
    const base::Location& from_here,
    const scoped_refptr<base::SequencedTaskRunner>& task_runner,
    base::OnceClosure task) {
  CHECK(task);
  CHECK(task_runner);
  if (!ShouldDeferAfterStartupTasks()) {
    task_runner->PostTask(from_here, std::move(task));
    return;
  }

  {
    base::AutoLock lock(after_startup_tasks_lock_);
    if (!browser_startup_complete_.load(std::memory_order_relaxed)) {
      after_startup_tasks_.emplace_back(from_here, task_runner,
                                        std::move(task));
      return;
    }
  }
  task_runner->PostTask(from_here, std::move(task));
}

bool CobaltContentBrowserClient::IsBrowserStartupComplete() {
  return !ShouldDeferAfterStartupTasks();
}

void CobaltContentBrowserClient::SetBrowserStartupIsCompleteForTesting() {
  MarkBrowserStartupComplete();
}

void CobaltContentBrowserClient::HoldThreadPoolBestEffortFenceIfDeferred() {
  if (!ShouldDeferAfterStartupTasks() || !base::ThreadPoolInstance::Get() ||
      thread_pool_best_effort_fence_.has_value()) {
    return;
  }
  thread_pool_best_effort_fence_.emplace();
  PostAfterStartupTask(
      FROM_HERE, base::SequencedTaskRunner::GetCurrentDefault(),
      base::BindOnce(
          &CobaltContentBrowserClient::ReleaseThreadPoolBestEffortFence,
          weak_factory_.GetWeakPtr()));
}

void CobaltContentBrowserClient::ReleaseThreadPoolBestEffortFence() {
  if (base::ThreadPoolInstance::Get()) {
    thread_pool_best_effort_fence_.reset();
  }
}

void CobaltContentBrowserClient::StartAfterStartupTaskFailsafeTimer() {
  if (!ShouldDeferAfterStartupTasks()) {
    return;
  }
  // `ScheduleCobaltStorageMetricsRecording()`
  // (`cobalt/browser/metrics/cobalt_storage_metrics_helper.cc`) posts its
  // startup snapshot on a `ThreadPool` `BEST_EFFORT` runner at +10,000ms
  // (`kPostStartupStorageMetricsDelay`) so samples land inside Android's +15s
  // Initial UMA Log. Clamping the failsafe upper bound to 9,500ms leaves a
  // 500ms buffer before +10s so misconfigured Finch params or pages that never
  // call `h5vcc.system.notifyMainReady()` cannot delay +10s startup UMAs.
  constexpr base::TimeDelta kMaxFailsafeDelay = base::Milliseconds(9500);
  const base::TimeDelta delay =
      std::clamp(features::kCobaltDeferAfterStartupTasksFailsafeDelay.Get(),
                 base::TimeDelta(), kMaxFailsafeDelay);
  scoped_refptr<base::SequencedTaskRunner> runner =
      content::BrowserThread::IsThreadInitialized(content::BrowserThread::UI)
          ? content::GetUIThreadTaskRunner({base::TaskPriority::USER_VISIBLE})
          : base::SequencedTaskRunner::GetCurrentDefault();
  after_startup_task_failsafe_timer_.SetTaskRunner(std::move(runner));
  after_startup_task_failsafe_timer_.Start(
      FROM_HERE, delay,
      base::BindOnce(&CobaltContentBrowserClient::MarkBrowserStartupComplete,
                     base::Unretained(this)));
}

void CobaltContentBrowserClient::OnBrowserStartupComplete() {
  after_startup_task_failsafe_timer_.Stop();
  MarkBrowserStartupComplete();
}

void CobaltContentBrowserClient::CancelDeferredAfterStartupTasks() {
  after_startup_task_failsafe_timer_.Stop();
  base::circular_deque<AfterStartupTask> remaining_tasks;
  {
    base::AutoLock lock(after_startup_tasks_lock_);
    browser_startup_complete_.store(true, std::memory_order_release);
    remaining_tasks.swap(after_startup_tasks_);
  }
  for (auto& entry : remaining_tasks) {
    if (entry.task_runner && !entry.task_runner->RunsTasksInCurrentSequence()) {
      entry.task_runner->DeleteSoon(
          entry.from_here,
          std::make_unique<base::OnceClosure>(std::move(entry.task)));
    }
  }
}

void CobaltContentBrowserClient::MarkBrowserStartupComplete() {
  base::circular_deque<AfterStartupTask> pending_tasks;
  {
    base::AutoLock lock(after_startup_tasks_lock_);
    if (browser_startup_complete_.exchange(true, std::memory_order_acq_rel)) {
      return;
    }
    pending_tasks.swap(after_startup_tasks_);
  }

  TRACE_EVENT_INSTANT1(
      "startup", "CobaltContentBrowserClient::MarkBrowserStartupComplete",
      TRACE_EVENT_SCOPE_GLOBAL, "QueuedTaskCount", pending_tasks.size());

  for (auto& entry : pending_tasks) {
    entry.task_runner->PostTask(entry.from_here, std::move(entry.task));
  }
}

#if BUILDFLAG(IS_ANDROID) || BUILDFLAG(IS_STARBOARD)
#if BUILDFLAG(IS_ANDROID)
base::FilePath CobaltContentBrowserClient::GetShaderDiskCacheDirectory() {
  const int path_key =
      base::FeatureList::IsEnabled(base::features::kCobaltStorageCleanup)
          ? static_cast<int>(base::DIR_CACHE)
          : static_cast<int>(content::SHELL_DIR_USER_DATA);
  base::FilePath base_dir;
  if (base::PathService::Get(path_key, &base_dir) && !base_dir.empty()) {
    return base_dir.Append(FILE_PATH_LITERAL("ShaderCache"));
  }
  return base::FilePath();
}
#endif  // BUILDFLAG(IS_ANDROID)

base::FilePath CobaltContentBrowserClient::GetGrShaderDiskCacheDirectory() {
  // Only Skia's GrShaderCache is persisted (see kCobaltGpuShaderDiskCache), and
  // only under base::DIR_CACHE (Context.getCacheDir()): the OS can reclaim it
  // under storage pressure and it does not count against persistent app data,
  // unlike SHELL_DIR_USER_DATA, where Local Storage lives. This does not depend
  // on kCobaltStorageCleanup so that the kCobaltGpuShaderDiskCache treatment
  // arm always uses the same location. Starboard: always DIR_CACHE too.
#if BUILDFLAG(IS_ANDROID)
  if (!base::FeatureList::IsEnabled(::features::kCobaltGpuShaderDiskCache)) {
    return base::FilePath();
  }
#endif  // BUILDFLAG(IS_ANDROID)
  base::FilePath cache_dir;
  if (base::PathService::Get(base::DIR_CACHE, &cache_dir) &&
      !cache_dir.empty()) {
    return cache_dir.Append(FILE_PATH_LITERAL("GrShaderCache"));
  }
  return base::FilePath();
}
#endif  // BUILDFLAG(IS_ANDROID) || BUILDFLAG(IS_STARBOARD)

std::unique_ptr<content::VideoOverlayWindow>
CobaltContentBrowserClient::CreateWindowForVideoPictureInPicture(
    content::VideoPictureInPictureWindowController* controller) {
  // TODO: b/532158001 - Support PiP on Linux.
  // PiP is currently only supported on Android. On other platforms, calling
  // Create() allocates a dummy object that leaks memory, so we return nullptr.
#if BUILDFLAG(IS_ANDROID)
  return content::VideoOverlayWindow::Create(controller);
#else   // BUILDFLAG(IS_ANDROID)
  return nullptr;
#endif  // BUILDFLAG(IS_ANDROID)
}

std::unique_ptr<content::BrowserMainParts>
CobaltContentBrowserClient::CreateBrowserMainParts(
    bool /* is_integration_test */) {
  CHECK_CALLED_ON_VALID_THREAD(thread_checker_);
  auto browser_main_parts =
      std::make_unique<CobaltBrowserMainParts>(deep_link_, is_visible_, this);
  set_browser_main_parts(browser_main_parts.get());
  return browser_main_parts;
}

std::unique_ptr<content::DevToolsManagerDelegate>
CobaltContentBrowserClient::CreateDevToolsManagerDelegate() {
#if BUILDFLAG(COBALT_IS_RELEASE_BUILD)
  return nullptr;
#else
  return content::ShellContentBrowserClient::CreateDevToolsManagerDelegate();
#endif
}

void CobaltContentBrowserClient::CreateThrottlesForNavigation(
    content::NavigationThrottleRegistry& registry) {
  content::NavigationHandle& navigation_handle = registry.GetNavigationHandle();
  // MetricsNavigationThrottle must be added before any throttle that can defer
  // or cancel a navigation, such as CobaltSecureNavigationThrottle.
  if (base::FeatureList::IsEnabled(features::kCobaltPageLoadMetrics) &&
      navigation_handle.IsInMainFrame()) {
    page_load_metrics::MetricsNavigationThrottle::CreateAndAdd(registry);
  }
  registry.AddThrottle(
      std::make_unique<content::CobaltSecureNavigationThrottle>(
          &navigation_handle));
}

content::GeneratedCodeCacheSettings
CobaltContentBrowserClient::GetGeneratedCodeCacheSettings(
    content::BrowserContext* context) {
#if BUILDFLAG(IS_ANDROID)
  // Default compiled javascript quota in Cobalt 25 was 3 MB:
  // https://github.com/youtube/cobalt/blob/3ccdb04a5e36c2597fe7066039037eabf4906ba5/cobalt/network/disk_cache/resource_type.cc#L72
  // Increased to 5 MB for Cobalt 27+, and configurable (default 10 MB) when
  // kCobaltCodeCacheOptimization is enabled so cold-start JS bytecode writes do
  // not cross SimpleCache's 90% eviction watermark (Wasm is capped separately
  // at 1 MB in GeneratedCodeCacheContext::InitializeOnThread).
  const size_t size = GetConfiguredGeneratedCodeCacheBytes();
#else
  // On non-Android platforms, the JS code cache quota (5 MiB default, or
  // configured via kCobaltCodeCacheOptimization) is validated additively
  // against kSbMaxSystemPathCacheDirectorySize alongside the other DIR_CACHE
  // consumers and resets to 5 MiB if the combined sum exceeds the budget.
  const size_t size = GetResolvedCacheQuotas().js_code_cache_bytes;
#endif
  base::FilePath cache_path;
  CHECK(base::PathService::Get(base::DIR_CACHE, &cache_path));
  return content::GeneratedCodeCacheSettings(/*enabled=*/true, size,
                                             cache_path);
}

// static
CobaltContentBrowserClient::CacheQuotas
CobaltContentBrowserClient::ResolveCacheQuotas(
    uint32_t total_dir_budget_bytes,
    bool is_visible,
    const base::CommandLine& command_line,
    bool log_warnings_and_errors) {
  CacheQuotas quotas;
  quotas.platform_budget_bytes = total_dir_budget_bytes;

  uint64_t effective_budget = total_dir_budget_bytes;
  if (total_dir_budget_bytes < kMinPlatformCacheBudgetBytes) {
    quotas.outcome = CacheQuotaAllocationOutcome::kUnsupportedPlatformBudget;
    if (log_warnings_and_errors) {
      LOG(ERROR) << "Unsupported kSbMaxSystemPathCacheDirectorySize ("
                 << total_dir_budget_bytes << " bytes < "
                 << kMinPlatformCacheBudgetBytes
                 << " bytes); assuming 24 MiB is available.";
    }
    effective_budget = kMinPlatformCacheBudgetBytes;
  }

  const bool gpu_preload_enabled =
      IsPreloadGpuShaderDiskCacheEnabled(command_line);
  const uint32_t default_gpu_bytes =
      gpu_preload_enabled ? kPreloadGrShaderDiskCacheBytes : 0u;

  quotas.http_cache_bytes =
      GetConfiguredHttpCacheBytes(command_line, log_warnings_and_errors);
  quotas.js_code_cache_bytes = GetConfiguredGeneratedCodeCacheBytes();
  quotas.gpu_shader_cache_bytes = GetConfiguredGpuShaderCacheBytes(
      gpu_preload_enabled, is_visible, command_line, log_warnings_and_errors);

  ReconcileCacheQuotas(effective_budget, default_gpu_bytes,
                       log_warnings_and_errors, &quotas);
  return quotas;
}

void CobaltContentBrowserClient::SetStartupCacheQuotas(
    const CacheQuotas& quotas) {
  startup_cache_quotas_ = quotas;
}

CobaltContentBrowserClient::CacheQuotas
CobaltContentBrowserClient::GetResolvedCacheQuotas() const {
  if (startup_cache_quotas_.has_value()) {
    return *startup_cache_quotas_;
  }
  return ResolveCacheQuotas(kSbMaxSystemPathCacheDirectorySize, is_visible_,
                            *base::CommandLine::ForCurrentProcess(),
                            /*log_warnings_and_errors=*/false);
}

// static
void CobaltContentBrowserClient::ConfigureHttpCacheMaxSize(
    bool in_memory,
    [[maybe_unused]] uint32_t total_dir_budget_bytes,
    network::mojom::NetworkContextParams* network_context_params,
    bool is_visible) {
#if BUILDFLAG(IS_ANDROID)
  if (!in_memory) {
    // Baseline default on Android is 25 MiB (26214400 bytes).
    // When kCobaltHttpCacheQuota is enabled, Finch configures it (default:
    // 12582912 bytes / 12 MiB).
    constexpr int kDefaultAndroidHttpCacheSizeBytes = 25 * kMiB;
    int http_cache_bytes = kDefaultAndroidHttpCacheSizeBytes;
    if (base::FeatureList::IsEnabled(features::kCobaltHttpCacheQuota)) {
      http_cache_bytes =
          std::clamp(features::kCobaltMaxHttpCacheSizeBytes.Get(),
                     kMinHttpCacheQuotaBytes, kMaxHttpCacheQuotaBytes);
    }
    network_context_params->http_cache_max_size = http_cache_bytes;
  }

  // Developer command-line override (only applies if explicitly passed).
  if (base::CommandLine::ForCurrentProcess()->HasSwitch(
          switches::kMaxHttpCacheSize)) {
    std::string size_str =
        base::CommandLine::ForCurrentProcess()->GetSwitchValueASCII(
            switches::kMaxHttpCacheSize);
    int parsed_size = 0;
    if (base::StringToInt(size_str, &parsed_size) && parsed_size >= 0) {
      network_context_params->http_cache_max_size = parsed_size;
    }
  }
#else
  if (!in_memory) {
    const CacheQuotas quotas =
        ResolveCacheQuotas(total_dir_budget_bytes, is_visible,
                           *base::CommandLine::ForCurrentProcess());
    network_context_params->http_cache_max_size =
        base::saturated_cast<int>(quotas.http_cache_bytes);
  }
#endif
}

std::string CobaltContentBrowserClient::GetApplicationLocale() {
  CHECK_CALLED_ON_VALID_THREAD(thread_checker_);
#if BUILDFLAG(IS_ANDROID)
  return base::android::GetDefaultLocaleString();
#elif BUILDFLAG(IS_IOS_TVOS)
  return content::ShellContentBrowserClient::GetApplicationLocale();
#else
  return base::i18n::GetConfiguredLocale();
#endif
}

std::string CobaltContentBrowserClient::GetUserAgent() {
  CHECK_CALLED_ON_VALID_THREAD(thread_checker_);
#if !defined(OFFICIAL_BUILD)
  const auto custom_ua = embedder_support::GetUserAgentFromCommandLine();
  if (custom_ua.has_value()) {
    return custom_ua.value();
  }
#endif  // !defined(OFFICIAL_BUILD)
  return GetCobaltUserAgent();
}

blink::UserAgentMetadata CobaltContentBrowserClient::GetUserAgentMetadata() {
  CHECK_CALLED_ON_VALID_THREAD(thread_checker_);
  return GetCobaltUserAgentMetadata();
}

void CobaltContentBrowserClient::OverrideWebPreferences(
    content::WebContents* web_contents,
    content::SiteInstance& main_frame_site,
    blink::web_pref::WebPreferences* prefs) {
  CHECK_CALLED_ON_VALID_THREAD(thread_checker_);
#if !BUILDFLAG(COBALT_IS_RELEASE_BUILD)
  // Allow creating a ws: connection on a https: page to allow current
  // testing set up. See b/377410179.
  prefs->allow_running_insecure_content = true;
#endif  // !BUILDFLAG(COBALT_IS_RELEASE_BUILD)
  content::ShellContentBrowserClient::OverrideWebPreferences(
      web_contents, main_frame_site, prefs);
  if (base::FeatureList::IsEnabled(features::kCobaltCodeCacheOptimization) &&
      features::kCobaltV8CodeCacheBypassHeatCheck.Get()) {
    // Cobalt executes a single trusted first-party web application rather than
    // random one-off web pages; bypass V8's 2-visit HasHotTimestamp gate so
    // Launch #1 after an app/JS update caches deferred bytecode (via Blink's
    // existing PostDelayedIdleTask queue) for Launch #2.
    prefs->v8_cache_options =
        blink::mojom::V8CacheOptions::kCodeWithoutHeatCheck;
  }
}

content::StoragePartitionConfig
CobaltContentBrowserClient::GetStoragePartitionConfigForSite(
    content::BrowserContext* browser_context,
    const GURL& site) {
  // Default to the browser-wide storage partition and override based on |site|
  // below.
  content::StoragePartitionConfig default_storage_partition_config =
      content::StoragePartitionConfig::CreateDefault(browser_context);

  return default_storage_partition_config;
}

void CobaltContentBrowserClient::ConfigureNetworkContextParams(
    content::BrowserContext* context,
    bool in_memory,
    const base::FilePath& relative_partition_path,
    network::mojom::NetworkContextParams* network_context_params,
    cert_verifier::mojom::CertVerifierCreationParams*
        cert_verifier_creation_params) {
  network_context_params->user_agent = GetCobaltUserAgent();
  network_context_params->enable_referrers = true;
  network_context_params->accept_language = GetApplicationLocale();

  auto cookie_manager_params = network::mojom::CookieManagerParams::New();
  cookie_manager_params->block_third_party_cookies = true;
  network_context_params->cookie_manager_params =
      std::move(cookie_manager_params);

  // Configure on-disk storage for non-off-the-record profiles. Off-the-record
  // profiles just use default behavior (in memory storage, default sizes).
  if (!in_memory) {
    network_context_params->file_paths =
        ::network::mojom::NetworkContextFilePaths::New();

    base::FilePath cache_path;
    CHECK(base::PathService::Get(base::DIR_CACHE, &cache_path));
    network_context_params->file_paths->http_cache_directory =
        cache_path.Append(kCacheDirname);

    base::FilePath user_data_dir =
        context->GetPath().Append(relative_partition_path);
    network_context_params->file_paths->data_directory =
        user_data_dir.Append(kNetworkDataDirname);
    network_context_params->file_paths->unsandboxed_data_path = user_data_dir;

    // Currently this just contains HttpServerProperties, but that will likely
    // change.
    network_context_params->file_paths->http_server_properties_file_name =
        base::FilePath(kNetworkPersistentStateFilename);
    network_context_params->file_paths->cookie_database_name =
        base::FilePath(kCookieFilename);

    // Always try to restore old session cookies.
    network_context_params->restore_old_session_cookies = true;
    network_context_params->persist_session_cookies = true;

    network_context_params->file_paths->transport_security_persister_file_name =
        base::FilePath(kTransportSecurityPersisterFilename);

    if (!base::FeatureList::IsEnabled(base::features::kCobaltStorageCleanup)) {
      network_context_params->file_paths->trust_token_database_name =
          base::FilePath(kTrustTokenFilename);
      network_context_params->file_paths
          ->sct_auditing_pending_reports_file_name =
          base::FilePath(kSCTAuditingPendingReportsFileName);
    }
  }

  if (startup_cache_quotas_.has_value()) {
    if (!in_memory) {
      network_context_params->http_cache_max_size =
          base::saturated_cast<int>(startup_cache_quotas_->http_cache_bytes);
    }
  } else {
    ConfigureHttpCacheMaxSize(in_memory, kSbMaxSystemPathCacheDirectorySize,
                              network_context_params, is_visible_);
  }

#if !BUILDFLAG(COBALT_IS_RELEASE_BUILD)
  cobalt::browser::ConfigureProxyFromCommandLineIfNeeded(
      network_context_params);
#endif

  network_context_params->enable_certificate_reporting = true;

  network_context_params->sct_auditing_mode =
      network::mojom::SCTAuditingMode::kDisabled;

  // Avoid closing idle HTTP/2 sessions on memory pressure signals. On resource-
  // constrained TV hardware, PartitionAlloc memory compaction cycles repeatedly
  // trigger memory pressure, which otherwise results in high connection churn
  // and aborted session spikes (ERR_ABORTED).
  network_context_params->disable_idle_sockets_close_on_memory_pressure = true;

  // All consumers of the main NetworkContext must provide
  // NetworkAnonymizationKey / IsolationInfos, so storage can be isolated on a
  // per-site basis.
  network_context_params->require_network_anonymization_key = true;

  ConfigureSSLConfig(network_context_params);
  PopulateCobaltExtraRequestHeaders(network_context_params);
}

bool CobaltContentBrowserClient::AllowCompressionDictionaryTransport(
    content::BrowserContext* context) {
  if (base::FeatureList::IsEnabled(base::features::kCobaltStorageCleanup)) {
    return false;
  }
  return content::ShellContentBrowserClient::
      AllowCompressionDictionaryTransport(context);
}

// static
void CobaltContentBrowserClient::ConfigureSSLConfig(
    network::mojom::NetworkContextParams* network_context_params) {
  if (!network_context_params->initial_ssl_config) {
    network_context_params->initial_ssl_config =
        network::mojom::SSLConfig::New();
  }
  // Disable TLS 1.2 cipher suites classified as obsolete and disallowed on
  // HTTP/2 by net::IsTLSCipherSuiteAllowedByHTTP2() (static RSA key exchange
  // without forward secrecy and non-AEAD CBC-mode ciphers).
  static const base::NoDestructor<std::vector<uint16_t>> kDisabledCipherSuites(
      []() {
        std::vector<uint16_t> disabled;
        bssl::UniquePtr<SSL_CTX> ssl_ctx(SSL_CTX_new(TLS_method()));
        if (ssl_ctx) {
          for (const SSL_CIPHER* cipher : SSL_CTX_get_ciphers(ssl_ctx.get())) {
            const uint16_t id = SSL_CIPHER_get_protocol_id(cipher);
            if (!net::IsTLSCipherSuiteAllowedByHTTP2(id)) {
              disabled.push_back(id);
            }
          }
        }
        return disabled;
      }());
  network_context_params->initial_ssl_config->disabled_cipher_suites.insert(
      network_context_params->initial_ssl_config->disabled_cipher_suites.end(),
      kDisabledCipherSuites->begin(), kDisabledCipherSuites->end());
}

// static
void CobaltContentBrowserClient::PopulateCobaltExtraRequestHeaders(
    network::mojom::NetworkContextParams* network_context_params) {
  if (!base::FeatureList::IsEnabled(features::kCobaltSkipTrustedHeaderClient)) {
    return;
  }

  // Hand the client hint headers to the network service once, so it can add
  // them to every request itself, rather than asking the browser through a
  // TrustedHeaderClient on every request (see WillCreateURLLoaderFactory()).
  // The values are captured here, when the NetworkContext is created. This
  // works because all of them are set before the browser starts. If a value
  // ever needs to change at runtime, add a NetworkContext setter for it, like
  // SetAcceptLanguage().
  for (const auto& [name, value] :
       browser::CobaltHeaderValueProvider::GetInstance()->GetHeaderValues()) {
    network_context_params->cobalt_extra_request_headers.emplace(name, value);
  }
}

void CobaltContentBrowserClient::GetCacheQuotaSettings(
    content::BrowserContext* browser_context,
    const base::FilePath& cache_path,
    storage::OptionalQuotaSettingsCallback callback) {
  if (browser_context && browser_context->IsOffTheRecord()) {
    storage::GetNominalDynamicSettings(cache_path, /*is_incognito=*/true,
                                       storage::GetDefaultDeviceInfoHelper(),
                                       std::move(callback));
    return;
  }

  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE,
      {base::MayBlock(), base::TaskPriority::USER_VISIBLE,
       base::TaskShutdownBehavior::CONTINUE_ON_SHUTDOWN},
      base::BindOnce(&CalculateCobaltCacheQuotaSettings, cache_path,
                     storage::GetDefaultDeviceInfoHelper()),
      std::move(callback));
}

// static
std::optional<storage::QuotaSettings>
CobaltContentBrowserClient::CalculateCacheQuotaSettingsForTesting(
    const base::FilePath& cache_path,
    storage::QuotaDeviceInfoHelper* device_info_helper) {
  return CalculateCobaltCacheQuotaSettings(cache_path, device_info_helper);
}

void CobaltContentBrowserClient::OnWebContentsCreated(
    content::WebContents* web_contents) {
  CHECK_CALLED_ON_VALID_THREAD(thread_checker_);
  if (web_contents->GetPrimaryMainFrame() &&
      web_contents->GetPrimaryMainFrame()->GetFrameName() ==
          content::kCobaltSplashMainFrameName) {
    // Don't observe WebContents if it's splash screen.
    VLOG(1) << "NativeSplash: Skip observing WebContents for "
               "kCobaltSplashMainFrameName.";
    return;
  }
  VLOG(1) << "NativeSplash: Observing main frame WebContents.";
  web_contents_observer_.reset(new CobaltWebContentsObserver(web_contents));
  if (base::FeatureList::IsEnabled(features::kCobaltPageLoadMetrics)) {
    InitializePageLoadMetricsForWebContents(web_contents);
  }
  // Initialize the lifecycle tracker for this WebContents to ensure we track
  // and register its frames (including the main frame) for lifecycle events
  // from the very start.
  CobaltLifecycleManager::GetInstance()->InitializeTracker(web_contents);
#if BUILDFLAG(IS_STARBOARD)
  // Reset first so the previous bridge unregisters from the platform before
  // the new one registers.
  media_session_bridge_.reset();
  media_session_bridge_ =
      MediaSessionExtensionBridge::MaybeCreate(web_contents);
#endif  // BUILDFLAG(IS_STARBOARD)
#if BUILDFLAG(USE_EVERGREEN)
  // Create the updater module singleton if not already created.
  auto* storage_partition =
      web_contents->GetPrimaryMainFrame()->GetStoragePartition();
  if (storage_partition && !updater::UpdaterModule::GetInstance()) {
    if (SbSystemGetExtension(kCobaltExtensionInstallationManagerName)) {
      LOG(INFO) << "Creating UpdaterModule singleton.";
      updater::UpdaterModule::CreateInstance(
          storage_partition->GetURLLoaderFactoryForBrowserProcess(),
          GetUserAgent(), updater::kDefaultUpdateCheckDelay);
    } else {
      LOG(INFO) << "Evergreen Lite mode detected, disabling UpdaterModule.";
    }
  }
#endif
}

void CobaltContentBrowserClient::RegisterBrowserInterfaceBindersForFrame(
    content::RenderFrameHost* render_frame_host,
    mojo::BinderMapWithContext<content::RenderFrameHost*>* map) {
  CHECK_CALLED_ON_VALID_THREAD(thread_checker_);
  PopulateCobaltFrameBinders(startup_timestamp_, render_frame_host, map);
  ShellContentBrowserClient::RegisterBrowserInterfaceBindersForFrame(
      render_frame_host, map);
}

void CobaltContentBrowserClient::ExposeInterfacesToRenderer(
    service_manager::BinderRegistry* registry,
    blink::AssociatedInterfaceRegistry* associated_registry,
    content::RenderProcessHost* render_process_host) {
  ShellContentBrowserClient::ExposeInterfacesToRenderer(
      registry, associated_registry, render_process_host);
  registry->AddInterface<cobalt::mojom::H5vccSettings>(
      base::BindRepeating(&H5vccSettingsImpl::Create),
      base::SingleThreadTaskRunner::GetCurrentDefault());
}

void CobaltContentBrowserClient::
    RegisterAssociatedInterfaceBindersForRenderFrameHost(
        content::RenderFrameHost& render_frame_host,
        blink::AssociatedInterfaceRegistry& associated_registry) {
  ShellContentBrowserClient::
      RegisterAssociatedInterfaceBindersForRenderFrameHost(render_frame_host,
                                                           associated_registry);
  if (!base::FeatureList::IsEnabled(features::kCobaltPageLoadMetrics)) {
    return;
  }
  associated_registry.AddInterface<page_load_metrics::mojom::PageLoadMetrics>(
      base::BindRepeating(
          [](content::RenderFrameHost* render_frame_host,
             mojo::PendingAssociatedReceiver<
                 page_load_metrics::mojom::PageLoadMetrics> receiver) {
            page_load_metrics::MetricsWebContentsObserver::BindPageLoadMetrics(
                std::move(receiver), render_frame_host);
          },
          &render_frame_host));
}

void CobaltContentBrowserClient::WillCreateURLLoaderFactory(
    content::BrowserContext* browser_context,
    content::RenderFrameHost* frame,
    int render_process_id,
    URLLoaderFactoryType type,
    const url::Origin& request_initiator,
    const net::IsolationInfo& isolation_info,
    std::optional<int64_t> navigation_id,
    ukm::SourceIdObj ukm_source_id,
    network::URLLoaderFactoryBuilder& factory_builder,
    mojo::PendingRemote<network::mojom::TrustedURLLoaderHeaderClient>*
        header_client,
    bool* bypass_redirect_checks,
    bool* disable_secure_dns,
    network::mojom::URLLoaderFactoryOverridePtr* factory_override,
    scoped_refptr<base::SequencedTaskRunner> navigation_response_task_runner) {
  if (base::FeatureList::IsEnabled(features::kCobaltSkipTrustedHeaderClient)) {
    // With kCobaltSkipTrustedHeaderClient, the network service adds the client
    // hint headers itself (see ConfigureNetworkContextParams()).
    return;
  }
  if (header_client) {
    mojo::MakeSelfOwnedReceiver(
        std::make_unique<browser::CobaltTrustedURLLoaderHeaderClient>(),
        header_client->InitWithNewPipeAndPassReceiver());
  }
}

void CobaltContentBrowserClient::FlushCookiesAndLocalStorageOnPause() {
  CHECK_CALLED_ON_VALID_THREAD(thread_checker_);
  stability_pma_paused_ = true;
  if (stability_pma_flush_controller_) {
    stability_pma_flush_controller_->OnAppPaused();
  }
  auto start_time = std::make_unique<base::ElapsedTimer>();
  FlushCookiesAndLocalStorage(base::BindOnce(
      [](std::unique_ptr<base::ElapsedTimer> timer) {
        // Note: Cobalt.Storage.OnPause.FlushDuration measures the cookie store
        // flush completion duration. storage_partition->Flush() initiates
        // localStorage commit asynchronously on the background database thread
        // without a completion callback; LocalStorage commit latency and syncs
        // are monitored separately via
        // Cobalt.Storage.LocalStorage.CommitDuration.
        UMA_HISTOGRAM_TIMES("Cobalt.Storage.OnPause.FlushDuration",
                            timer->Elapsed());
        // Sequence the stability PMA atomic flush after the cookie store flush
        // completes so it does not contend on half-duplex eMMC with
        // OnPause.FlushDuration.
        if (auto* client = CobaltContentBrowserClient::Get()) {
          if (auto* flusher = client->stability_pma_flush_controller()) {
            flusher->RequestFlush();
          }
        }
      },
      std::move(start_time)));
  // Experiment (b/576795220): also persist HttpServerProperties (Alt-Svc,
  // broken-QUIC marks), which is otherwise written on a 60 s timer that a
  // background kill does not honor. This lives here rather than in
  // DispatchBlur() so that both the Activity (DispatchBlur) and the Starboard
  // (AppEventRunner::DoBlur) lifecycle paths reach it; platform targeting is
  // left to the Finch study.
  if (base::FeatureList::IsEnabled(
          features::kCobaltFlushHttpServerPropertiesOnPause)) {
    FlushHttpServerProperties(base::BindOnce(
        [](std::unique_ptr<base::ElapsedTimer> timer, bool flushed) {
          UMA_HISTOGRAM_BOOLEAN(
              "Cobalt.Storage.OnPause.HttpServerPropertiesFlushed", flushed);
          // Only time real writes; a no-op flush would record ~0 ms and hide
          // the tail.
          if (flushed) {
            UMA_HISTOGRAM_TIMES(
                "Cobalt.Storage.OnPause.HttpServerPropertiesFlushDuration",
                timer->Elapsed());
          }
        },
        std::make_unique<base::ElapsedTimer>()));
  }
}

StabilityPmaFlushController*
CobaltContentBrowserClient::InitStabilityPmaFlushController() {
  CHECK_CALLED_ON_VALID_THREAD(thread_checker_);
  stability_pma_flush_controller_ =
      std::make_unique<StabilityPmaFlushController>(
          /*initially_paused=*/stability_pma_paused_);
  return stability_pma_flush_controller_.get();
}

void CobaltContentBrowserClient::DestroyStabilityPmaFlushController() {
  CHECK_CALLED_ON_VALID_THREAD(thread_checker_);
  stability_pma_flush_controller_.reset();
}

StabilityPmaFlushController*
CobaltContentBrowserClient::stability_pma_flush_controller() {
  CHECK_CALLED_ON_VALID_THREAD(thread_checker_);
  return stability_pma_flush_controller_.get();
}

void CobaltContentBrowserClient::ResumeStabilityPmaFlushTimer() {
  CHECK_CALLED_ON_VALID_THREAD(thread_checker_);
  stability_pma_paused_ = false;
  if (stability_pma_flush_controller_) {
    stability_pma_flush_controller_->OnAppResumed();
  }
}

void CobaltContentBrowserClient::DispatchBlur() {
  if (web_contents_observer_) {
    auto* web_contents = web_contents_observer_->web_contents();
    if (web_contents) {
      web_contents->GetRenderViewHost()->GetWidget()->Blur();
    }
  }
  FlushCookiesAndLocalStorageOnPause();
}

void CobaltContentBrowserClient::DispatchFocus() {
  if (web_contents_observer_) {
    auto* web_contents = web_contents_observer_->web_contents();
    if (web_contents) {
      web_contents->GetRenderViewHost()->GetWidget()->Focus();
    }
  }
  ResumeStabilityPmaFlushTimer();
}

void CobaltContentBrowserClient::FlushPageLoadMetrics() {
  if (web_contents_observer_) {
    cobalt::FlushPageLoadMetrics(web_contents_observer_->web_contents());
  }
}

void CobaltContentBrowserClient::AddPendingWindowReceiver(
    mojo::PendingReceiver<cobalt::media::mojom::PlatformWindowProvider>
        receiver) {
  if (cached_sb_window_) {
    BindPlatformWindowProviderService(cached_sb_window_, std::move(receiver));
  } else {
    pending_window_receivers_.push_back(std::move(receiver));
  }
}

uint64_t CobaltContentBrowserClient::GetSbWindowHandle() const {
  return cached_sb_window_;
}

void CobaltContentBrowserClient::OnSbWindowCreated(SbWindow window) {
  // TODO: b/476434249 - Revisit if Cobalt supports multiple tabs/windows. This
  // assumes only single PlatformWindowStarboard() in Cobalt.
  CHECK(!cached_sb_window_);
  cached_sb_window_ = reinterpret_cast<uint64_t>(window);
#if BUILDFLAG(IS_STARBOARD)
  h5vcc_system::H5vccSystemImpl::SetPrimarySbWindow(window);
#endif
  for (auto& receiver : pending_window_receivers_) {
    BindPlatformWindowProviderService(cached_sb_window_, std::move(receiver));
  }
  pending_window_receivers_.clear();
}

void CobaltContentBrowserClient::OnSbWindowDestroyed(SbWindow window) {
  DCHECK_EQ(cached_sb_window_, reinterpret_cast<uint64_t>(window));
  cached_sb_window_ = 0;
#if BUILDFLAG(IS_STARBOARD)
  h5vcc_system::H5vccSystemImpl::SetPrimarySbWindow(kSbWindowInvalid);
#endif
}

content::StoragePartition*
CobaltContentBrowserClient::GetPrimaryStoragePartition() {
  if (!web_contents_observer_) {
    return nullptr;
  }
  auto* web_contents = web_contents_observer_->web_contents();
  if (!web_contents) {
    return nullptr;
  }
  content::RenderFrameHost* rfh = web_contents->GetPrimaryMainFrame();
  if (!rfh) {
    return nullptr;
  }
  return rfh->GetStoragePartition();
}

void CobaltContentBrowserClient::FlushCookiesAndLocalStorage(
    base::OnceClosure callback) {
  content::StoragePartition* storage_partition = GetPrimaryStoragePartition();
  if (!storage_partition) {
    std::move(callback).Run();
    return;
  }
  // Flushes localStorage asynchronously on the background database thread.
  storage_partition->Flush();
  auto* cookie_manager = storage_partition->GetCookieManagerForBrowserProcess();
  if (!cookie_manager) {
    std::move(callback).Run();
    return;
  }
  // Flushes cookies; invokes callback upon SQLite commit completion.
  cookie_manager->FlushCookieStore(std::move(callback));
}

void CobaltContentBrowserClient::FlushHttpServerProperties(
    base::OnceCallback<void(bool flushed)> callback) {
  content::StoragePartition* storage_partition = GetPrimaryStoragePartition();
  if (!storage_partition) {
    std::move(callback).Run(/*flushed=*/false);
    return;
  }
  network::mojom::NetworkContext* network_context =
      storage_partition->GetNetworkContext();
  if (!network_context) {
    std::move(callback).Run(/*flushed=*/false);
    return;
  }
  network_context->FlushHttpServerProperties(std::move(callback));
}

#if BUILDFLAG(FIELDTRIAL_TESTING_ENABLED)
namespace {
bool ShouldUseFieldTrialTestingConfig(const base::CommandLine& command_line) {
  // Explicit opt-in always wins, regardless of build type.
  const bool explicitly_enabled =
      command_line.HasSwitch(
          variations::switches::kEnableFieldTrialTestingConfig) ||
      command_line.GetSwitchValueASCII(
          variations::switches::kEnableBenchmarking) ==
          variations::switches::kEnableFieldTrialTestingConfig;
  if (explicitly_enabled) {
    return true;
  }

#if defined(OFFICIAL_BUILD)
  // Official builds that compile the testing config in (qa) default to off,
  // so on-device tests exercise the persisted Finch experiment config. Gold
  // builds never reach this function: the testing config is compiled out.
  return false;
#else
  // Non-official (debug/devel) builds default to on, unless explicitly
  // disabled or pointed at a custom variations server.
  const bool explicitly_disabled =
      command_line.HasSwitch(
          variations::switches::kDisableFieldTrialTestingConfig) ||
      command_line.HasSwitch(variations::switches::kVariationsServerURL);
  return !explicitly_disabled;
#endif  // defined(OFFICIAL_BUILD)
}
}  // namespace
#endif  // BUILDFLAG(FIELDTRIAL_TESTING_ENABLED)

void CobaltContentBrowserClient::SetUpCobaltFeaturesAndParams(
    base::FeatureList* feature_list) {
  auto* global_features = GlobalFeatures::GetInstance();
  auto* experiment_config_manager =
      global_features->experiment_config_manager();
  const base::CommandLine& command_line =
      *base::CommandLine::ForCurrentProcess();
#if BUILDFLAG(FIELDTRIAL_TESTING_ENABLED)
  if (ShouldUseFieldTrialTestingConfig(command_line)) {
    LOG(INFO) << "Applying FieldTrialTestingConfig.";
    experiment_config_manager->RecordFieldTrialTestingConfigApplied();
    variations::AssociateDefaultFieldTrialConfig(
        base::DoNothing(),
        variations::ClientFilterableState::GetCurrentPlatform(),
        variations::Study::TV, feature_list);
    return;
  }
#else
  // The testing config is compiled out of this build (gold), so the switch
  // cannot be honored. Warn and fall through to the persisted Finch config.
  if (command_line.HasSwitch(
          variations::switches::kEnableFieldTrialTestingConfig)) {
    LOG(WARNING) << "--" << variations::switches::kEnableFieldTrialTestingConfig
                 << " was passed, but the field trial testing config was "
                    "excluded from the build.";
  }
#endif  // BUILDFLAG(FIELDTRIAL_TESTING_ENABLED)

  // All Cobalt features are associated with the same field trial. This is for
  // easier feature param lookup.
  base::FieldTrial* cobalt_field_trial = base::FieldTrialList::CreateFieldTrial(
      kCobaltExperimentName, kCobaltGroupName);
  CHECK(cobalt_field_trial) << "Unexpected name conflict.";

  // It is critical that GetExperimentConfigType() is evaluated after
  // InstantiateFieldTrialList(), because the latter triggers
  // CleanExitBeacon::Initialize(), which reads the 'Variations' beacon file
  // from DIR_CACHE and increments/syncs the crash streak into
  // metrics_local_state.
  // ExperimentConfigManager can then see the true crash streak and fall back
  // to Safe Mode when needed.
  auto config_type = experiment_config_manager->GetExperimentConfigType();
  if (config_type == ExperimentConfigType::kEmptyConfig) {
    return;
  }

  global_features->InitializeActiveConfigData(config_type);
  auto* experiment_config = global_features->experiment_config();
  const bool use_safe_config =
      (config_type == ExperimentConfigType::kSafeConfig);

  const base::DictValue& feature_map = experiment_config->GetDict(
      use_safe_config ? kSafeConfigFeatures : kExperimentConfigFeatures);
  const base::DictValue& param_map = experiment_config->GetDict(
      use_safe_config ? kSafeConfigFeatureParams
                      : kExperimentConfigFeatureParams);

  size_t features_applied = 0;
  for (const auto feature_name_and_value : feature_map) {
    if (feature_name_and_value.second.is_bool()) {
      auto override_value =
          feature_name_and_value.second.GetBool()
              ? base::FeatureList::OverrideState::OVERRIDE_ENABLE_FEATURE
              : base::FeatureList::OverrideState::OVERRIDE_DISABLE_FEATURE;
      feature_list->RegisterFieldTrialOverride(
          feature_name_and_value.first, override_value, cobalt_field_trial);
      features_applied++;
    } else {
      LOG(ERROR) << "Failed to apply override for feature "
                 << feature_name_and_value.first;
      base::debug::DumpWithoutCrashing();
    }
  }
  const bool has_invalid_feature_type = feature_map.size() != features_applied;
  base::UmaHistogramBoolean("Cobalt.Finch.HasInvalidFeatureType",
                            has_invalid_feature_type);
  base::UmaHistogramCounts100("Cobalt.Finch.NumFeaturesApplied",
                              static_cast<int>(features_applied));

  size_t params_applied = 0;
  base::FieldTrialParams params;
  for (const auto param_name_and_value : param_map) {
    if (param_name_and_value.second.is_string()) {
      params.emplace(param_name_and_value.first,
                     param_name_and_value.second.GetString());
      params_applied++;
    } else {
      LOG(ERROR) << "Failed to associate field trial param "
                 << param_name_and_value.first << " with string value "
                 << param_name_and_value.second;
      base::debug::DumpWithoutCrashing();
    }
  }
  const bool has_invalid_param_type = param_map.size() != params_applied;
  base::UmaHistogramBoolean("Cobalt.Finch.HasInvalidParamType",
                            has_invalid_param_type);
  base::UmaHistogramCounts100("Cobalt.Finch.NumParamsApplied",
                              static_cast<int>(params_applied));
  base::AssociateFieldTrialParams(kCobaltExperimentName, kCobaltGroupName,
                                  params);
}

void CobaltContentBrowserClient::CreateFeatureListAndFieldTrials() {
  auto* global_features = GlobalFeatures::GetInstance();
  global_features->metrics_services_manager()->InstantiateFieldTrialList();
  // Mark the session as unclean at startup. If the session exits cleanly, it
  // will be marked as clean in CobaltMetricsServiceClient's destructor.
  global_features->metrics_services_manager_client()
      ->GetMetricsStateManager()
      ->LogHasSessionShutdownCleanly(false, false);

  auto feature_list = std::make_unique<base::FeatureList>();

  auto accessor = feature_list->ConstructAccessor();
  GlobalFeatures::GetInstance()->set_accessor(std::move(accessor));

  const base::CommandLine& command_line =
      *base::CommandLine::ForCurrentProcess();

  if (command_line.HasSwitch(switches::kEnableH5vccSettings)) {
    ParseAndApplyH5vccSettings(
        command_line.GetSwitchValueASCII(switches::kEnableH5vccSettings),
        global_features);
  }
  // Overrides for content/common and lower layers' switches.
  std::vector<base::FeatureList::FeatureOverrideInfo> feature_overrides =
      content::GetSwitchDependentFeatureOverrides(command_line);

  feature_list->InitFromCommandLine(
      command_line.GetSwitchValueASCII(::switches::kEnableFeatures),
      command_line.GetSwitchValueASCII(::switches::kDisableFeatures));

  // This needs to happen here: After the InitFromCommandLine() call,
  // because the explicit cmdline --disable-features and --enable-features
  // should take precedence over these extra overrides. Before the call to
  // SetInstance(), because overrides cannot be registered after the FeatureList
  // instance is set.
  feature_list->RegisterExtraFeatureOverrides(feature_overrides);

  SetUpCobaltFeaturesAndParams(feature_list.get());

  base::FeatureList::SetInstance(std::move(feature_list));
  UMA_HISTOGRAM_BOOLEAN(
      "Cobalt.Features.TestFinchFeature",
      base::FeatureList::IsEnabled(features::kTestFinchFeature));
  base::UmaHistogramSparse("Cobalt.Features.TestFinchFeatureParam",
                           base::Hash(features::kTestFinchFeatureParam.Get()));
  LOG(INFO) << "CobaltCommandLine: enable_features=["
            << command_line.GetSwitchValueASCII(::switches::kEnableFeatures)
            << "], disable_features=["
            << command_line.GetSwitchValueASCII(::switches::kDisableFeatures)
            << "], enable_h5vcc_settings=["
            << command_line.GetSwitchValueASCII(switches::kEnableH5vccSettings)
            << "]";
  LOG(INFO) << "CobaltCommandLine: "
            << CommandLineSwitchesToString(
                   *base::CommandLine::ForCurrentProcess());

  // Push the initialized features and params down to Starboard.
  features::InitializeStarboardFeatures();
}

#if !BUILDFLAG(IS_ANDROIDTV)
// TODO: b/411198914 - Consider making this implementation platform-agnostic by
// using the mojom::CrashAnnotator interface.
void CobaltContentBrowserClient::SetUserAgentCrashAnnotation() {
  std::string user_agent_string = GetUserAgent();
  if (user_agent_string.empty()) {
    LOG(ERROR) << "Not setting the user agent annotation because the string is "
               << "empty";
    return;
  }

#if BUILDFLAG(IS_STARBOARD)
  auto crash_handler_extension =
      static_cast<const CobaltExtensionCrashHandlerApi*>(
          SbSystemGetExtension(kCobaltExtensionCrashHandlerName));
  if (crash_handler_extension && crash_handler_extension->version >= 2) {
    crash_handler_extension->SetString(kUserAgentAnnotationKey,
                                       user_agent_string.c_str());
  } else {
    LOG(ERROR) << "The plaform does not implement (the required version of) "
               << "the CrashHandler Starboard extension; not setting the user "
               << "agent annotation";
  }
#elif BUILDFLAG(IS_IOS_TVOS)
  cobalt::browser::CobaltCrashAnnotations::GetInstance()->SetAnnotation(
      kUserAgentAnnotationKey, user_agent_string);
#endif  // BUILDFLAG(IS_STARBOARD)
}
#endif  // !BUILDFLAG(IS_ANDROIDTV)

}  // namespace cobalt
