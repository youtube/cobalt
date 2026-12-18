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

#ifndef COBALT_WASM_HOST_CORE_GUEST_PAIR_H_
#define COBALT_WASM_HOST_CORE_GUEST_PAIR_H_

#include <stddef.h>
#include <stdint.h>

// The types of the namespace `guest` are data as it is stored in the guest's
// memory and in a payload (chapter 11). This file has the one that needs
// nothing else: a payload is built with it. `guest.h` has the typed ones,
// which host code reads. The structs of an interface are generated, in its
// `<interface>_host.h` (R16.31).

namespace cobalt::wasm::guest {

// A string or a variable-length array, as it is stored in memory (11.3),
// with no type for what it refers to.
struct Pair {
  uint32_t address;  // In a payload: an offset from the start of the payload.
  uint32_t count;
};

static_assert(sizeof(Pair) == 8);
static_assert(alignof(Pair) == 4);
static_assert(offsetof(Pair, address) == 0);
static_assert(offsetof(Pair, count) == 4);

}  // namespace cobalt::wasm::guest

#endif  // COBALT_WASM_HOST_CORE_GUEST_PAIR_H_
