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

#include <array>

namespace cobalt::wasm {

inline constexpr uint32_t COBALT_RUNTIME_ABI_VERSION_MAJOR = 0;
inline constexpr uint32_t COBALT_RUNTIME_ABI_VERSION_MINOR = 1;

// Maximum number of callback parameters passed directly as Wasm values.
inline constexpr uint32_t COBALT_RUNTIME_MAX_CALLBACK_PARAMS = 5;

// Opaque non-zero handle identifying a host-owned resource for this instance.
using CobaltRuntimeHandle = uint32_t;

// Sentinel value representing no resource.
inline constexpr uint32_t COBALT_RUNTIME_INVALID_HANDLE = 0;

// Size in bytes of an ErrorMessage, including its terminating 0 byte.
inline constexpr uint32_t COBALT_RUNTIME_ERROR_MESSAGE_SIZE = 256;

// Why an import failed, as the host writes it: UTF-8 text that ends with a 0
// byte, cut to fit. The host writes it only when the import fails and it has a
// reason: otherwise the array stays as the guest passed it. For investigation
// and logs only: the text is not stable.
using CobaltRuntimeErrorMessage = std::array<uint8_t, 256>;

}  // namespace cobalt::wasm

#endif  // COBALT_WASM_GEN_HOST_RUNTIME_HOST_H_
