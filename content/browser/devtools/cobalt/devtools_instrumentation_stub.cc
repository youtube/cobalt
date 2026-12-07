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

#include "content/browser/devtools/devtools_instrumentation.h"

#include "content/browser/renderer_host/render_frame_host_impl.h"
#include "content/public/browser/certificate_request_result_type.h"
#include "services/network/public/cpp/url_loader_completion_status.h"
#include "services/network/public/mojom/url_response_head.mojom.h"

namespace download {
struct DownloadCreateInfo;
class DownloadItem;
class DownloadUrlParameters;
}  // namespace download

namespace net {
class HttpRequestHeaders;
struct WebTransportError;
}  // namespace net

namespace network {
class URLLoaderFactoryBuilder;
}

namespace content {

class FencedFrame;
class FrameTree;
class NavigationThrottleRegistry;
class SignedExchangeEnvelope;
struct SignedExchangeError;
class BackForwardCacheCanStoreDocumentResult;
class BackForwardCacheCanStoreTreeResult;
struct PrerenderMismatchedHeaders;
using CertErrorCallback =
    base::RepeatingCallback<void(CertificateRequestResultType)>;

enum class InterestGroupAuctionEventType;
enum class InterestGroupAuctionFetchType;

class RenderProcessHost;
class StoragePartition;
class NavigationRequest;
class FrameTreeNode;
enum JavaScriptDialogType;
using JavaScriptDialogCallback =
    base::OnceCallback<void(bool, const std::u16string&)>;

namespace devtools_instrumentation {

WillCreateURLLoaderFactoryParams WillCreateURLLoaderFactoryParams::ForFrame(
    RenderFrameHostImpl* rfh) {
  return WillCreateURLLoaderFactoryParams(nullptr, {}, -1, nullptr);
}

WillCreateURLLoaderFactoryParams
WillCreateURLLoaderFactoryParams::ForServiceWorker(RenderProcessHost& rph,
                                                   int routing_id) {
  return WillCreateURLLoaderFactoryParams(nullptr, {}, -1, nullptr);
}

std::optional<WillCreateURLLoaderFactoryParams>
WillCreateURLLoaderFactoryParams::ForServiceWorkerMainScript(
    const ServiceWorkerContextWrapper* context_wrapper,
    std::optional<int64_t> version_id) {
  return std::nullopt;
}

std::optional<WillCreateURLLoaderFactoryParams>
WillCreateURLLoaderFactoryParams::ForSharedWorker(SharedWorkerHost* host) {
  return std::nullopt;
}

WillCreateURLLoaderFactoryParams
WillCreateURLLoaderFactoryParams::ForWorkerMainScript(
    DevToolsAgentHostImpl* agent_host,
    const base::UnguessableToken& worker_token,
    RenderFrameHostImpl& ancestor_render_frame_host) {
  return WillCreateURLLoaderFactoryParams(nullptr, {}, -1, nullptr);
}

WillCreateURLLoaderFactoryParams::WillCreateURLLoaderFactoryParams(
    DevToolsAgentHostImpl* agent_host,
    const base::UnguessableToken& devtools_token,
    int process_id,
    StoragePartition* storage_partition)
    : agent_host_(agent_host),
      devtools_token_(devtools_token),
      process_id_(process_id),
      storage_partition_(storage_partition) {
  (void)agent_host_;
  (void)devtools_token_;
  (void)process_id_;
  (void)storage_partition_;
}

bool WillCreateURLLoaderFactoryParams::Run(
    bool is_navigation,
    bool is_download,
    network::URLLoaderFactoryBuilder& factory_builder,
    network::mojom::URLLoaderFactoryOverridePtr* factory_override,
    mojo::PendingRemote<network::mojom::TrustedURLLoaderHeaderClient>*
        header_client) {
  return false;
}

bool ApplyNetworkCookieControlsOverrides(
    RenderFrameHostImpl& rfh,
    base::EnumSet<net::CookieSettingOverride,
                  (net::CookieSettingOverride)0,
                  (net::CookieSettingOverride)10>& overrides) {
  return false;
}

void WillSwapFrameTreeNode(FrameTreeNode& old_node, FrameTreeNode& new_node) {}

void OnNavigationEntryMarkedSkippable(const GURL& url,
                                      RenderFrameHostImpl* rfh) {}

void OnBackUINavigationWouldSkipAd(RenderFrameHostImpl* rfh) {}

void OnFetchKeepAliveRequestWillBeSent(
    FrameTreeNode* frame_tree_node,
    const std::string& request_id,
    const network::ResourceRequest& request,
    std::optional<std::pair<const GURL&,
                            const network::mojom::URLResponseHeadDevToolsInfo&>>
        redirect_info) {}

void OnFetchKeepAliveResponseReceived(
    FrameTreeNode* frame_tree_node,
    const std::string& request_id,
    const GURL& url,
    const network::mojom::URLResponseHead& response_head) {}

void OnFetchKeepAliveRequestComplete(
    FrameTreeNode* frame_tree_node,
    const std::string& request_id,
    const network::URLLoaderCompletionStatus& status) {}

bool ShouldBypassCSP(const NavigationRequest& nav_request) {
  return false;
}

void OnNavigationResponseReceived(
    const NavigationRequest& navigation_request,
    const network::mojom::URLResponseHead& response_head) {}

void ApplyNetworkRequestOverrides(
    FrameTreeNode* frame_tree_node,
    blink::mojom::BeginNavigationParams* begin_params,
    bool* report_raw_headers,
    std::optional<std::vector<net::SourceStreamType>>*
        devtools_accepted_stream_types,
    bool* devtools_user_agent_overridden,
    bool* devtools_accept_language_overridden,
    GURL* referrer_override) {}

DevtoolsOverriddenOutputParams ApplyEmulationOverrides(
    DevToolsAgentHostImpl* agent_host,
    net::HttpRequestHeaders* headers) {
  return DevtoolsOverriddenOutputParams();
}

void OnNavigationRequestWillBeSent(
    const NavigationRequest& navigation_request) {}

void DragEnded(FrameTreeNode& frame_tree_node) {}

void MaybeAssignResourceRequestId(FrameTreeNodeId frame_tree_node_id,
                                  const std::string& id,
                                  network::ResourceRequest& request) {}

void MaybeAssignResourceRequestId(FrameTreeNode* ftn,
                                  const std::string& id,
                                  network::ResourceRequest& request) {}

bool NeedInterestGroupAuctionEvents(FrameTreeNodeId frame_tree_node_id) {
  return false;
}

void OnInterestGroupAuctionEventOccurred(
    FrameTreeNodeId frame_tree_node_id,
    base::Time event_time,
    InterestGroupAuctionEventType type,
    const std::string& unique_auction_id,
    base::optional_ref<const std::string> parent_auction_id,
    const base::DictValue& auction_config) {}

void OnInterestGroupAuctionNetworkRequestCreated(
    FrameTreeNodeId frame_tree_node_id,
    InterestGroupAuctionFetchType type,
    const std::string& request_id,
    const std::vector<std::string>& devtools_auction_ids) {}

void DidUpdatePrefetchStatus(
    FrameTreeNode* ftn,
    const base::UnguessableToken& initiator_devtools_navigation_token,
    const GURL& prefetch_url,
    const base::UnguessableToken& preload_pipeline_id,
    PreloadingTriggeringOutcome status,
    PrefetchStatus prefetch_status,
    const std::string& request_id) {}

void DidUpdatePrerenderStatus(
    FrameTreeNodeId initiator_frame_tree_node_id,
    const base::UnguessableToken& initiator_devtools_navigation_token,
    blink::mojom::SpeculationAction action,
    const GURL& prerender_url,
    bool form_submission,
    std::optional<blink::mojom::SpeculationTargetHint> target_hint,
    const base::UnguessableToken& preload_pipeline_id,
    PreloadingTriggeringOutcome status,
    std::optional<PrerenderFinalStatus> prerender_status,
    std::optional<std::string> disallowed_mojo_interface,
    const std::vector<network::MismatchedHttpRequestHeader>*
        mismatched_headers) {}

void FencedFrameCreated(
    base::SafeRef<RenderFrameHostImpl> owner_render_frame_host,
    FencedFrame* fenced_frame) {}

bool ApplyUserAgentMetadataOverrides(
    FrameTreeNode* frame_tree_node,
    std::optional<blink::UserAgentMetadata>* override_out) {
  return false;
}

void WillBeginDownload(download::DownloadCreateInfo* info,
                       download::DownloadItem* item) {}

void OnFencedFrameReportRequestSent(
    FrameTreeNodeId initiator_frame_tree_node_id,
    const std::string& devtools_request_id,
    network::ResourceRequest& request,
    const std::string& event_data) {}

void OnFencedFrameReportResponseReceived(
    FrameTreeNodeId initiator_frame_tree_node_id,
    const std::string& devtools_request_id,
    const GURL& final_url,
    scoped_refptr<net::HttpResponseHeaders> headers) {}

bool ApplyNetworkCookieControlsOverrides(
    DevToolsAgentHostImpl* params,
    net::CookieSettingOverrides& overrides) {
  return false;
}

void WillSendFedCmNetworkRequest(FrameTreeNodeId frame_tree_node_id,
                                 const network::ResourceRequest& request) {}

void DidReceiveFedCmNetworkResponse(
    FrameTreeNodeId frame_tree_node_id,
    const std::string& request_id,
    const GURL& url,
    const network::mojom::URLResponseHead* response_head,
    const std::string& response_body,
    const network::URLLoaderCompletionStatus& status) {}

void BackForwardCacheNotUsed(
    const NavigationRequest* navigation_request,
    const BackForwardCacheCanStoreDocumentResult* can_store_file_result,
    const BackForwardCacheCanStoreTreeResult* can_store_tree_result) {}

void DidShowFedCmDialog(RenderFrameHost& render_frame_host) {}
void DidCloseFedCmDialog(RenderFrameHost& render_frame_host) {}

bool HandleCertificateError(WebContents* web_contents,
                            int cert_error,
                            const GURL& request_url,
                            CertErrorCallback callback) {
  return false;
}

void OnFrameTreeNodeDestroyed(FrameTreeNode& frame_tree_node) {}
void OnResetNavigationRequest(NavigationRequest* navigation_request) {}

void DidStartNavigating(FrameTreeNode& ftn,
                        const GURL& url,
                        const base::UnguessableToken& loader_id,
                        const blink::mojom::NavigationType& navigation_type) {}

void WillStartDragging(FrameTreeNode* frame_tree_node,
                       const DropData& drop_data,
                       mojo::StructPtr<blink::mojom::DragData> drag_data,
                       blink::DragOperationsMask ops,
                       bool* filtered) {}

void OnWorkerMainScriptLoadingFailed(
    const GURL& url,
    const base::UnguessableToken& worker_token,
    FrameTreeNode* frame_tree_node,
    RenderFrameHostImpl* render_frame_host,
    const network::URLLoaderCompletionStatus& status) {}

void OnServiceWorkerMainScriptRequestWillBeSent(
    const GlobalRenderFrameHostId& requesting_frame_id,
    const ServiceWorkerContextWrapper* context_wrapper,
    int64_t version_id,
    network::ResourceRequest& request) {}

void OnWorkerMainScriptRequestWillBeSent(
    RenderFrameHostImpl& ancestor_frame_host,
    DedicatedWorkerHost* creator_worker,
    const base::UnguessableToken& worker_token,
    network::ResourceRequest& request) {}

void DidChangeFrameLoadingState(FrameTreeNode& ftn) {}

void ApplyExtraHeadersForWebSocket(
    const GlobalRenderFrameHostId& frame_id,
    const std::optional<base::UnguessableToken>& devtools_worker_token,
    net::HttpRequestHeaders* headers) {}

void OnPrefetchActivationBeaconWillBeSent(
    FrameTreeNodeId frame_tree_node_id,
    const std::string& request_id,
    const network::ResourceRequest& request,
    std::optional<std::pair<const GURL&,
                            const network::mojom::URLResponseHeadDevToolsInfo&>>
        redirect_info) {}

void OnPrefetchActivationBeaconResponseReceived(
    FrameTreeNodeId frame_tree_node_id,
    const std::string& request_id,
    const GURL& url,
    const network::mojom::URLResponseHead& head) {}

void OnPrefetchActivationBeaconRequestComplete(
    FrameTreeNodeId frame_tree_node_id,
    const std::string& request_id,
    const network::URLLoaderCompletionStatus& status) {}

void OnAuctionWorkletNetworkRequestWillBeSent(
    FrameTreeNodeId frame_tree_node_id,
    const network::ResourceRequest& request,
    base::TimeTicks timestamp) {}

void OnAuctionWorkletNetworkResponseReceived(
    FrameTreeNodeId frame_tree_node_id,
    const std::string& request_id,
    const std::string& devtools_auction_id,
    const GURL& url,
    const network::mojom::URLResponseHead& head) {}

void OnServiceWorkerMainScriptFetchingFailed(
    const GlobalRenderFrameHostId& requesting_frame_id,
    const ServiceWorkerContextWrapper* context_wrapper,
    int64_t version_id,
    const std::string& request_id,
    const network::URLLoaderCompletionStatus& status,
    const network::mojom::URLResponseHead* response_head,
    const GURL& url) {}

void LogWorkletMessage(RenderFrameHostImpl& frame_host,
                       blink::mojom::ConsoleMessageLevel log_level,
                       const std::string& message) {}

void ApplyNetworkContextParamsOverrides(
    BrowserContext* browser_context,
    network::mojom::NetworkContextParams* network_context_params) {}

void OnWebTransportHandshakeFailed(
    RenderFrameHostImpl* frame_host,
    const GURL& url,
    const std::optional<net::WebTransportError>& error) {}

void WillSendFedCmRequest(RenderFrameHost& render_frame_host,
                          bool* intercept_request,
                          bool* is_disabled) {}

void OnNavigationRequestFailed(
    const NavigationRequest& navigation_request,
    const network::URLLoaderCompletionStatus& status) {}

void WillShowFedCmDialog(RenderFrameHost& render_frame_host, bool* intercept) {}

bool IsPrerenderAllowed(FrameTree& frame_tree) {
  return true;
}

void DidActivatePrerender(
    const NavigationRequest& navigation_request,
    const std::optional<base::UnguessableToken>& initiated_by_devtools_token) {}

void WillInitiatePrerender(FrameTree& frame_tree) {}

void ReportCookieIssue(
    RenderFrameHostImpl* render_frame_host,
    const mojo::StructPtr<network::mojom::CookieOrLineWithAccessResult>&
        cookie_with_access_result,
    const GURL& url,
    const net::SiteForCookies& site_for_cookies,
    blink::mojom::CookieOperation operation,
    const std::optional<std::string>& devtools_request_id,
    const std::optional<std::string>& devtools_client_security_state_issue_id) {
}

void CreateAndAddNavigationThrottles(NavigationThrottleRegistry& registry) {}

bool ShouldBypassCertificateErrors() {
  return false;
}

void ApplyAuctionNetworkRequestOverrides(
    FrameTreeNode* frame_tree_node,
    network::ResourceRequest* request,
    bool* network_instrumentation_enabled) {}

void OnAuctionWorkletNetworkRequestWillBeSent(
    FrameTreeNode* frame_tree_node,
    const std::string& request_id,
    const network::ResourceRequest& request) {}

void OnAuctionWorkletNetworkResponseReceived(
    FrameTreeNode* frame_tree_node,
    const std::string& request_id,
    const GURL& url,
    const network::mojom::URLResponseHead& response_head) {}

void OnAuctionWorkletNetworkRequestComplete(
    FrameTreeNode* frame_tree_node,
    const std::string& request_id,
    const network::URLLoaderCompletionStatus& status) {}

void OnAuctionWorkletNetworkRequestComplete(
    FrameTreeNodeId frame_tree_node_id,
    const std::string& request_id,
    const network::URLLoaderCompletionStatus& status) {}

void DidUpdateSpeculationCandidates(
    RenderFrameHost& frame,
    const std::vector<blink::mojom::SpeculationCandidatePtr>& candidates) {}

void OnSignedExchangeCertificateRequestSent(
    FrameTreeNode* frame_tree_node,
    const base::UnguessableToken& request_id,
    const base::UnguessableToken& loader_id,
    const network::ResourceRequest& request,
    const GURL& url) {}

void OnSignedExchangeCertificateResponseReceived(
    FrameTreeNode* frame_tree_node,
    const base::UnguessableToken& request_id,
    const base::UnguessableToken& loader_id,
    const GURL& url,
    const network::mojom::URLResponseHead& response_head) {}

void OnSignedExchangeCertificateRequestCompleted(
    FrameTreeNode* frame_tree_node,
    const base::UnguessableToken& request_id,
    const network::URLLoaderCompletionStatus& status) {}

void OnSignedExchangeReceived(
    FrameTreeNode* frame_tree_node,
    std::optional<const base::UnguessableToken> devtools_navigation_token,
    const GURL& outer_response_url,
    const network::mojom::URLResponseHead& outer_response_header,
    const std::optional<SignedExchangeEnvelope>& envelope,
    const scoped_refptr<net::X509Certificate>& certificate,
    const std::optional<net::SSLInfo>& ssl_info,
    const std::vector<SignedExchangeError>& errors) {}

void OnPrefetchRequestComplete(
    FrameTreeNode* frame_tree_node,
    const std::string& request_id,
    const network::URLLoaderCompletionStatus& status) {}

void OnPrefetchRequestWillBeSent(
    FrameTreeNode& frame_tree_node,
    const std::string& request_id,
    const GURL& initiator_url,
    const network::ResourceRequest& request,
    std::optional<std::pair<const GURL&,
                            const network::mojom::URLResponseHeadDevToolsInfo&>>
        redirect_info) {}

void OnPrefetchResponseReceived(
    FrameTreeNode* frame_tree_node,
    const std::string& request_id,
    const GURL& url,
    const network::mojom::URLResponseHead& response_head) {}

void DidUpdatePolicyContainerHost(FrameTreeNode* frame_tree_node) {}

void ApplyNetworkOverridesForDownload(RenderFrameHostImpl* rfh,
                                      download::DownloadUrlParameters* params) {
}

void BuildAndReportBrowserInitiatedIssue(
    RenderFrameHostImpl* frame,
    mojo::StructPtr<blink::mojom::InspectorIssueInfo> issue_info) {}

bool ShouldWaitForDebuggerInWindowOpen() {
  return false;
}

}  // namespace devtools_instrumentation

}  // namespace content
