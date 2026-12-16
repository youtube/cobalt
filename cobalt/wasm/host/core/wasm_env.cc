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
#include "cobalt/wasm/host/network/fetch_backend.h"

namespace cobalt::wasm {

WasmEnv::WasmEnv(scoped_refptr<base::SingleThreadTaskRunner> task_runner,
                 std::unique_ptr<FetchBackend> fetch_backend)
    : task_runner_(std::move(task_runner)),
      fetch_backend_(std::move(fetch_backend)) {
  weak_this_ = weak_factory_.GetWeakPtr();
}

WasmEnv::~WasmEnv() {
  DCHECK(IsOnInstanceThread());
  weak_factory_.InvalidateWeakPtrs();
  // This does nothing if the task of MarkDead() has run. A task of
  // MarkDead() that has not run yet never will. The class that is derived
  // from this one is gone already: a resource can't reach the env, because
  // every WasmEnvPtr is null.
  Shutdown();
  // The resources are gone: no request of the fetch backend is left when the
  // backend is destroyed, with the members of this object.
}

void WasmEnv::Fault() {
  MarkDead();
}

void WasmEnv::MarkDead() {
  DCHECK(IsOnInstanceThread());
  if (!weak_this_) {
    return;  // Dead already: an engine can collect an instance after a fault.
  }
  // Every WasmEnvPtr is null from now on (R16.6), and `weak_this_` too.
  weak_factory_.InvalidateWeakPtrs();
  // If a call from host to guest is in progress, its payload is not taken
  // any more.
  export_payload_.Clear();
  // The resources are not told now: this can run inside an import, inside a
  // call from host to guest, or inside a garbage collection of the engine.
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
  if (!weak_this_) {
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

// A scope finds its env for as long as the env exists, also when the
// instance is dead: a fault in an import, or in a call to the guest, does
// not stop the scope from ending what it began.
WasmEnv::ImportScope::ImportScope(WasmEnv& env)
    : env_(env.lifetime_weak_factory_.GetWeakPtr()) {
  // Imports of one instance do not nest: the arena holds one import's arrays.
  CHECK(!env.is_import_running_);
  env.is_import_running_ = true;
}

WasmEnv::ImportScope::~ImportScope() {
  if (WasmEnv* env = env_.get()) {
    env->is_import_running_ = false;
    env->import_arena_.Clear();
  }
}

WasmEnv::ExportScope::ExportScope(WasmEnv& env)
    : env_(env.lifetime_weak_factory_.GetWeakPtr()) {
  CHECK(env.IsOnInstanceThread());
  CHECK(!env.is_import_running_);
  // One call from host to guest at a time (R7.15): the env has one payload.
  CHECK(!env.is_export_running_);
  env.is_export_running_ = true;
}

WasmEnv::ExportScope::~ExportScope() {
  // The WasmEnv can be gone by now: the guest's code has run.
  if (WasmEnv* env = env_.get()) {
    env->is_export_running_ = false;
    env->export_payload_.Clear();
  }
}

WasmEnv::ImportScope WasmEnv::BeginImport() {
  return ImportScope(*this);
}

WasmEnv::ExportScope WasmEnv::BeginExport() {
  return ExportScope(*this);
}

}  // namespace cobalt::wasm
