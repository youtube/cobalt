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

#include <inttypes.h>
#include <stddef.h>

#include <utility>

#include "base/check.h"
#include "base/functional/bind.h"
#include "base/location.h"
#include "base/logging.h"
#include "base/notreached.h"
#include "base/strings/stringprintf.h"

namespace cobalt::wasm {

namespace {

// The name of a resource type in a fault message.
const char* ResourceTypeName(WasmResourceType type) {
  switch (type) {
    case WasmResourceType::kUnknown:
      return "unknown";
    case WasmResourceType::kSystemTimer:
      return "timer";
    case WasmResourceType::kDrmSystem:
      return "drm_system";
    case WasmResourceType::kBufferStore:
      return "buffer_store";
    case WasmResourceType::kPlayer:
      return "player";
  }
  NOTREACHED();
}

}  // namespace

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
  DCHECK(!current_);
  current_ = this;
}

WasmEnv::~WasmEnv() {
  DCHECK(IsOnInstanceThread());
  if (current_ == this) {
    current_ = nullptr;
  }
  // Invalidate weak pointers before Shutdown() so resources cannot access the
  // partially destroyed env.
  weak_factory_.InvalidateWeakPtrs();
  Shutdown();
}

void WasmEnv::Fault(std::string message) {
  DCHECK(IsOnInstanceThread());
  if (is_dead_) {
    return;
  }
  // A fault is a guest bug, not a broken invariant of the host: no DCHECK.
  // Every build ends the instance and tells script (OnFault()).
  LOG(ERROR) << "wasm: fault: " << message;
  is_dead_ = true;
  fault_message_ = std::move(message);
  current_ = nullptr;
  weak_factory_.InvalidateWeakPtrs();
  pending_payload_write_.Reset();
  // Defer resource shutdown because Fault() may run mid-import or mid-export.
  task_runner_->PostTask(
      FROM_HERE,
      base::BindOnce(&WasmEnv::Shutdown, lifetime_weak_factory_.GetWeakPtr()));
  // Tell the engine layer after that: the two tasks run in this order.
  task_runner_->PostTask(
      FROM_HERE,
      base::BindOnce(&WasmEnv::OnFault, lifetime_weak_factory_.GetWeakPtr()));
}

void WasmEnv::FaultOutOfBounds(uint32_t address, uint64_t size) {
  Fault(base::StringPrintf(
      "the guest gave an address outside its memory: address %u, size %" PRIu64
      ", memory size %zu",
      address, size, guest_memory_.bytes.size()));
}

void WasmEnv::Shutdown() {
  if (is_shut_down_) {
    return;
  }
  is_shut_down_ = true;
  // Detach slots first so the table is empty during shutdown notifications and
  // destruction.
  std::vector<ResourceSlot> slots = std::move(resource_slots_);
  resource_slots_.clear();
  free_resource_slots_.clear();
  for (ResourceSlot& slot : slots) {
    if (slot.resource) {
      slot.resource->OnWasmEnvShutdown();
    }
  }
  slots.clear();
}

