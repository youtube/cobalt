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

#ifndef COBALT_WASM_HOST_CORE_ARENA_H_
#define COBALT_WASM_HOST_CORE_ARENA_H_

#include <stddef.h>
#include <stdint.h>

#include <vector>

namespace cobalt::wasm {

// Zeroed pieces of memory, aligned to 8, which stay where they are until
// Clear(). A WasmEnv has one, for the temporary arrays that the glue builds
// during an import. A Payload has one, for the arrays that the glue builds
// in the payload. An arena keeps its memory from one Clear() to the next, so
// in the long run it allocates nothing.
//
// An arena and the header of a payload keep their memory in vectors of
// uint64_t. That memory is aligned to 8 because `operator new` aligns to 8 or
// more: on 32-bit x86, alignof(uint64_t) is 4, so the element type alone does
// not say it.
static_assert(__STDCPP_DEFAULT_NEW_ALIGNMENT__ >= 8);
class Arena {
 public:
  Arena();
  Arena(const Arena&) = delete;
  Arena& operator=(const Arena&) = delete;
  ~Arena();

  // `size` zero bytes, which live until Clear(). Null if `size` is 0.
  void* Allocate(size_t size);

  // Ends the life of every piece. Keeps memory for the next ones: as much as
  // the pieces since the last Clear() needed, but not more than
  // kMaxKeptSize bytes.
  void Clear();

  static constexpr size_t kMaxKeptSize = 64 * 1024;

 private:
  // The kept memory, in 8-byte units, so that it is aligned for every type.
  // Allocate() gives out pieces from its start: the first `used_` units are
  // given out. It changes only in Clear(), so a piece never moves.
  std::vector<uint64_t> kept_;
  size_t used_ = 0;
  // One block for each piece that did not fit in `kept_`, and their size in
  // 8-byte units. A block does not move when another is added.
  std::vector<std::vector<uint64_t>> extra_;
  size_t extra_size_ = 0;
};

}  // namespace cobalt::wasm

#endif  // COBALT_WASM_HOST_CORE_ARENA_H_
