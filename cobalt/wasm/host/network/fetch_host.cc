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

// The host code of fetch.widl. The requests are made by the fetch backend
// that the embedder gave the env (fetch_backend.h): without one, the app has
// no network, and start() gives 0.

#include "cobalt/wasm/gen/host/fetch_host.h"

#include <stdint.h>

#include <memory>
#include <utility>

#include "base/containers/span.h"
#include "cobalt/wasm/gen/host/runtime_host.h"
#include "cobalt/wasm/host/core/wasm_env.h"
#include "cobalt/wasm/host/network/fetch.h"

namespace cobalt::wasm {

namespace {

// Whether the enums of `request` have values that fetch.widl declares, and
// its method can have its body. The host binding does not check the values
// of enums (R12.10), and a backend gets a request that it can take as it is.
bool IsValidRequest(const CobaltFetchRequest& request) {
  switch (request.method) {
    case COBALT_FETCH_METHOD_GET:
    case COBALT_FETCH_METHOD_HEAD:
      if (!request.body.empty()) {
        return false;
      }
      break;
    case COBALT_FETCH_METHOD_POST:
    case COBALT_FETCH_METHOD_PUT:
    case COBALT_FETCH_METHOD_DELETE:
    case COBALT_FETCH_METHOD_PATCH:
    case COBALT_FETCH_METHOD_OPTIONS:
      break;
    default:
      return false;
  }
  switch (request.credentials) {
    case COBALT_FETCH_CREDENTIALS_OMIT:
    case COBALT_FETCH_CREDENTIALS_SAME_ORIGIN:
    case COBALT_FETCH_CREDENTIALS_INCLUDE:
      break;
    default:
      return false;
  }
  switch (request.cache) {
    case COBALT_FETCH_CACHE_DEFAULT:
    case COBALT_FETCH_CACHE_NO_STORE:
    case COBALT_FETCH_CACHE_RELOAD:
    case COBALT_FETCH_CACHE_NO_CACHE:
    case COBALT_FETCH_CACHE_FORCE_CACHE:
      break;
    default:
      return false;
  }
  switch (request.priority) {
    case COBALT_FETCH_PRIORITY_AUTO:
    case COBALT_FETCH_PRIORITY_LOW:
    case COBALT_FETCH_PRIORITY_HIGH:
      break;
    default:
      return false;
  }
  switch (request.referrer_policy) {
    case COBALT_FETCH_REFERRER_POLICY_DEFAULT:
    case COBALT_FETCH_REFERRER_POLICY_NO_REFERRER:
    case COBALT_FETCH_REFERRER_POLICY_NO_REFERRER_WHEN_DOWNGRADE:
    case COBALT_FETCH_REFERRER_POLICY_SAME_ORIGIN:
    case COBALT_FETCH_REFERRER_POLICY_ORIGIN:
    case COBALT_FETCH_REFERRER_POLICY_STRICT_ORIGIN:
    case COBALT_FETCH_REFERRER_POLICY_ORIGIN_WHEN_CROSS_ORIGIN:
    case COBALT_FETCH_REFERRER_POLICY_STRICT_ORIGIN_WHEN_CROSS_ORIGIN:
    case COBALT_FETCH_REFERRER_POLICY_UNSAFE_URL:
      break;
    default:
      return false;
  }
  return true;
}

// The request with the handle `request`, or null.
Fetch* GetFetch(const WasmEnvPtr& env, CobaltRuntimeHandle request) {
  return static_cast<Fetch*>(env->GetResource(request, Fetch::kType));
}

}  // namespace

// The env owns the request. If it can't take another resource, that is a
// fault: the request is destroyed, which ends it, and the result is 0.
CobaltRuntimeHandle cobalt_fetch_start(
    const WasmEnvPtr& env,
    const CobaltFetchRequest& request,
    CobaltFetchResponseCallback response_callback,
    CobaltFetchReadableCallback readable_callback,
    CobaltFetchErrorCallback error_callback) {
  if (!IsValidRequest(request)) {
    return 0;
  }
  auto fetch = std::make_unique<Fetch>(env, std::move(response_callback),
                                       std::move(readable_callback),
                                       std::move(error_callback));
  if (!fetch->Start(request)) {
    return 0;
  }
  return env->AddResource(std::move(fetch));
}

int32_t cobalt_fetch_read(const WasmEnvPtr& env,
                          CobaltRuntimeHandle request,
                          base::span<uint8_t> data) {
  Fetch* fetch = GetFetch(env, request);
  return fetch ? fetch->Read(data) : 0;
}

// Does nothing if `request` is not the handle of a request: it is closed
// already. The guest can call it in a callback of the request.
void cobalt_fetch_close(const WasmEnvPtr& env, CobaltRuntimeHandle request) {
  env->RemoveResource(request, Fetch::kType);
}

}  // namespace cobalt::wasm
