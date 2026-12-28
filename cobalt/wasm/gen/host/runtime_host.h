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

// Generated from runtime.widl. The host API of the interface `runtime`: its
// constants and types, and the functions that host code implements (imports)
// and calls (exports). Do not edit.
//
// Shared types and runtime helpers for host/guest callback and payload
// passing.
//
// To change this file, change the IDL file and run
// cobalt/wasm/tools/regen.py.

#ifndef COBALT_WASM_GEN_HOST_RUNTIME_HOST_H_
#define COBALT_WASM_GEN_HOST_RUNTIME_HOST_H_

#include <stdint.h>

namespace cobalt::wasm {

// The version of the ABI. Every change of an IDL file that an older module or
// an older host can't work with raises it.
inline constexpr uint32_t COBALT_RUNTIME_ABI_VERSION_MAJOR = 0;
inline constexpr uint32_t COBALT_RUNTIME_ABI_VERSION_MINOR = 2;

// Maximum number of callback parameters passed directly as Wasm values.
inline constexpr uint32_t COBALT_RUNTIME_MAX_CALLBACK_PARAMS = 5;

// Opaque non-zero handle identifying a host-owned resource for this instance.
using CobaltRuntimeHandle = uint32_t;

// Sentinel value representing no resource.
inline constexpr uint32_t COBALT_RUNTIME_INVALID_HANDLE = 0;

}  // namespace cobalt::wasm

#endif  // COBALT_WASM_GEN_HOST_RUNTIME_HOST_H_
