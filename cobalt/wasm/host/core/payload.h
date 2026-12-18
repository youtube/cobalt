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

#include <string_view>
#include <vector>

#include "base/containers/span.h"
#include "cobalt/wasm/host/core/arena.h"
#include "cobalt/wasm/host/core/guest_pair.h"

namespace cobalt::wasm {

// Builds the payload of a call from host to guest (R13.11): the header at the
// start, and the data after it. A WasmEnv has one, for the call that is in
// progress.
//
// The payload owns what the glue builds: the header, and the arrays whose
// elements the glue makes (AllocateArray). The glue fills both in place.
// The payload borrows what comes from the host: strings and arrays of plain
// elements (AppendString, AppendArray). It keeps a pointer to them and copies
// nothing until CopyTo(). So what an Append function is given must stay
// valid, and unchanged, until Clear(): until the guest has taken the payload,
// or the call from host to guest has ended.
class Payload {
 public:
  Payload();
  Payload(const Payload&) = delete;
  Payload& operator=(const Payload&) = delete;
  ~Payload();

  // Starts a payload, and returns its header: `header_size` zero bytes,
  // aligned to 8, for the glue to fill. The header stays where it is until
  // Clear(). The payload must be empty: the one before it was taken, or was
  // cleared when its call ended.
  void* AllocateHeader(uint32_t header_size);

  // Adds an array that the glue builds: `count` elements of `element_size`
  // bytes each, at the next offset that is a multiple of 8. Sets `*pair` to
  // refer to it, and returns its elements, zeroed and aligned to 8, for the
  // glue to fill. They stay where they are until Clear(). With a count of 0,
  // returns null.
  void* AllocateArray(size_t count, size_t element_size, guest::Pair* pair);

  // Adds the bytes of `text` to the data, as they are. Borrows them. `text`
  // must be valid UTF-8 (R6.27): the host's code guarantees that, and only a
  // DCHECK looks.
  guest::Pair AppendString(std::string_view text);

  // Adds `count` elements of `element_size` bytes each to the data, at the
  // next offset that is a multiple of 8. Borrows them. No type is aligned to
  // more than 8 (6.12), so that suits every element type.
  guest::Pair AppendArray(const void* elements,
                          size_t count,
                          size_t element_size);

  // The payload size. It is 0 if there is no payload: none was started, or
  // it has been cleared.
  uint32_t size() const { return size_; }

  // Copies the whole payload to `dst`, whose size must be the payload size:
  // the header, and then each segment of data from where it is.
  void CopyTo(base::span<uint8_t> dst) const;

  // Makes the payload empty. After it the payload holds no pointer to the
  // host's data.
  void Clear();

 private:
  // `size` bytes of the payload at `offset`. They are at `bytes`: in the
  // host's data, or in `arena_`.
  struct Segment {
    uint32_t offset;
    uint32_t size;
    const void* bytes;
  };

  // Adds a segment of `size` bytes at the next offset that is a multiple of
  // `alignment`. The caller sets its `bytes`.
  Segment& AddSegment(uint64_t size, size_t alignment);

  // The header is kept in 8-byte units, so that it is aligned for every type.
  // `header_size_` is its size in bytes.
  std::vector<uint64_t> header_;
  uint32_t header_size_ = 0;
  std::vector<Segment> segments_;
  // Holds the arrays of AllocateArray().
  Arena arena_;
  uint32_t size_ = 0;
};

}  // namespace cobalt::wasm

#endif  // COBALT_WASM_HOST_CORE_PAYLOAD_H_
