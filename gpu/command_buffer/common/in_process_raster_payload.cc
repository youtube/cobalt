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

#include "gpu/command_buffer/common/in_process_raster_payload.h"

#include <algorithm>
#include <memory>
#include <tuple>
#include <utility>
#include <vector>

#include "base/memory/ptr_util.h"
#include "base/no_destructor.h"

namespace gpu {
namespace raster {

InProcessRasterPayload::InProcessRasterPayload() = default;
InProcessRasterPayload::~InProcessRasterPayload() = default;
InProcessRasterPayload::InProcessRasterPayload(InProcessRasterPayload&& other) =
    default;
InProcessRasterPayload& InProcessRasterPayload::operator=(
    InProcessRasterPayload&& other) = default;

// static
InProcessRasterPayloadRegistry& InProcessRasterPayloadRegistry::GetInstance() {
  static base::NoDestructor<InProcessRasterPayloadRegistry> instance;
  return *instance;
}

InProcessRasterPayloadRegistry::InProcessRasterPayloadRegistry() = default;
InProcessRasterPayloadRegistry::~InProcessRasterPayloadRegistry() = default;

InProcessRasterPayloadRegistry::Entry::Entry(
    std::unique_ptr<InProcessRasterPayload> payload,
    uintptr_t owner)
    : payload(std::move(payload)), owner(owner) {}
InProcessRasterPayloadRegistry::Entry::Entry(Entry&& other) = default;
InProcessRasterPayloadRegistry::Entry&
InProcessRasterPayloadRegistry::Entry::operator=(Entry&& other) = default;
InProcessRasterPayloadRegistry::Entry::~Entry() = default;

void InProcessRasterPayloadRegistry::Register(InProcessRasterPayload* payload,
                                              const void* owner) {
  base::AutoLock lock(lock_);
  entries_.emplace_back(base::WrapUnique(payload),
                        reinterpret_cast<uintptr_t>(owner));
}

bool InProcessRasterPayloadRegistry::Take(InProcessRasterPayload* payload) {
  base::AutoLock lock(lock_);
  auto it = std::find_if(
      entries_.begin(), entries_.end(),
      [payload](const Entry& entry) { return entry.payload.get() == payload; });
  if (it != entries_.end()) {
    // Ownership is transferred to the caller.
    std::ignore = it->payload.release();
    entries_.erase(it);
    return true;
  }
  return false;
}

void InProcessRasterPayloadRegistry::ClearForOwner(const void* owner) {
  const uintptr_t owner_key = reinterpret_cast<uintptr_t>(owner);
  std::vector<std::unique_ptr<InProcessRasterPayload>> to_delete;
  {
    base::AutoLock lock(lock_);
    base::circular_deque<Entry> kept;
    for (auto& entry : entries_) {
      if (entry.owner == owner_key) {
        to_delete.push_back(std::move(entry.payload));
      } else {
        kept.push_back(std::move(entry));
      }
    }
    entries_.swap(kept);
  }
  // The payloads in |to_delete| are destroyed outside of the lock.
}

}  // namespace raster
}  // namespace gpu
