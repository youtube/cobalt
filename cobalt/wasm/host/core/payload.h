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
#include "base/strings/string_util.h"

// The payload of a call from host to guest (R13.11), as the host writes it:
// straight into the guest's memory, in the guest's layout. The glue works out
// the size of a payload first, with the PayloadSize() functions that it has,
// and then writes it with a PayloadWriter: the header at the start, and the
// data after it.
//
// Nothing is kept: a string or an array is copied when it is appended. So
// what the glue appends has to be valid only while it is appended.

namespace cobalt::wasm {

// What a piece of data takes in a payload. Every piece starts at a multiple
// of 8, which suits every type (6.12). So the sizes of the pieces add up,
// wherever a piece is. The bytes between two pieces are padding (R6.35):
// nothing writes them.
inline constexpr size_t PayloadAlign(size_t size) {
  return (size + 7) & ~size_t{7};
}

// Writes one payload. `dst` is where the payload goes, in the guest's memory,
// and has the size of the payload. A place that is not inside `dst` is a bug
// of the glue: a CHECK.
class PayloadWriter {
 public:
  explicit PayloadWriter(base::span<uint8_t> dst) : dst_(dst) {}
  PayloadWriter(const PayloadWriter&) = delete;
  PayloadWriter& operator=(const PayloadWriter&) = delete;

  // Places `size` bytes, for the caller to fill with Write(). Returns their
  // offset in the payload. With a size of 0 it places nothing: the offset
  // then carries no information (R11.7).
  uint32_t Reserve(size_t size) {
    const size_t at = end_;
    end_ += PayloadAlign(size);
    return static_cast<uint32_t>(at);
  }

  // Places a copy of the `size` bytes at `data`. Returns their offset.
  uint32_t Append(const void* data, size_t size) {
    const size_t at = end_;
    end_ += PayloadAlign(size);
    if (size != 0) {
      // SAFETY: subspan() CHECKs that the bytes are inside `dst_`, and the
      // caller gives `size` bytes at `data`.
      UNSAFE_BUFFERS(memcpy(dst_.subspan(at, size).data(), data, size));
    }
    return static_cast<uint32_t>(at);
  }

  // The same for the bytes of a string. `text` must be valid UTF-8 (R6.27):
  // the host's code guarantees that, and only a DCHECK looks. Noncharacters
  // are valid.
  uint32_t AppendString(std::string_view text) {
    DCHECK(base::IsStringUTF8AllowingNoncharacters(text));
    return Append(text.data(), text.size());
  }

  // Fills bytes that were reserved: `value` goes to `offset`.
  template <typename T>
  void Write(size_t offset, const T& value) {
    static_assert(std::is_trivially_copyable_v<T>);
    // SAFETY: subspan() CHECKs that the bytes are inside `dst_`.
    UNSAFE_BUFFERS(
        memcpy(dst_.subspan(offset, sizeof(T)).data(), &value, sizeof(T)));
  }

  // How many bytes are placed. When the payload is written, it is the size
  // of the payload.
  size_t end() const { return end_; }

 private:
  const base::span<uint8_t> dst_;
  size_t end_ = 0;
};

// A function that writes the payload of one call from host to guest.
// `params` is the struct of the parameters of that call, which the glue
// declares: the function knows its type.
using PayloadWriteFunction = void (*)(PayloadWriter& writer,
                                      const void* params);

}  // namespace cobalt::wasm

#endif  // COBALT_WASM_HOST_CORE_PAYLOAD_H_
