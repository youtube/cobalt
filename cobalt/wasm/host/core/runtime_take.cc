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
#include "cobalt/wasm/gen/host/runtime_raw.h"
#include "cobalt/wasm/host/core/wasm_env.h"

namespace cobalt::wasm::raw {

// The raw function of the import `take` (R13.12 of
// cobalt/wasm/cobalt_wasm_idl_spec.md). `runtime_raw.h` declares it.
uint32_t cobalt_runtime_take(WasmEnv& env,
                             uint32_t dst,
                             uint32_t size,
                             uint32_t capacity) {
  // As the glue of every import does. After a fault this returns with no
  // EndImport(): the instance is dead.
  DCHECK(env.BeginImport());
  if (!env.TakePayload(dst, size, capacity)) {
    return 0;  // TakePayload() has reported the fault.
  }
  DCHECK(env.EndImport());
  return 1;
}

}  // namespace cobalt::wasm::raw
