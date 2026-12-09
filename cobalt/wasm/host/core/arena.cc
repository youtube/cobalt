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

#include "cobalt/wasm/host/core/arena.h"

#include <algorithm>

#include "base/containers/span.h"

namespace cobalt::wasm {

Arena::Arena() = default;
Arena::~Arena() = default;

void* Arena::Allocate(size_t size) {
  if (size == 0) {
    return nullptr;
  }
  // Rounded up to 8-byte units. Written so that no size wraps around.
  const size_t units = (size - 1) / 8 + 1;
  if (units <= kept_.size() - used_) {
    // A piece of the kept memory. It can hold what an earlier piece left.
    base::span<uint64_t> piece = base::span(kept_).subspan(used_, units);
    used_ += units;
    std::ranges::fill(piece, uint64_t{0});
    return piece.data();
  }
  // A block of its own, zeroed.
  extra_.emplace_back(units);
  extra_size_ += units;
  return extra_.back().data();
}

void Arena::Clear() {
  const size_t needed = used_ + extra_size_;
  used_ = 0;
  extra_.clear();
  extra_size_ = 0;
  if (needed > kept_.size() && needed <= kMaxKeptSize / 8) {
    // The pieces did not all fit: keep more for the next ones. At least
    // twice as much as before, so that this happens only a few times, and
    // not more than kMaxKeptSize.
    const size_t units =
        std::min(kMaxKeptSize / 8, std::max(needed, 2 * kept_.size()));
    std::vector<uint64_t>(units).swap(kept_);
  }
}

}  // namespace cobalt::wasm
