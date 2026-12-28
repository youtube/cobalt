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

#ifndef COBALT_WASM_HOST_CORE_WASM_RESOURCE_H_
#define COBALT_WASM_HOST_CORE_WASM_RESOURCE_H_

#include <stdint.h>

namespace cobalt::wasm {

// Concrete resource types stored in WasmEnv's handle table.
enum class WasmResourceType : uint16_t {
  kUnknown = 0,
  kSystemTimer = 1,
  kDrmSystem = 2,
  kBufferStore = 3,
  kPlayer = 4,
  kPageVisibilityWatch = 5,
};

// Base class for host objects owned by a WasmEnv and referenced from the guest
// by an opaque handle. Created, used, and destroyed on the instance thread.
// Subclasses must hold a WasmEnvPtr (not a raw WasmEnv* or WasmEnv&) because
// the env may fault before resources are destroyed.
class WasmResource {
 public:
  WasmResource(const WasmResource&) = delete;
  WasmResource& operator=(const WasmResource&) = delete;
  virtual ~WasmResource();

  // Assigned by WasmEnv::AddResource(); 0 before registration.
  uint32_t handle() const { return handle_; }

  WasmResourceType type() const { return type_; }

 protected:
  // `type` must not be kUnknown.
  explicit WasmResource(WasmResourceType type);

 private:
  friend class WasmEnv;

  // Called once on all live resources before any are destroyed during env
  // shutdown (with all WasmEnvPtrs already invalidated). Override to break
  // cross-resource references or stop async work before destruction.
  virtual void OnWasmEnvShutdown() {}

  const WasmResourceType type_;
  uint32_t handle_ = 0;
};

}  // namespace cobalt::wasm

#endif  // COBALT_WASM_HOST_CORE_WASM_RESOURCE_H_
