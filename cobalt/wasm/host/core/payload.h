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

// The payload of a call from host to guest (R13.11 of
// cobalt/wasm/cobalt_wasm_idl_spec.md), as the host writes it: straight into
// the guest's memory, in the guest's layout. The glue works out the size of a
// payload first, with the PayloadSize() and DataSize() functions that it has,
// and then writes it with a PayloadWriter: the header at the start, and the
// data after it.
//
// Nothing is kept: a string or an array is copied when it is appended. So
// what the glue appends has to be valid only while it is appended.

namespace cobalt::wasm {

// What a piece of data takes in a payload. Every piece starts at a multiple
// of 8, which suits every type. So the sizes of the pieces add up, wherever a
// piece is. The bytes between two pieces are padding (R6.35): nothing writes
// them.
inline constexpr size_t PayloadAlign(size_t size) {
  return (size + 7) & ~size_t{7};
}

// Writes a payload into the guest's memory.
//
// Every place is an address in the guest's memory: what the functions take,
// what they return, and what a string or an array of the payload holds
// (R13.11). The guest reads the payload as it is written, and changes nothing
// in it.
//
// The writer has the bytes that the guest has for the payload, where they
// are on the host now. The memory of a guest can move when it grows: the env
// tells the writer, with MoveTo(), each time it has asked where the memory
// is (WasmEnv::RefreshGuestMemory()).
//
// The env has one writer for the guest's buffer (R13.12), which writes one
// payload after another there. A payload that does not fit the buffer, and
// has memory of its own, has a writer of its own.
class PayloadWriter {
 public:
  // A writer with no place to write to: its capacity is 0.
  PayloadWriter() = default;
  // A writer for a payload at `address`. `place` is the bytes that the guest
  // has for it there, as the host has them now.
  PayloadWriter(base::span<uint8_t> place, uint32_t address)
      : place_(place), address_(address) {}
  // The env gives its writer another place with an assignment. A writer is
  // not copied: the glue passes the one that it is given.
  PayloadWriter(PayloadWriter&&) = default;
  PayloadWriter& operator=(PayloadWriter&&) = default;

  // Starts another payload in the same place. Nothing of the guest's memory
  // is changed.
  void Restart() { size_ = 0; }

  // The guest's memory is at `guest_memory` now: it can have moved, and the
  // place of the payload with it.
  void MoveTo(base::span<uint8_t> guest_memory) {
    place_ = guest_memory.subspan(address_, place_.size());
  }

  // How many bytes the guest has for a payload, where the writer writes.
  size_t capacity() const { return place_.size(); }

  // Places `size` bytes at the end of the payload, for the caller to fill
  // with Write(). Returns their address. The first bytes that are placed are
  // the header, so their address is that of the payload. With a size of 0 it
  // places nothing, and returns the address that the next bytes get: a
  // multiple of 8, and not 0, which is what an empty string or array has
  // (R13.11).
  uint32_t Reserve(size_t size) {
    const size_t offset = size_;
    size_ += PayloadAlign(size);
    return address_ + static_cast<uint32_t>(offset);
  }

  // Places a copy of the `size` bytes at `data` at the end of the payload.
  // Returns their address.
  uint32_t Append(const void* data, size_t size) {
    const size_t offset = size_;
    size_ += PayloadAlign(size);
    if (size != 0) {
      // SAFETY: subspan() CHECKs that the bytes are inside `place_`, and the
      // caller gives `size` bytes at `data`.
      UNSAFE_BUFFERS(memcpy(place_.subspan(offset, size).data(), data, size));
    }
    return address_ + static_cast<uint32_t>(offset);
  }

  // The same for the bytes of a string. `text` must be valid UTF-8 (R6.27):
  // the host's code guarantees that, and only a DCHECK looks. Noncharacters
  // are valid.
  uint32_t AppendString(std::string_view text) {
    DCHECK(base::IsStringUTF8AllowingNoncharacters(text));
    return Append(text.data(), text.size());
  }

  // Fills bytes that Reserve() placed: `value` goes to `address`, which is
  // an address that Reserve() gave, or one inside the bytes of it. A payload
  // that does not fit its place is a bug of the glue: a CHECK, here and in
  // Append().
  template <typename T>
  void Write(uint32_t address, const T& value) {
    static_assert(std::is_trivially_copyable_v<T>);
    // An address below that of the payload gives an offset that is far too
    // large.
    const size_t offset = address - address_;
    // SAFETY: subspan() CHECKs that the bytes are inside `place_`.
    UNSAFE_BUFFERS(
        memcpy(place_.subspan(offset, sizeof(T)).data(), &value, sizeof(T)));
  }

  // How many bytes are placed. When the payload is written, it is the size
  // of the payload.
  size_t size() const { return size_; }

 private:
  // The bytes that the guest has for the payload, on the host, and their
  // address in the guest's memory.
  base::raw_span<uint8_t> place_;
  uint32_t address_ = 0;
  // How many bytes are placed.
  size_t size_ = 0;
};

// Writes the payload of one call from host to guest, once. The glue binds to
// it the address of the struct of the parameters of that call, which it
// declares. The callback does not own them: it is run, or dropped, before
// they are gone.
using PayloadWriteCallback = base::OnceCallback<void(PayloadWriter& writer)>;

}  // namespace cobalt::wasm

#endif  // COBALT_WASM_HOST_CORE_PAYLOAD_H_
