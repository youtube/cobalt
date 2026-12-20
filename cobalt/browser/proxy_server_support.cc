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

#include "cobalt/browser/proxy_server_support.h"

#include <algorithm>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "base/command_line.h"
#include "base/functional/bind.h"
#include "base/functional/callback.h"
#include "base/logging.h"
#include "base/memory/weak_ptr.h"
#include "base/no_destructor.h"
#include "base/task/sequenced_task_runner.h"
#include "base/time/time.h"
#include "content/public/browser/render_process_host.h"
#include "gin/public/isolate_holder.h"
#include "mojo/public/cpp/bindings/pending_receiver.h"
#include "mojo/public/cpp/bindings/pending_remote.h"
#include "mojo/public/cpp/bindings/remote.h"
#include "mojo/public/cpp/bindings/self_owned_receiver.h"
#include "net/base/net_errors.h"
#include "net/proxy_resolution/proxy_config.h"
#include "net/proxy_resolution/proxy_config_with_annotation.h"
#include "net/traffic_annotation/network_traffic_annotation.h"
#include "services/network/public/mojom/network_context.mojom.h"
#include "services/proxy_resolver/proxy_resolver_factory_impl.h"
#include "services/proxy_resolver/public/mojom/proxy_resolver.mojom.h"
#include "url/gurl.h"

namespace cobalt {
namespace browser {

namespace {

constexpr base::TimeDelta kWaitForV8InitRetryDelay = base::Milliseconds(10);
constexpr base::TimeDelta kWaitForV8InitTimeout = base::Seconds(10);

base::RepeatingCallback<bool()>& GetIsV8InitializedOverride() {
  static base::NoDestructor<base::RepeatingCallback<bool()>> callback;
  return *callback;
}

std::optional<base::TimeDelta>& GetV8InitWaitTimeoutOverride() {
  static std::optional<base::TimeDelta> timeout;
  return timeout;
}

bool IsV8Initialized() {
  const auto& override_cb = GetIsV8InitializedOverride();
  return override_cb ? override_cb.Run() : gin::IsolateHolder::Initialized();
}

base::TimeDelta GetV8InitWaitTimeout() {
  const auto& override_timeout = GetV8InitWaitTimeoutOverride();
  return override_timeout.value_or(kWaitForV8InitTimeout);
}

class CobaltMojoProxyResolverFactory
    : public proxy_resolver::mojom::ProxyResolverFactory {
 public:
  CobaltMojoProxyResolverFactory() = default;
  CobaltMojoProxyResolverFactory(const CobaltMojoProxyResolverFactory&) =
      delete;
  CobaltMojoProxyResolverFactory& operator=(
      const CobaltMojoProxyResolverFactory&) = delete;
  ~CobaltMojoProxyResolverFactory() override = default;

  static mojo::PendingRemote<proxy_resolver::mojom::ProxyResolverFactory>
  CreateWithSelfOwnedReceiver() {
    mojo::PendingRemote<proxy_resolver::mojom::ProxyResolverFactory> remote;
    mojo::MakeSelfOwnedReceiver(
        std::make_unique<CobaltMojoProxyResolverFactory>(),
        remote.InitWithNewPipeAndPassReceiver());
    return remote;
  }

  void CreateResolver(
      const std::string& pac_script,
      mojo::PendingReceiver<proxy_resolver::mojom::ProxyResolver> receiver,
      mojo::PendingRemote<
          proxy_resolver::mojom::ProxyResolverFactoryRequestClient> client)
      override {
    // In --single-process mode, wait until Blink initializes V8 on the
    // in-process renderer thread so ProxyResolverV8 reuses the process's V8
    // configuration without racing or mutating V8 flags.
    if (content::RenderProcessHost::run_renderer_in_process() &&
        !IsV8Initialized()) {
      mojo::Remote<proxy_resolver::mojom::ProxyResolverFactoryRequestClient>
          remote_client(std::move(client));
      if (!remote_client.is_connected()) {
        return;
      }
      const base::TimeTicks deadline =
          base::TimeTicks::Now() + GetV8InitWaitTimeout();
      PostCreateResolverRetry(pac_script, std::move(receiver),
                              std::move(remote_client), deadline);
      return;
    }

    ForwardCreateResolver(pac_script, std::move(receiver), std::move(client));
  }

 private:
  void ForwardCreateResolver(
      const std::string& pac_script,
      mojo::PendingReceiver<proxy_resolver::mojom::ProxyResolver> receiver,
      mojo::PendingRemote<
          proxy_resolver::mojom::ProxyResolverFactoryRequestClient> client) {
    if (!factory_) {
      factory_ = std::make_unique<proxy_resolver::ProxyResolverFactoryImpl>(
          remote_.BindNewPipeAndPassReceiver());
    }

    remote_->CreateResolver(pac_script, std::move(receiver), std::move(client));
  }

  void PostCreateResolverRetry(
      const std::string& pac_script,
      mojo::PendingReceiver<proxy_resolver::mojom::ProxyResolver> receiver,
      mojo::Remote<proxy_resolver::mojom::ProxyResolverFactoryRequestClient>
          remote_client,
      base::TimeTicks deadline) {
    const base::TimeDelta remaining = deadline - base::TimeTicks::Now();
    if (remaining <= base::TimeDelta()) {
      LOG(WARNING) << "Timed out waiting for V8 initialization before creating "
                      "PAC proxy resolver.";
      remote_client->ReportResult(net::ERR_TIMED_OUT);
      return;
    }

    base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
        FROM_HERE,
        base::BindOnce(
            &CobaltMojoProxyResolverFactory::RetryCreateResolverAfterV8Init,
            weak_factory_.GetWeakPtr(), pac_script, std::move(receiver),
            std::move(remote_client), deadline),
        std::min(kWaitForV8InitRetryDelay, remaining));
  }

