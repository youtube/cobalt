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

#ifndef COBALT_BROWSER_COBALT_CONTENT_BROWSER_CLIENT_H_
#define COBALT_BROWSER_COBALT_CONTENT_BROWSER_CLIENT_H_

<<<<<<< ours
=======
#include <atomic>
#include <cstdint>
>>>>>>> theirs
#include <optional>
#include <string_view>

#include "cobalt/browser/client_hint_headers/cobalt_trusted_url_loader_header_client.h"
#include "cobalt/common/cobalt_thread_checker.h"
#include "cobalt/media/service/mojom/platform_window_provider.mojom.h"
#include "cobalt/shell/browser/shell_content_browser_client.h"
#include "content/public/browser/devtools_manager_delegate.h"
#include "content/public/browser/generated_code_cache_settings.h"
#include "mojo/public/cpp/bindings/pending_receiver.h"
#include "starboard/window.h"
#include "storage/browser/quota/quota_settings.h"

#if BUILDFLAG(IS_STARBOARD)
#include "ui/ozone/platform/starboard/platform_window_starboard.h"
#endif  // BUILDFLAG(IS_STARBOARD)

namespace base {
class CommandLine;
}  // namespace base

class PrefService;

namespace content {
class BrowserMainParts;
class RenderFrameHost;
class RenderProcessHost;
class StoragePartition;
class WebContents;
}  // namespace content

namespace metrics_services_manager {
class MetricsServicesManager;
}  // namespace metrics_services_manager

namespace storage {
class QuotaDeviceInfoHelper;
}  // namespace storage

namespace mojo {
template <typename>
class BinderMapWithContext;
}  // namespace mojo

namespace cobalt {

class GlobalFeatures;
class CobaltMetricsServicesManagerClient;
class CobaltWebContentsObserver;
#if BUILDFLAG(IS_STARBOARD)
class MediaSessionExtensionBridge;
#endif  // BUILDFLAG(IS_STARBOARD)

void ParseAndApplyH5vccSettingsForTesting(std::string_view settings_value,
                                          GlobalFeatures* global_features);

inline constexpr base::FilePath::CharType kSCTAuditingPendingReportsFileName[] =
    FILE_PATH_LITERAL("SCT Auditing Pending Reports");
inline constexpr base::FilePath::CharType kTrustTokenFilename[] =
    FILE_PATH_LITERAL("Trust Tokens");

// This class allows Cobalt to inject specific logic in the business of the
// browser (i.e. of Content), for example for startup or to override the UA.
// TODO(b/390021478): In time CobaltContentBrowserClient should derive and
// implement ContentBrowserClient, since ShellContentBrowserClient is more like
// a demo around Content.
class CobaltContentBrowserClient : public content::ShellContentBrowserClient {
 public:
  explicit CobaltContentBrowserClient(std::optional<int64_t> startup_timestamp,
                                      const std::string& deep_link,
                                      bool is_visible = true);

  CobaltContentBrowserClient(const CobaltContentBrowserClient&) = delete;
  CobaltContentBrowserClient& operator=(const CobaltContentBrowserClient&) =
      delete;

  ~CobaltContentBrowserClient() override;

  static CobaltContentBrowserClient* Get();

#if BUILDFLAG(IS_ANDROID) || BUILDFLAG(IS_STARBOARD)
#if BUILDFLAG(IS_ANDROID)
  // Display-compositor shader cache; its location follows
  // kCobaltStorageCleanup. With kCobaltGpuShaderDiskCache on, GpuHostImpl only
  // opens the GrShaderCache, so this cache is never created.
  base::FilePath GetShaderDiskCacheDirectory() override;
#endif  // BUILDFLAG(IS_ANDROID)
  // Only Skia's GrShaderCache is persisted (see kCobaltGpuShaderDiskCache),
  // and only under base::DIR_CACHE. Android: empty unless
  // kCobaltGpuShaderDiskCache is enabled. Starboard: always set; the cache
  // itself is only opened for preload launches.
  base::FilePath GetGrShaderDiskCacheDirectory() override;
#endif  // BUILDFLAG(IS_ANDROID) || BUILDFLAG(IS_STARBOARD)

