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

// Generated from system.widl. The raw ABI of the interface `system`: the raw
// function of each import and export. Do not edit.
//
// To change this file, change the IDL file and run
// cobalt/wasm/tools/regen.py.

#ifndef COBALT_WASM_GEN_HOST_SYSTEM_RAW_H_
#define COBALT_WASM_GEN_HOST_SYSTEM_RAW_H_

#include <stdint.h>

#include "cobalt/wasm/host/core/wasm_env.h"

namespace cobalt::wasm::raw {

// Imports: the glue defines these.
void cobalt_system_monotonic_time(WasmEnv& env, uint32_t time);
void cobalt_system_wall_time(WasmEnv& env, uint32_t time);
uint32_t cobalt_system_set_timer(WasmEnv& env,
                                 uint32_t delay_ms,
                                 uint32_t repeat,
                                 uint32_t callback);
void cobalt_system_cancel_timer(WasmEnv& env, uint32_t timer);
uint32_t cobalt_system_watch_page_visibility(WasmEnv& env, uint32_t callback);
void cobalt_system_unwatch_page_visibility(WasmEnv& env, uint32_t watch);

}  // namespace cobalt::wasm::raw

#endif  // COBALT_WASM_GEN_HOST_SYSTEM_RAW_H_
