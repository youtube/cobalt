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

// Generated from fetch.widl. The raw ABI of the interface `fetch` (Part III):
// the raw function of each import and export, and the wire struct of each
// indirect struct. Do not edit.
//
// To change this file, change the IDL file and run
// cobalt/wasm/tools/regen.py.

#ifndef COBALT_WASM_GEN_HOST_FETCH_RAW_H_
#define COBALT_WASM_GEN_HOST_FETCH_RAW_H_

#include <stddef.h>
#include <stdint.h>

#include "cobalt/wasm/gen/host/fetch_host.h"
#include "cobalt/wasm/host/core/wasm_env.h"
#include "cobalt/wasm/host/core/wire.h"

namespace cobalt::wasm {

namespace wire {

struct CobaltFetchHeader {
  Pair name;
  Pair value;
};
static_assert(sizeof(CobaltFetchHeader) == 16 &&
              alignof(CobaltFetchHeader) == 4);
static_assert(offsetof(CobaltFetchHeader, name) == 0);
static_assert(offsetof(CobaltFetchHeader, value) == 8);

struct CobaltFetchRequest {
  Pair url;
  CobaltFetchMethod method;
  Pair headers;
  Pair body;
  CobaltFetchCredentials credentials;
  CobaltFetchCache cache;
  CobaltFetchPriority priority;
  CobaltFetchReferrerPolicy referrer_policy;
};
static_assert(sizeof(CobaltFetchRequest) == 44 &&
              alignof(CobaltFetchRequest) == 4);
static_assert(offsetof(CobaltFetchRequest, url) == 0);
static_assert(offsetof(CobaltFetchRequest, method) == 8);
static_assert(offsetof(CobaltFetchRequest, headers) == 12);
static_assert(offsetof(CobaltFetchRequest, body) == 20);
static_assert(offsetof(CobaltFetchRequest, credentials) == 28);
static_assert(offsetof(CobaltFetchRequest, cache) == 32);
static_assert(offsetof(CobaltFetchRequest, priority) == 36);
static_assert(offsetof(CobaltFetchRequest, referrer_policy) == 40);

}  // namespace wire

namespace raw {

// Imports: the glue defines these.
uint32_t cobalt_fetch_start(WasmEnv& env,
                            uint32_t request,
                            uint32_t response_callback,
                            uint32_t readable_callback,
                            uint32_t error_callback);
uint32_t cobalt_fetch_read(WasmEnv& env,
                           uint32_t request,
                           uint32_t data,
                           uint32_t data_count);
void cobalt_fetch_close(WasmEnv& env, uint32_t request);

}  // namespace raw
}  // namespace cobalt::wasm

#endif  // COBALT_WASM_GEN_HOST_FETCH_RAW_H_