  // ShellContentBrowserClient overrides.
  std::unique_ptr<content::VideoOverlayWindow>
  CreateWindowForVideoPictureInPicture(
      content::VideoPictureInPictureWindowController* controller) override;
  std::unique_ptr<content::BrowserMainParts> CreateBrowserMainParts(
      bool is_integration_test) override;
  std::unique_ptr<content::DevToolsManagerDelegate>
  CreateDevToolsManagerDelegate() override;
  void CreateThrottlesForNavigation(
      content::NavigationThrottleRegistry& registry) override;
  content::GeneratedCodeCacheSettings GetGeneratedCodeCacheSettings(
      content::BrowserContext* context) override;
  std::string GetApplicationLocale() override;
  std::string GetUserAgent() override;
  blink::UserAgentMetadata GetUserAgentMetadata() override;
  content::StoragePartitionConfig GetStoragePartitionConfigForSite(
      content::BrowserContext* browser_context,
      const GURL& site) override;
  void ConfigureNetworkContextParams(
      content::BrowserContext* context,
      bool in_memory,
      const base::FilePath& relative_partition_path,
      network::mojom::NetworkContextParams* network_context_params,
      cert_verifier::mojom::CertVerifierCreationParams*
          cert_verifier_creation_params) override;
  bool AllowCompressionDictionaryTransport(
      content::BrowserContext* context) override;
  void GetCacheQuotaSettings(
      content::BrowserContext* browser_context,
      const base::FilePath& cache_path,
      ::storage::OptionalQuotaSettingsCallback callback) override;

  // Service Worker and CacheStorage per-origin quota (6 MiB) and pool size
  // (12 MiB, sized to 2x per-origin quota so single-origin usage stays below
  // QuotaTemporaryStorageEvictor's 70% pool eviction threshold).
  static constexpr uint32_t kCacheStorageQuotaBytes = 6 * 1024 * 1024;
  static constexpr uint32_t kCacheStoragePoolToQuotaRatio = 2;
  static constexpr uint32_t kCacheStoragePoolSizeBytes =
      kCacheStorageQuotaBytes * kCacheStoragePoolToQuotaRatio;

  static std::optional<::storage::QuotaSettings>
  CalculateCacheQuotaSettingsForTesting(
      const base::FilePath& cache_path,
      ::storage::QuotaDeviceInfoHelper* device_info_helper);
  void OverrideWebPreferences(content::WebContents* web_contents,
                              content::SiteInstance& main_frame_site,
                              blink::web_pref::WebPreferences* prefs) override;
  void OnWebContentsCreated(content::WebContents* web_contents) override;
  void RegisterBrowserInterfaceBindersForFrame(
      content::RenderFrameHost* render_frame_host,
      mojo::BinderMapWithContext<content::RenderFrameHost*>* binder_map)
      override;
  void ExposeInterfacesToRenderer(
      service_manager::BinderRegistry* registry,
      blink::AssociatedInterfaceRegistry* associated_registry,
      content::RenderProcessHost* render_process_host) override;

  // Initializes all necessary parameters to create the feature list and calls
  // base::FeatureList::SetInstance() to set the global instance.
  void CreateFeatureListAndFieldTrials() override;

  // Read from the experiment config, override features, and associate feature
  // params for Cobalt experiments.
  void SetUpCobaltFeaturesAndParams(base::FeatureList* feature_list);

  void WillCreateURLLoaderFactory(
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
      scoped_refptr<base::SequencedTaskRunner> navigation_response_task_runner)
      override;

  // Returns the StoragePartition of the primary main frame, or nullptr if there
  // is no WebContents yet.
  content::StoragePartition* GetPrimaryStoragePartition();

  // Flushes dirty cookies and localStorage when backgrounding/exiting.
  // Note: the completion callback is invoked when the cookie store flush
  // completes; localStorage flush runs asynchronously on the background DB
  // thread.
  void FlushCookiesAndLocalStorage(base::OnceClosure = base::DoNothing());
  // Triggers FlushCookiesAndLocalStorage and records
  // Cobalt.Storage.OnPause.FlushDuration.
  void FlushCookiesAndLocalStorageOnPause();
  // Writes HttpServerProperties to disk now and runs |callback| once it has
  // been committed; |flushed| is true if an update was pending. See
  // features::kCobaltFlushHttpServerPropertiesOnPause.
  void FlushHttpServerProperties(
      base::OnceCallback<void(bool flushed)> callback);
  void DispatchBlur();
  void DispatchFocus();

