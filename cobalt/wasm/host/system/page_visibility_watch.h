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

#ifndef COBALT_WASM_HOST_SYSTEM_PAGE_VISIBILITY_WATCH_H_
#define COBALT_WASM_HOST_SYSTEM_PAGE_VISIBILITY_WATCH_H_

#include "base/callback_list.h"
#include "base/memory/weak_ptr.h"
#include "cobalt/wasm/gen/host/system_host.h"
#include "cobalt/wasm/host/core/wasm_env.h"
#include "cobalt/wasm/host/core/wasm_resource.h"

namespace cobalt::wasm {

// Tells the guest when the page becomes hidden or visible, until the guest
// removes it or the env shuts down.
class PageVisibilityWatch final : public WasmResource {
 public:
  static constexpr WasmResourceType kType =
      WasmResourceType::kPageVisibilityWatch;

  // Posts the first call if the page is hidden already. Register immediately
  // with `env->AddResource()`.
  PageVisibilityWatch(const WasmEnvPtr& env,
                      CobaltSystemPageVisibilityCallback callback);
  ~PageVisibilityWatch() override;

 private:
  // Posts a call of the guest: the guest may be in an import, or stopped in a
  // nested loop. One task for each change keeps the values alternating, and the
  // guest also hears of a change that is over by then.
  void PostTellGuest(bool visible);

  // `this` may be destroyed during the call if the guest ends the watch.
  void TellGuest(bool visible);

  const WasmEnvPtr env_;
  const CobaltSystemPageVisibilityCallback callback_;
  base::CallbackListSubscription subscription_;
  base::WeakPtrFactory<PageVisibilityWatch> weak_factory_{this};
};

}  // namespace cobalt::wasm

#endif  // COBALT_WASM_HOST_SYSTEM_PAGE_VISIBILITY_WATCH_H_
