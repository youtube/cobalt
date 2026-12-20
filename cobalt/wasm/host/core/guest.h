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

// The types of a string, of a variable-length array and of an optional value
// as they are stored in the guest's memory and in a payload (11.3, 11.5): an
// address and a count, 8 bytes that are aligned to 4, or one address, 4
// bytes that are aligned to 4. They are the types of the fields of a
// generated `guest::` struct, and of the elements of an array (R16.10).
//
// In a payload they hold an address of the guest's memory too (R13.11): the
// glue of an export or a callback sets their members, with what the
// PayloadWriter gives. Host code does not read a payload.
//
// Host code reads the data that an import receives, in place. It gets these
// types only inside an import, and reads through them only until that import
// returns: the guest's memory can grow, and move, whenever guest code runs.
// Each get() finds the env of the thread, and checks the address at that
// moment: if it is not valid (R11.3), that is a bug of the guest, and get()
// reports a fault (chapter 15) and gives nothing. Nothing is remembered, so
// host code calls get() once and keeps what it gives.

namespace cobalt::wasm::guest {

// An ARRAY(U). `T` is `const U`, as in base::span<const U>: host code never
// writes to the guest through a field or an element.
//
// It has no operator[], begin() or end(): each would check the address again
// on every use. Host code works on the base::span of get().
template <typename T>
struct span {
  uint32_t address;
  uint32_t count;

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

// A `string`.
struct string_view {
  uint32_t address;
  uint32_t count;  // The length in bytes.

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

// An OPTIONAL(U). `T` is `const U`, as in guest::span<const U>: host code
// never writes to the guest through it.
//
// It has get() and nothing else: no has_value(), and no operator* or
// operator->. A test of the address alone says nothing of whether the value
// can be read, and each operator would check the address again on every use.
// Host code calls get() once, and tests the pointer that it gives.
template <typename T>
struct optional {
  // The address of the value. 0: there is no value (R11.10). It is for the
  // glue, which sets it in a payload. Host code does not read it: get() says
  // whether there is a value.
  uint32_t address;

  // The value, in the guest's memory. Null if there is none. Null too after
  // a fault, on a dead instance, and on a thread that has no env.
  T* get() const {
    if (address == 0) {
      return nullptr;
    }
    WasmEnv* env = WasmEnv::Current();
    return env ? env->GuestValue<T>(address) : nullptr;
  }
};

// The first two have the layout of the pair of 11.3, and the third is one
// address (11.5), so that they can be members of a struct that has the layout
// of Part III.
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