uint32_t WasmEnv::AddResource(std::unique_ptr<WasmResource> resource) {
  DCHECK(IsOnInstanceThread());
  CHECK(resource);
  CHECK(resource->handle_ == 0);
  if (is_dead_) {
    return 0;
  }
  uint16_t index;
  if (!free_resource_slots_.empty()) {
    index = free_resource_slots_.back();
    free_resource_slots_.pop_back();
  } else {
    if (resource_slots_.size() > 0xFFFF) {
      // Slot index is 16 bits.
      Fault("the instance has 65,536 resources, and the guest added one more");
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

WasmEnv::ResourceSlot* WasmEnv::FindResourceSlot(uint32_t handle) {
  const size_t index = handle & 0xFFFF;
  if (index >= resource_slots_.size()) {
    return nullptr;
  }
  ResourceSlot& slot = resource_slots_[index];
  if (!slot.resource || slot.generation != handle >> 16) {
    return nullptr;
  }
  return &slot;
}

WasmResource* WasmEnv::GetResource(uint32_t handle, WasmResourceType type) {
  DCHECK(IsOnInstanceThread());
  CHECK(type != WasmResourceType::kUnknown);
  const ResourceSlot* slot = FindResourceSlot(handle);
  if (!slot || slot->resource->type_ != type) {
    return nullptr;
  }
  return slot->resource.get();
}

void WasmEnv::RemoveResource(uint32_t handle, WasmResourceType type) {
  if (!GetResource(handle, type)) {
    return;
  }
  const uint16_t index = handle & 0xFFFF;
  ResourceSlot& slot = resource_slots_[index];
  if (slot.dependent_count > 0) {
    // The resource stays in its slot: Shutdown() destroys it after the
    // resources that use it have let go of it.
    Fault(base::StringPrintf(
        "the guest removed the resource %u (%s) while %u resources depend on "
        "it",
        handle, ResourceTypeName(type), slot.dependent_count));
    return;
  }
  // Release the slot before `resource` is destroyed so its destructor sees the
  // updated table.
  std::unique_ptr<WasmResource> resource = std::move(slot.resource);
  // Moving leaves `slot.dependencies` empty; its memory is freed with the
  // local at the end of this function.
  std::vector<uint32_t> dependencies = std::move(slot.dependencies);
  slot.generation = slot.generation == 0xFFFF ? 1 : slot.generation + 1;
  free_resource_slots_.push_back(index);
  // Destroy the resource before letting go of its dependencies: they cannot
  // be removed while it still exists.
  resource.reset();
  for (uint32_t dependency : dependencies) {
    ResourceSlot* dependency_slot = FindResourceSlot(dependency);
    DCHECK(dependency_slot);
    DCHECK(dependency_slot->dependent_count > 0);
    --dependency_slot->dependent_count;
  }
}

void WasmEnv::AddResourceDependency(uint32_t dependent, uint32_t dependency) {
  DCHECK(IsOnInstanceThread());
  ResourceSlot* dependent_slot = FindResourceSlot(dependent);
  ResourceSlot* dependency_slot = FindResourceSlot(dependency);
  if (!dependent_slot || !dependency_slot ||
      dependent_slot == dependency_slot) {
    Fault(base::StringPrintf("the resource %u can't depend on the resource %u",
                             dependent, dependency));
    return;
  }
  dependent_slot->dependencies.push_back(dependency);
  ++dependency_slot->dependent_count;
}

void WasmEnv::RefreshGuestMemory() {
  guest_memory_ = GetGuestMemory();
  // Cap the accessible window so addresses beyond kMaxGuestMemorySize fault.
  if (guest_memory_.bytes.size() > kMaxGuestMemorySize) {
    guest_memory_.bytes = guest_memory_.bytes.first(kMaxGuestMemorySize);
  }
  payload_writer_.MoveTo(guest_memory_.bytes);
}

void WasmEnv::KeepPayloadForTake(size_t size, PayloadWriteCallback write) {
  DCHECK(is_export_running_);
  DCHECK(write);
  DCHECK(!pending_payload_write_);
  DCHECK(size > payload_writer_.capacity());
  pending_payload_write_ = std::move(write);
  pending_payload_size_ = static_cast<uint32_t>(size);
}

bool WasmEnv::TakePayload(uint32_t dst, uint32_t size, uint32_t capacity) {
  // Payloads must be 8-byte aligned for all wire types.
  DCHECK(dst % 8 == 0);
  if (!pending_payload_write_) {
    Fault("the guest called take() with no payload waiting");
    return false;
  }
  if (size != pending_payload_size_ || (capacity != 0 && capacity < size)) {
    Fault(base::StringPrintf(
        "the guest called take() with size %u and capacity %u for a payload "
        "of %u bytes",
        size, capacity, pending_payload_size_));
    return false;
  }
  // Validate the full registered buffer now so subsequent direct writes
  // cannot fault or overflow; Wasm memory never shrinks.
  const uint32_t bytes = capacity != 0 ? capacity : size;
  const base::span<uint8_t> place = GuestArray<uint8_t>(dst, bytes);
  if (place.empty()) {
    return false;
  }
  if (capacity != 0) {
    // Adopt this buffer for the current and future payloads.
    payload_writer_ = PayloadWriter(place, dst);
    std::move(pending_payload_write_).Run(payload_writer_);
    DCHECK(payload_writer_.size() == size);
  } else {
    // One-off buffer for this payload only; keep the existing reusable buffer.
    PayloadWriter writer(place, dst);
    std::move(pending_payload_write_).Run(writer);
    DCHECK(writer.size() == size);
  }
  DCHECK(!pending_payload_write_);
  return true;
}

bool WasmEnv::BeginImport() {
  DCHECK(IsOnInstanceThread());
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
  DCHECK(!is_import_running_);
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
