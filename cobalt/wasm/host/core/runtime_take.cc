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

#include <stdint.h>

#include "base/check.h"
#include "base/containers/span.h"
#include "cobalt/wasm/gen/host/runtime_raw.h"
#include "cobalt/wasm/host/core/payload.h"
#include "cobalt/wasm/host/core/wasm_env.h"

namespace cobalt::wasm::raw {

// The raw function of the import `take` (13.4). `runtime_raw.h` declares it.
uint32_t cobalt_runtime_take(WasmEnv& env, uint32_t dst, uint32_t size) {
  // As the glue of every import does. After a fault this returns with no
  // EndImport(): the instance is dead.
  DCHECK(env.BeginImport());
  // The guest reads the payload through references to its types, so it
  // gives a place that is aligned for all of them. The host only copies
  // bytes there.
  DCHECK(dst % 8 == 0);
  // Its size is 0 if no call from host to guest is in progress, if that call
  // has no payload, or if its payload has already been taken (R13.16).
  Payload& payload = env.export_payload();
  if (payload.size() == 0 || size != payload.size()) {
    env.Fault();
    return 0;
  }
  const base::span<uint8_t> to = env.GuestArray<uint8_t>(dst, size);
  if (to.empty()) {
    return 0;  // `dst` is not valid: GuestArray() has reported the fault.
  }
  payload.CopyTo(to);
  payload.Clear();
  DCHECK(env.EndImport());
  return 1;
}

}  // namespace cobalt::wasm::raw
