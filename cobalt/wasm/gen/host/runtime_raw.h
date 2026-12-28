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

// Generated from runtime.widl. The raw ABI of the interface `runtime`: the
// raw function of each import and export. Do not edit.
//
// To change this file, change the IDL file and run
// cobalt/wasm/tools/regen.py.

#ifndef COBALT_WASM_GEN_HOST_RUNTIME_RAW_H_
#define COBALT_WASM_GEN_HOST_RUNTIME_RAW_H_

#include <stdint.h>

#include "cobalt/wasm/host/core/wasm_env.h"

namespace cobalt::wasm::raw {

// Imports: the support code defines this.
uint32_t cobalt_runtime_take(WasmEnv& env,
                             uint32_t dst,
                             uint32_t size,
                             uint32_t capacity);

// Exports: the engine's export binding defines these.
uint32_t cobalt_runtime_abi_version(WasmEnv& env);
void cobalt_runtime_run_v(WasmEnv& env, uint32_t id);
void cobalt_runtime_run_vi(WasmEnv& env, uint32_t id, uint32_t a0);
void cobalt_runtime_run_vii(WasmEnv& env,
                            uint32_t id,
                            uint32_t a0,
                            uint32_t a1);
void cobalt_runtime_run_viii(WasmEnv& env,
                             uint32_t id,
                             uint32_t a0,
                             uint32_t a1,
                             uint32_t a2);

}  // namespace cobalt::wasm::raw

#endif  // COBALT_WASM_GEN_HOST_RUNTIME_RAW_H_
