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

#ifndef COBALT_WASM_HOST_CORE_PAYLOAD_H_
#define COBALT_WASM_HOST_CORE_PAYLOAD_H_

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <string_view>
#include <type_traits>

#include "base/check.h"
#include "base/compiler_specific.h"
#include "base/containers/span.h"
#include "base/functional/callback.h"
#include "base/memory/raw_span.h"
#include "base/strings/string_util.h"

namespace cobalt::wasm {

// Rounds `size` up to an 8-byte boundary. Every payload entry starts 8-byte
// aligned; intervening padding bytes are left uninitialized.
inline constexpr size_t PayloadAlign(size_t size) {
  return (size + 7) & ~size_t{7};
}

// Writes a host-to-guest call payload directly into guest memory in guest wire
// layout. All addresses taken or returned are guest-memory addresses.
// Generated glue computes the total size upfront, then reserves the header and
// appends variable-length data (copied immediately).
//
// WasmEnv owns one reusable writer for the guest's payload buffer (updated via
// MoveTo() when growable memory relocates); oversized payloads use a temporary
// writer.
class PayloadWriter {
 public:
  PayloadWriter() = default;
  // `place` is the host view of the guest buffer at `address`.
  PayloadWriter(base::span<uint8_t> place, uint32_t address)
      : place_(place), address_(address) {}
  PayloadWriter(PayloadWriter&&) = default;
  PayloadWriter& operator=(PayloadWriter&&) = default;

  void Restart() { size_ = 0; }

  // Rebinds `place_` after growable guest memory has been refreshed.
  void MoveTo(base::span<uint8_t> guest_memory) {
    place_ = guest_memory.subspan(address_, place_.size());
  }

  size_t capacity() const { return place_.size(); }

  // Reserves `size` bytes (padded to 8 bytes) for later Write() calls and
  // returns their guest address. With `size == 0`, returns the current non-zero
  // aligned address without advancing.
  uint32_t Reserve(size_t size) {
    const size_t offset = size_;
    size_ += PayloadAlign(size);
    return address_ + static_cast<uint32_t>(offset);
  }

  // Copies `size` bytes from `data` into the payload and returns their guest
  // address. CHECKs via subspan() if the buffer overflows.
  uint32_t Append(const void* data, size_t size) {
    const size_t offset = size_;
    size_ += PayloadAlign(size);
    if (size != 0) {
      // SAFETY: subspan() CHECKs bounds within `place_`; caller guarantees
      // `data` has `size` readable bytes.
      UNSAFE_BUFFERS(memcpy(place_.subspan(offset, size).data(), data, size));
    }
    return address_ + static_cast<uint32_t>(offset);
  }

  // Appends UTF-8 string bytes (noncharacters allowed; DCHECK-validated).
  uint32_t AppendString(std::string_view text) {
    DCHECK(base::IsStringUTF8AllowingNoncharacters(text));
    return Append(text.data(), text.size());
  }

  // Writes `value` into space previously reserved at `address`. CHECKs via
  // subspan() if `address` is out of range.
  template <typename T>
  void Write(uint32_t address, const T& value) {
    static_assert(std::is_trivially_copyable_v<T>);
    // Underflow wraps to a huge offset, caught by subspan().
    const size_t offset = address - address_;
    // SAFETY: subspan() CHECKs bounds within `place_`.
    UNSAFE_BUFFERS(
        memcpy(place_.subspan(offset, sizeof(T)).data(), &value, sizeof(T)));
  }

  size_t size() const { return size_; }

 private:
  base::raw_span<uint8_t> place_;
  uint32_t address_ = 0;
  size_t size_ = 0;
};

// Deferred writer invoked by WasmEnv::TakePayload() for oversized payloads.
// Borrows the caller's parameter struct; run or dropped before return.
using PayloadWriteCallback = base::OnceCallback<void(PayloadWriter& writer)>;

}  // namespace cobalt::wasm

#endif  // COBALT_WASM_HOST_CORE_PAYLOAD_H_