  void AddPendingWindowReceiver(
      mojo::PendingReceiver<cobalt::media::mojom::PlatformWindowProvider>
          receiver);
  uint64_t GetSbWindowHandle() const { return cached_sb_window_; }

  // Outcome of additive DIR_CACHE quota validation on non-Android platforms.
  // These values are persisted to logs. Entries should not be renumbered and
  // numeric values should never be reused. Must match
  // CobaltCacheQuotaAllocationOutcome in
  // tools/metrics/histograms/metadata/cobalt/enums.xml.
  enum class CacheQuotaAllocationOutcome {
    kExactMatch = 0,
    kUnderBudgetAddedToHttp = 1,
    kOverBudgetResetToDefaults = 2,
    kUnsupportedPlatformBudget = 3,
    kMaxValue = kUnsupportedPlatformBudget,
  };

  struct CacheQuotas {
    uint32_t http_cache_bytes = 0;
    uint32_t js_code_cache_bytes = 0;
    uint32_t gpu_shader_cache_bytes = 0;
    uint32_t excess_bytes = 0;
    uint32_t platform_budget_bytes = 0;
    CacheQuotaAllocationOutcome outcome =
        CacheQuotaAllocationOutcome::kExactMatch;
  };

  // Resolves non-Android DIR_CACHE quotas additively against
  // `total_dir_budget_bytes`. Budgets below 24 MiB are treated as 24 MiB with
  // an error log. If the sum exceeds the effective budget, all configurable
  // quotas reset to defaults; any remaining excess below the effective budget
  // is added to the HTTP cache quota.
  static CacheQuotas ResolveCacheQuotas(uint32_t total_dir_budget_bytes,
                                        bool is_visible,
                                        const base::CommandLine& command_line,
                                        bool log_warnings_and_errors = true);

  void SetStartupCacheQuotas(const CacheQuotas& quotas);
  CacheQuotas GetResolvedCacheQuotas() const;

<<<<<<< ours
=======
  // Populates `network_context_params->http_cache_max_size` using the platform
  // default, `kCobaltHttpCacheQuota` Finch configuration, and any explicit
  // `--max-http-cache-size` command-line override.
  static void ConfigureHttpCacheMaxSize(
      bool in_memory,
      uint32_t total_dir_budget_bytes,
      network::mojom::NetworkContextParams* network_context_params,
      bool is_visible = false);

>>>>>>> theirs
  // Populates `network_context_params->initial_ssl_config` with Cobalt's
  // disabled TLS cipher suites.
  static void ConfigureSSLConfig(
      network::mojom::NetworkContextParams* network_context_params);

  // Populates `network_context_params->cobalt_extra_request_headers` from
  // `CobaltHeaderValueProvider` when `kCobaltSkipTrustedHeaderClient` is
  // enabled.
  static void PopulateCobaltExtraRequestHeaders(
      network::mojom::NetworkContextParams* network_context_params);

#if !BUILDFLAG(IS_ANDROIDTV)
  void SetUserAgentCrashAnnotation();
#endif  // !BUILDFLAG(IS_ANDROIDTV)

 private:
  void DispatchEvent(const std::string&, base::OnceClosure);
  void OnSbWindowCreated(SbWindow window);
  void OnSbWindowDestroyed(SbWindow window);
  const std::optional<int64_t> startup_timestamp_;
  const std::string deep_link_;
  bool is_visible_;
  std::optional<CacheQuotas> startup_cache_quotas_;

  std::unique_ptr<CobaltWebContentsObserver> web_contents_observer_;
#if BUILDFLAG(IS_STARBOARD)
  // Connects the main WebContents' MediaSession to the platform's Starboard
  // MediaSession extension, if the platform provides one.
  std::unique_ptr<MediaSessionExtensionBridge> media_session_bridge_;
#endif  // BUILDFLAG(IS_STARBOARD)

  uint64_t cached_sb_window_ = 0;
  std::vector<
      mojo::PendingReceiver<cobalt::media::mojom::PlatformWindowProvider>>
      pending_window_receivers_;

  COBALT_THREAD_CHECKER(thread_checker_);

  base::WeakPtrFactory<CobaltContentBrowserClient> weak_factory_{this};
};

}  // namespace cobalt

#endif  // COBALT_BROWSER_COBALT_CONTENT_BROWSER_CLIENT_H_
