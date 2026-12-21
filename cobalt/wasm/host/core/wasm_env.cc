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

#include "cobalt/wasm/host/core/wasm_env.h"

#include <stddef.h>

#include <utility>

#include "base/check.h"
#include "base/functional/bind.h"
#include "base/location.h"

namespace cobalt::wasm {

// static
constinit thread_local WasmEnv* WasmEnv::current_ = nullptr;

WasmEnv::ResourceSlot::ResourceSlot() = default;
WasmEnv::ResourceSlot::ResourceSlot(ResourceSlot&&) noexcept = default;
WasmEnv::ResourceSlot& WasmEnv::ResourceSlot::operator=(
    ResourceSlot&&) noexcept = default;
WasmEnv::ResourceSlot::~ResourceSlot() = default;

WasmEnv::WasmEnv(scoped_refptr<base::SingleThreadTaskRunner> task_runner)
    : task_runner_(std::move(task_runner)) {
  weak_this_ = weak_factory_.GetWeakPtr();
  // A thread has one env whose instance is alive at a time: the engine layer
  // creates no second one.
  DCHECK(!current_);
  current_ = this;
}

WasmEnv::~WasmEnv() {
  DCHECK(IsOnInstanceThread());
  // Unless Fault() has done it already: from now on, an import's
  // function of this instance finds no env.
  if (current_ == this) {
    current_ = nullptr;
  }
  weak_factory_.InvalidateWeakPtrs();
  // This does nothing if the task of Fault() has run. A task of Fault()
  // that has not run yet never will. The class that is derived
  // from this one is gone already: a resource can't reach the env, because
  // every WasmEnvPtr is null.
  Shutdown();
}

void WasmEnv::Fault() {
  DCHECK(IsOnInstanceThread());
  if (is_dead_) {
    return;  // Dead already: a fault was reported before.
  }
  is_dead_ = true;
  // No import of the instance runs any more (R15.5): its functions find no
  // env.
  DCHECK(current_ == this);
  current_ = nullptr;
  // Every WasmEnvPtr is null from now on (R16.6), and `weak_this_` too.
  weak_factory_.InvalidateWeakPtrs();
  // A payload that waits for take is not written any more. The glue does not
  // call ClearPayload() on a dead instance.
  pending_payload_write_.Reset();
  // The resources are not told now: this can run inside an import, or inside
  // a call from host to guest.
  task_runner_->PostTask(
      FROM_HERE,
      base::BindOnce(&WasmEnv::Shutdown, lifetime_weak_factory_.GetWeakPtr()));
}

void WasmEnv::Shutdown() {
  if (is_shut_down_) {
    return;
  }
  is_shut_down_ = true;
  // Out of the env first, so that the table is empty while the resources are
  // told and destroyed.
  std::vector<ResourceSlot> slots = std::move(resource_slots_);
  resource_slots_.clear();
  free_resource_slots_.clear();
  for (ResourceSlot& slot : slots) {
    if (slot.resource) {
      slot.resource->OnWasmEnvShutdown();
    }
  }
  slots.clear();  // Destroys the resources.
}

uint32_t WasmEnv::AddResource(std::unique_ptr<WasmResource> resource) {
  DCHECK(IsOnInstanceThread());
  CHECK(resource);
  CHECK(resource->handle_ == 0);
  if (is_dead_) {
    return 0;  // Dead: `resource` is destroyed here.
  }
  uint16_t index;
  if (!free_resource_slots_.empty()) {
    index = free_resource_slots_.back();
    free_resource_slots_.pop_back();
  } else {
    if (resource_slots_.size() > 0xFFFF) {
      Fault();  // An index has 16 bits.
      return 0;
    }
    index = static_cast<uint16_t>(resource_slots_.size());
    resource_slots_.emplace_back();
  }
  ResourceSlot& slot = resource_slots_[index];
  const uint32_t handle = uint32_t{slot.generation} << 16 | index;
  resource->handle_ = handle;
  slot.resource = std::move(resource);
  return handle;
}

WasmResource* WasmEnv::GetResource(uint32_t handle, WasmResourceType type) {
  DCHECK(IsOnInstanceThread());
  CHECK(type != WasmResourceType::kUnknown);
  const size_t index = handle & 0xFFFF;
  if (index >= resource_slots_.size()) {
    return nullptr;  // The handle was never given.
  }
  const ResourceSlot& slot = resource_slots_[index];
  if (!slot.resource || slot.generation != handle >> 16 ||
      slot.resource->type_ != type) {
    return nullptr;  // Free, another use of the slot, or another type.
  }
  return slot.resource.get();
}

void WasmEnv::RemoveResource(uint32_t handle, WasmResourceType type) {
  if (!GetResource(handle, type)) {
    return;
  }
  const uint16_t index = handle & 0xFFFF;
  ResourceSlot& slot = resource_slots_[index];
  // The slot is free before the resource is destroyed, which is at the end
  // of this function: its destructor finds the table as it will be.
  std::unique_ptr<WasmResource> resource = std::move(slot.resource);
  slot.generation = slot.generation == 0xFFFF ? 1 : slot.generation + 1;
  free_resource_slots_.push_back(index);
}

void WasmEnv::RefreshGuestMemory() {
  guest_memory_ = GetGuestMemory();
  // A memory that has grown past what R14.1 allows: the host uses only the
  // start of it, so an address or a size past that is a fault. A memory
  // never shrinks, so the place of the payload stays inside.
  if (guest_memory_.bytes.size() > kMaxGuestMemorySize) {
    guest_memory_.bytes = guest_memory_.bytes.first(kMaxGuestMemorySize);
  }
  payload_writer_.MoveTo(guest_memory_.bytes);
}

void WasmEnv::KeepPayloadForTake(size_t size, PayloadWriteCallback write) {
  DCHECK(is_export_running_);
  DCHECK(write);
  // The payload of an earlier call does not wait any more: ClearPayload().
  DCHECK(!pending_payload_write_);
  // The glue comes here only with a payload that does not fit the buffer.
  DCHECK(size > payload_writer_.capacity());
  pending_payload_write_ = std::move(write);
  // A payload is smaller than 4 GB (R13.11). With more, a bug of the host,
  // the guest gets a size that is too small, and the writer of take stops at
  // the end of `dst`, with a CHECK.
  pending_payload_size_ = static_cast<uint32_t>(size);
}

bool WasmEnv::TakePayload(uint32_t dst, uint32_t size, uint32_t capacity) {
  // The guest reads a payload through references to its types, so it gives a
  // place that is aligned for all of them (R13.13). The host only writes
  // bytes there.
  DCHECK(dst % 8 == 0);
  // A bug of the guest (R13.16): no payload waits, `size` is not its size,
  // or the buffer is too small for it. A smaller `size` would make the
  // writer go past `dst`, so the size has to be the same.
  if (!pending_payload_write_ || size != pending_payload_size_ ||
      (capacity != 0 && capacity < size)) {
    Fault();
    return false;
  }
  // The guest's memory for the payload: the whole buffer, if it gives one.
  // That is checked now, once: later payloads are written to the buffer with
  // no take, and a buffer that is not inside the guest's memory is a fault
  // of the guest here, and not a CHECK of the host there.
  const uint32_t bytes = capacity != 0 ? capacity : size;
  const base::span<uint8_t> place = GuestArray<uint8_t>(dst, bytes);
  if (place.empty()) {
    return false;  // `dst` is not valid: GuestArray() has reported the fault.
  }
  if (capacity != 0) {
    // The guest's buffer from now on: the env's writer writes this payload
    // there, and later ones.
    payload_writer_ = PayloadWriter(place, dst);
    std::move(pending_payload_write_).Run(payload_writer_);
    DCHECK(payload_writer_.size() == size);
  } else {
    // Memory for this payload only: the buffer is what it was.
    PayloadWriter writer(place, dst);
    std::move(pending_payload_write_).Run(writer);
    DCHECK(writer.size() == size);
  }
  // The payload is taken: Run() has left the callback null, and a second
  // take for it finds none.
  DCHECK(!pending_payload_write_);
  return true;
}

// The glue calls the four functions below inside a DCHECK, so they run only
// in a build that has DCHECKs enabled.

bool WasmEnv::BeginImport() {
  DCHECK(IsOnInstanceThread());
  // Imports of one instance do not nest.
  DCHECK(!is_import_running_);
  is_import_running_ = true;
  return true;
}

bool WasmEnv::EndImport() {
  DCHECK(IsOnInstanceThread());
  DCHECK(is_import_running_);
  is_import_running_ = false;
  return true;
}

bool WasmEnv::BeginExport() {
  DCHECK(IsOnInstanceThread());
  // The host does not call the guest while an import is running (R7.15).
  DCHECK(!is_import_running_);
  // One call from host to guest at a time (R7.15): the env has one payload.
  DCHECK(!is_export_running_);
  is_export_running_ = true;
  return true;
}

bool WasmEnv::EndExport() {
  DCHECK(IsOnInstanceThread());
  DCHECK(is_export_running_);
  is_export_running_ = false;
  return true;
}

}  // namespace cobalt::wasm
