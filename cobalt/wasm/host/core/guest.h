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
#include "cobalt/wasm/host/core/guest_pair.h"
#include "cobalt/wasm/host/core/wasm_env.h"

// The types of a string and of a variable-length array as they are stored in
// the guest's memory (11.3), for host code to read in place. They are the
// types of the fields of a generated `guest::` struct, and of the elements of
// an array (R16.10).
//
// Host code gets them only inside an import, and reads through them only
// until that import returns: the guest's memory can grow, and move, whenever
// guest code runs. Each get() finds the env of the thread, and checks the
// address at that moment: if it is not valid (R11.3), that is a bug of the
// guest, and get() reports a fault (chapter 15) and gives nothing. Nothing
// is remembered, so host code calls get() once and keeps what it gives.

namespace cobalt::wasm::guest {

// An ARRAY(U). `T` is `const U`, as in base::span<const U>: host code never
// writes to the guest through a field or an element.
//
// It has no operator[], begin() or end(): each would check the address again
// on every use. Host code works on the base::span of get().
template <typename T>
struct span : Pair {
  using Pair::operator=;

  // How many elements the guest says there are. Nothing is read or checked.
  size_t size() const { return count; }
  bool empty() const { return count == 0; }

  // The elements, in the guest's memory. Empty after a fault, on a dead
  // instance, and on a thread that has no env.
  base::span<T> get() const {
    WasmEnv* env = WasmEnv::Current();
    return env ? env->GuestArray<T>(address, count) : base::span<T>();
  }
};

// A `string`. `count` is its length in bytes.
struct string_view : Pair {
  using Pair::operator=;

  // The length that the guest says it has. Nothing is read or checked.
  size_t size() const { return count; }
  bool empty() const { return count == 0; }

  // The text, in the guest's memory. Empty after a fault, on a dead
  // instance, and on a thread that has no env. It is not checked for UTF-8
  // (R12.11).
  std::string_view get() const {
    WasmEnv* env = WasmEnv::Current();
    return env ? env->GuestString(address, count) : std::string_view();
  }
};

// Both have the layout of a Pair, so that they can be members of a struct
// that has the layout of Part III, and so that the glue of an export can
// store what a Payload gives.
static_assert(sizeof(span<const uint8_t>) == 8);
static_assert(alignof(span<const uint8_t>) == 4);
static_assert(std::is_standard_layout_v<span<const uint8_t>>);
static_assert(std::is_trivially_copyable_v<span<const uint8_t>>);
static_assert(sizeof(string_view) == 8);
static_assert(alignof(string_view) == 4);
static_assert(std::is_standard_layout_v<string_view>);
static_assert(std::is_trivially_copyable_v<string_view>);

}  // namespace cobalt::wasm::guest

#endif  // COBALT_WASM_HOST_CORE_GUEST_H_
