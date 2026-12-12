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

#ifndef COBALT_BROWSER_PROXY_SERVER_SUPPORT_H_
#define COBALT_BROWSER_PROXY_SERVER_SUPPORT_H_

#include <optional>

#include "base/functional/callback_forward.h"
#include "base/time/time.h"

namespace network {
namespace mojom {
class NetworkContextParams;
}  // namespace mojom
}  // namespace network

namespace cobalt {
namespace browser {

inline constexpr char kProxyPacUrlSwitch[] = "proxy-pac-url";
inline constexpr char kProxyServerSwitch[] = "proxy-server";
inline constexpr char kProxySwitch[] = "proxy";
inline constexpr char kProxyBypassListSwitch[] = "proxy-bypass-list";

// Conditionally parses proxy configuration from the command line and sets it on
// the NetworkContextParams. This is meant solely for non-official QA/Dev
// builds.
void ConfigureProxyFromCommandLineIfNeeded(
    network::mojom::NetworkContextParams* network_context_params);

// Overrides the V8 initialization check used to defer PAC resolver creation in
// --single-process mode. Pass a null callback to restore the default check.
void SetIsV8InitializedForTesting(base::RepeatingCallback<bool()> callback);

// Overrides the timeout for waiting on V8 initialization in --single-process
// mode. Pass std::nullopt to restore the default timeout.
void SetV8InitWaitTimeoutForTesting(std::optional<base::TimeDelta> timeout);

}  // namespace browser
}  // namespace cobalt

#endif  // COBALT_BROWSER_PROXY_SERVER_SUPPORT_H_
