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

// The classes of resources. Each class that is derived from WasmResource has
// one value here.
enum class WasmResourceType : uint16_t {
  kUnknown = 0,  // Not the type of a class: no resource has it.
  kSystemTimer = 1,
  kDrmSystem = 2,
  kBufferStore = 3,
  kPlayer = 4,
  kFetch = 5,
};

// Something that host code creates for an instance, and that the guest names
// by a handle (`Handle` of runtime.widl): a timer, for example. The env of
// the instance owns it (WasmEnv::AddResource), and destroys it when host code
// removes it or when the instance ends. It is created, used and destroyed on
// the instance's thread.
//
// A resource MUST NOT keep a WasmEnv* or a WasmEnv&. It keeps a WasmEnvPtr,
// which is null when the instance ends.
class WasmResource {
 public:
  WasmResource(const WasmResource&) = delete;
  WasmResource& operator=(const WasmResource&) = delete;
  virtual ~WasmResource();

  // The handle that the env gave it. 0 until the env has it.
  uint32_t handle() const { return handle_; }

  WasmResourceType type() const { return type_; }

 protected:
  // `type` is the value of the class. It is not kUnknown.
  explicit WasmResource(WasmResourceType type);

 private:
  friend class WasmEnv;

  // The instance is dead or gone, and the env is about to destroy this
  // resource. The env calls it once, on every resource of the instance
  // before any of them is destroyed. Every WasmEnvPtr to the instance is
  // null already. A class overrides it to let go of what it must not have
  // when another resource is destroyed.
  virtual void OnWasmEnvShutdown() {}

  const WasmResourceType type_;
  uint32_t handle_ = 0;
};

}  // namespace cobalt::wasm

#endif  // COBALT_WASM_HOST_CORE_WASM_RESOURCE_H_
