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
#include <string>
#include <utility>

#include "base/containers/span.h"
#include "base/strings/stringprintf.h"
#include "cobalt/wasm/gen/host/runtime_host.h"
#include "cobalt/wasm/host/common/error_message.h"
#include "cobalt/wasm/host/core/wasm_env.h"
#include "cobalt/wasm/host/network/fetch.h"
#include "cobalt/wasm/host/network/fetch_backend.h"

namespace cobalt::wasm {

namespace {

// Checks that the enums of `request` have values that fetch.widl declares.
// Returns false if one does not, and sets `*error` to name the first such
// enum. The glue does not look inside a struct that has strings (R16.35), so
// the host code checks the enums of one before it relies on them (R16.12): a
// backend gets a request that it can take as it is.
bool ValidateEnums(const guest::CobaltFetchRequest& request,
                   std::string* error) {
  const char* name = nullptr;
  uint32_t value = 0;
  if (!IsValid(request.method)) {
    name = "method";
    value = static_cast<uint32_t>(request.method);
  } else if (!IsValid(request.credentials)) {
    name = "credentials";
    value = static_cast<uint32_t>(request.credentials);
  } else if (!IsValid(request.cache)) {
    name = "cache";
    value = static_cast<uint32_t>(request.cache);
  } else if (!IsValid(request.priority)) {
    name = "priority";
    value = static_cast<uint32_t>(request.priority);
  } else if (!IsValid(request.referrer_policy)) {
    name = "referrer_policy";
    value = static_cast<uint32_t>(request.referrer_policy);
  } else {
    return true;
  }
  *error = base::StringPrintf("Invalid %s: %u", name, value);
  return false;
}

// Whether a request of `method` can have a body: a GET and a HEAD have none.
bool CanHaveBody(CobaltFetchMethod method) {
  return method != COBALT_FETCH_METHOD_GET &&
         method != COBALT_FETCH_METHOD_HEAD;
}

// The request with the handle `request`, or null.
Fetch* GetFetch(const WasmEnvPtr& env, CobaltRuntimeHandle request) {
  return static_cast<Fetch*>(env->GetResource(request, Fetch::kType));
}

}  // namespace

// The env owns the request. 0 if the request is not one that fetch.widl
// allows, if the instance has no network, or if the backend makes no request:
// `error_message` then gets why.
// If the env can't take another resource, that is a fault: the request is
// destroyed, which ends it, and the result is 0.
CobaltRuntimeHandle cobalt_fetch_start(
    const WasmEnvPtr& env,
    const guest::CobaltFetchRequest& request,
    CobaltFetchResponseCallback response_callback,
    CobaltFetchReadableCallback readable_callback,
    CobaltFetchErrorCallback error_callback,
    CobaltRuntimeErrorMessage* error_message) {
  std::string error;
  if (!ValidateEnums(request, &error)) {
    WriteErrorMessage(error, error_message);
    return COBALT_RUNTIME_INVALID_HANDLE;
  }
  // Reject GET/HEAD with a non-empty body (count is checked directly so the
  // backend remains the sole caller of request.body.get()).
  if (!CanHaveBody(request.method) && request.body.count != 0) {
    WriteErrorMessage("GET/HEAD request has a body", error_message);
    return COBALT_RUNTIME_INVALID_HANDLE;
  }
  auto fetch = std::make_unique<Fetch>(env, std::move(response_callback),
                                       std::move(readable_callback),
                                       std::move(error_callback));
  // The backend reads the strings and the arrays of the request, in the
  // guest's memory (fetch_backend.h).
  if (!fetch->Start(request, &error)) {
    WriteErrorMessage(error, error_message);
    return COBALT_RUNTIME_INVALID_HANDLE;
  }
  // If one of them is not inside the guest's memory, that read has reported
  // a fault: the instance is dead, and `env` is null. A backend makes no
  // request then. If one has, destroying `fetch` here ends it.
  if (!env) {
    WriteErrorMessage("Wasm instance faulted", error_message);
    return COBALT_RUNTIME_INVALID_HANDLE;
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