  void RetryCreateResolverAfterV8Init(
      const std::string& pac_script,
      mojo::PendingReceiver<proxy_resolver::mojom::ProxyResolver> receiver,
      mojo::Remote<proxy_resolver::mojom::ProxyResolverFactoryRequestClient>
          remote_client,
      base::TimeTicks deadline) {
    if (!remote_client.is_connected()) {
      return;
    }
    if (IsV8Initialized()) {
      ForwardCreateResolver(pac_script, std::move(receiver),
                            remote_client.Unbind());
      return;
    }
    PostCreateResolverRetry(pac_script, std::move(receiver),
                            std::move(remote_client), deadline);
  }

  std::unique_ptr<proxy_resolver::ProxyResolverFactoryImpl> factory_;
  mojo::Remote<proxy_resolver::mojom::ProxyResolverFactory> remote_;
  base::WeakPtrFactory<CobaltMojoProxyResolverFactory> weak_factory_{this};
};

}  // namespace

void SetIsV8InitializedForTesting(base::RepeatingCallback<bool()> callback) {
  GetIsV8InitializedOverride() = std::move(callback);
}

void SetV8InitWaitTimeoutForTesting(std::optional<base::TimeDelta> timeout) {
  GetV8InitWaitTimeoutOverride() = timeout;
}

void ConfigureProxyFromCommandLineIfNeeded(
    network::mojom::NetworkContextParams* network_context_params) {
  const base::CommandLine& command_line =
      *base::CommandLine::ForCurrentProcess();

  if (command_line.HasSwitch(kProxyPacUrlSwitch)) {
    std::string pac_url_str =
        command_line.GetSwitchValueASCII(kProxyPacUrlSwitch);
    GURL pac_url(pac_url_str);
    if (pac_url.is_valid()) {
      net::ProxyConfig proxy_config =
          net::ProxyConfig::CreateFromCustomPacURL(pac_url);
      network_context_params->initial_proxy_config =
          net::ProxyConfigWithAnnotation(
              proxy_config,
              net::DefineNetworkTrafficAnnotation(
                  "cobalt_pac_proxy", "PAC proxy configured via command line"));
      network_context_params->proxy_resolver_factory =
          CobaltMojoProxyResolverFactory::CreateWithSelfOwnedReceiver();
      LOG(INFO) << "Configuring Cobalt to use PAC URL: " << pac_url.spec();
      return;
    }
    LOG(WARNING) << "Ignoring invalid --" << kProxyPacUrlSwitch
                 << " value: " << pac_url_str;
  }

  std::string proxy_server;
  if (command_line.HasSwitch(kProxyServerSwitch)) {
    proxy_server = command_line.GetSwitchValueASCII(kProxyServerSwitch);
  } else if (command_line.HasSwitch(kProxySwitch)) {
    proxy_server = command_line.GetSwitchValueASCII(kProxySwitch);
  }

  if (!proxy_server.empty()) {
    net::ProxyConfig proxy_config;
    proxy_config.proxy_rules().ParseFromString(proxy_server);

    if (command_line.HasSwitch(kProxyBypassListSwitch)) {
      std::string bypass_list =
          command_line.GetSwitchValueASCII(kProxyBypassListSwitch);
      proxy_config.proxy_rules().bypass_rules.ParseFromString(bypass_list);
    }

    network_context_params->initial_proxy_config =
        net::ProxyConfigWithAnnotation(
            proxy_config, net::DefineNetworkTrafficAnnotation(
                              "cobalt_manual_proxy",
                              "Manually configured proxy via command line"));
    LOG(INFO) << "Configuring Cobalt to use proxy: " << proxy_server;
  }
}

}  // namespace browser
}  // namespace cobalt
