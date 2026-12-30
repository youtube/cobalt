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

#ifndef THIRD_PARTY_BLINK_RENDERER_MODULES_COBALT_WASM_WASM_FETCH_BACKEND_H_
#define THIRD_PARTY_BLINK_RENDERER_MODULES_COBALT_WASM_WASM_FETCH_BACKEND_H_

#include <memory>

#include "cobalt/wasm/gen/host/fetch_host.h"
#include "cobalt/wasm/host/network/fetch_backend.h"
#include "third_party/blink/renderer/modules/modules_export.h"
#include "third_party/blink/renderer/platform/heap/persistent.h"

namespace blink {

class ExecutionContext;

// The fetch backend of a guest's instance in Blink: it makes the requests of
// the interface fetch of the Cobalt Wasm IDL as fetch() of the context makes
// them. A request goes through the fetcher of the context, so it has the
// cookies of the app, and is under CORS and the content security policy, as
// a request of script is. No object of script is made for it: the bytes of
// the response are copied from the data pipe of the network service into
// the memory of the guest.
//
// CobaltWasmContext gives one to the env that it creates. It is used on the
// thread of the context only.
class MODULES_EXPORT WasmFetchBackend final
    : public cobalt::wasm::FetchBackend {
 public:
  explicit WasmFetchBackend(ExecutionContext& context);
  ~WasmFetchBackend() override;

  // cobalt::wasm::FetchBackend:
  std::unique_ptr<Request> Start(
      const cobalt::wasm::guest::CobaltFetchRequest& request,
      Client* client,
      std::string* error) override;

 private:
  // Null once the context is collected: the env is destroyed before that.
  WeakPersistent<ExecutionContext> context_;
};

}  // namespace blink

#endif  // THIRD_PARTY_BLINK_RENDERER_MODULES_COBALT_WASM_WASM_FETCH_BACKEND_H_
