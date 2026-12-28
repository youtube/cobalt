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

#ifndef COBALT_WASM_HOST_CORE_GUEST_H_
#define COBALT_WASM_HOST_CORE_GUEST_H_

#include <stddef.h>
#include <stdint.h>

#include <string_view>
#include <type_traits>

#include "base/containers/span.h"
#include "cobalt/wasm/host/core/wasm_env.h"

// Wire-layout types for guest-memory strings, arrays, and optionals used in
// generated `guest::` structs and host-to-guest payloads.
//
// Host code receives these only during an import and must not retain views
// from get() past the import's return (guest memory may relocate when guest
// code runs). Each get() validates against WasmEnv::Current() on every call
// (faulting and returning empty/null on invalid addresses), so callers should
// call get() once and work with the returned view or pointer.
//
// A fault is a guest bug and DCHECKs. In other builds a faulted get() looks
// like an empty or absent value: where acting on that would be wrong (e.g. an
// absent optional), check that WasmEnv::Current() is not null before acting.

namespace cobalt::wasm::guest {

// Read-only wire array (`T` is `const U`). Intentionally exposes only get()
// (no size(), empty(), operator[], or iterators) so callers always validate
// once and work with the returned base::span<T>.
template <typename T>
struct span {
  // Set directly by payload glue; host code should use get().
  uint32_t address;
  uint32_t count;

  // Validates and returns a view into guest memory, or empty on fault / no env.
  base::span<T> get() const {
    WasmEnv* env = WasmEnv::Current();
    return env ? env->GuestArray<T>(address, count) : base::span<T>();
  }
};

// Wire string (`count` is length in bytes). Intentionally exposes only get().
struct string_view {
  uint32_t address;
  uint32_t count;

  // Validates and returns a view into guest memory (UTF-8 is not checked), or
  // empty on fault / no env.
  std::string_view get() const {
    WasmEnv* env = WasmEnv::Current();
    return env ? env->GuestString(address, count) : std::string_view();
  }
};

// Read-only wire optional (`T` is `const U`). Intentionally exposes only get()
// (no has_value(), operator*, or operator->) so callers validate once and
// null-check the result.
template <typename T>
struct optional {
  // Guest address of the value, or 0 if absent. Set directly by payload glue;
  // host code should use get().
  uint32_t address;

  // Validates and returns a pointer into guest memory, or nullptr if absent,
  // faulted, or no env is active.
  T* get() const {
    if (address == 0) {
      return nullptr;
    }
    WasmEnv* env = WasmEnv::Current();
    return env ? env->GuestValue<T>(address) : nullptr;
  }
};

// Verify wire ABI layouts for embedding in generated `guest::` structs.
static_assert(sizeof(span<const uint8_t>) == 8);
static_assert(alignof(span<const uint8_t>) == 4);
static_assert(offsetof(span<const uint8_t>, address) == 0);
static_assert(offsetof(span<const uint8_t>, count) == 4);
static_assert(std::is_trivially_copyable_v<span<const uint8_t>>);
static_assert(sizeof(string_view) == 8);
static_assert(alignof(string_view) == 4);
static_assert(offsetof(string_view, address) == 0);
static_assert(offsetof(string_view, count) == 4);
static_assert(std::is_trivially_copyable_v<string_view>);
static_assert(sizeof(optional<const uint8_t>) == 4);
static_assert(alignof(optional<const uint8_t>) == 4);
static_assert(offsetof(optional<const uint8_t>, address) == 0);
static_assert(std::is_trivially_copyable_v<optional<const uint8_t>>);

}  // namespace cobalt::wasm::guest

#endif  // COBALT_WASM_HOST_CORE_GUEST_H_
