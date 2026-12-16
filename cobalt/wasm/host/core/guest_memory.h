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

#ifndef COBALT_WASM_HOST_CORE_GUEST_MEMORY_H_
#define COBALT_WASM_HOST_CORE_GUEST_MEMORY_H_

#include <stddef.h>
#include <stdint.h>

#include <array>
#include <string_view>
#include <type_traits>

#include "base/compiler_specific.h"
#include "base/containers/span.h"
#include "cobalt/wasm/host/core/wasm_env.h"

// Checked views of data in the guest's memory, for the generated glue of
// imports (`<interface>_glue.cc`). Host code does not use this file.

namespace cobalt::wasm {

// The guest's `size` bytes at `address`. If they are not all inside the
// guest's memory, reports a fault and returns null. `size` is not 0. The
// alignment of the address is not checked here: that depends on the type of
// the data, and GuestValue and GuestArray check it.
uint8_t* GuestBytes(WasmEnv& env, uint32_t address, uint64_t size);

// The alignment of the plain type T in the guest's memory (6.12). It is
// alignof(T), but for a 64-bit number and for an array of them: Part III
// aligns these to 8, and a compiler for 32-bit x86 aligns them to 4. A
// generated struct has the alignment of Part III on every target (R16.11).
template <typename T>
struct GuestAlign {
  static constexpr size_t value =
      std::is_arithmetic_v<T> && sizeof(T) == 8 ? size_t{8} : alignof(T);
};
template <typename T, size_t N>
struct GuestAlign<std::array<T, N>> : GuestAlign<T> {};
template <typename T>
inline constexpr size_t kGuestAlignOf = GuestAlign<std::remove_cv_t<T>>::value;

// Each of the three functions below gives a view of data in the guest's
// memory, in place. If the address is not valid (R11.3), it reports a fault
// (chapter 15) and returns false. Nothing else is checked (R12.10).

// One value of the plain type T.
template <typename T>
[[nodiscard]] bool GuestValue(WasmEnv& env, uint32_t address, T** out) {
  static_assert(std::is_trivially_copyable_v<T>);
  if (address % kGuestAlignOf<T> != 0) {
    env.Fault();
    return false;
  }
  uint8_t* bytes = GuestBytes(env, address, sizeof(T));
  if (!bytes) {
    return false;
  }
  *out = reinterpret_cast<T*>(bytes);
  return true;
}

// `count` values of the plain type T. With a count of 0 the result is empty,
// and the address is not looked at (R11.7).
template <typename T>
[[nodiscard]] bool GuestArray(WasmEnv& env,
                              uint32_t address,
                              uint32_t count,
                              base::span<T>* out) {
  static_assert(std::is_trivially_copyable_v<T>);
  if (count == 0) {
    *out = base::span<T>();
    return true;
  }
  if (address % kGuestAlignOf<T> != 0) {
    env.Fault();
    return false;
  }
  // 64 bits, so that a large count cannot wrap around.
  uint8_t* bytes = GuestBytes(env, address, uint64_t{count} * sizeof(T));
  if (!bytes) {
    return false;
  }
  *out =
      UNSAFE_BUFFERS(base::span<T>(reinterpret_cast<T*>(bytes), size_t{count}));
  return true;
}

// The bytes of a string. They are not checked for UTF-8 (R12.10).
[[nodiscard]] bool GuestString(WasmEnv& env,
                               uint32_t address,
                               uint32_t len,
                               std::string_view* out);

}  // namespace cobalt::wasm

#endif  // COBALT_WASM_HOST_CORE_GUEST_MEMORY_H_
