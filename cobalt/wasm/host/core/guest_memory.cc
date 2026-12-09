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

#include "cobalt/wasm/host/core/guest_memory.h"

#include <limits>

namespace cobalt::wasm {

uint8_t* GuestBytes(WasmEnv& env, uint32_t address, uint64_t size) {
  if (size <= std::numeric_limits<uint32_t>::max()) {
    base::span<uint8_t> bytes =
        env.GetMemory(address, static_cast<uint32_t>(size));
    if (bytes.size() == size) {
      return bytes.data();
    }
  }
  env.Fault();
  return nullptr;
}

bool GuestString(WasmEnv& env,
                 uint32_t address,
                 uint32_t len,
                 std::string_view* out) {
  base::span<const char> chars;
  if (!GuestArray(env, address, len, &chars)) {
    return false;
  }
  *out = std::string_view(chars.data(), chars.size());
  return true;
}

}  // namespace cobalt::wasm
