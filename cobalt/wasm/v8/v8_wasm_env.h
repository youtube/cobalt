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

#ifndef COBALT_WASM_V8_V8_WASM_ENV_H_
#define COBALT_WASM_V8_V8_WASM_ENV_H_

#include <stdint.h>

#include <array>
#include <memory>
#include <string>

#include "base/containers/span.h"
#include "base/memory/scoped_refptr.h"
#include "base/task/single_thread_task_runner.h"
#include "cobalt/wasm/gen/v8/v8_binding_table.h"
#include "cobalt/wasm/host/core/wasm_env.h"
#include "v8/include/v8-array-buffer.h"
#include "v8/include/v8-context.h"
#include "v8/include/v8-function.h"
#include "v8/include/v8-isolate.h"
#include "v8/include/v8-local-handle.h"
#include "v8/include/v8-persistent-handle.h"
#include "v8/include/v8-wasm.h"

namespace cobalt::wasm {

// V8 engine implementation of WasmEnv (one env per thread at a time). Retains
// strong V8 handles to the WebAssembly.Instance and its exports so the instance
// stays alive for the lifetime of the env regardless of script references.
class V8WasmEnv final : public WasmEnv {
 public:
  // Embedder instantiation sequence (on the instance thread with `context`
  // entered): Create() -> AddImports() -> V8 instantiate -> Attach().

  // Creates an env bound to `context` and `task_runner`. Returns nullptr if
  // the current thread already has a V8WasmEnv (even if faulted).
  static std::unique_ptr<V8WasmEnv> Create(
      v8::Local<v8::Context> context,
      scoped_refptr<base::SingleThreadTaskRunner> task_runner);

  // Populates `import_object` with `cobalt_*` namespace objects and import
  // functions. Returns false if V8 threw an exception.
  [[nodiscard]] bool AddImports(v8::Local<v8::Object> import_object);

  // Validates and retains `instance`, its exported memory, and all required
  // IDL exports. On failure, sets `*error` and returns false (caller should
  // destroy the env). Guest modules must not invoke imports during
  // instantiation before Attach() completes.
  [[nodiscard]] bool Attach(v8::Local<v8::Object> instance, std::string* error);

  ~V8WasmEnv() override;

  // Scoped helper used by generated export bindings to invoke a single export.
  class ExportCall {
   public:
    // `env` must be a live V8WasmEnv.
    ExportCall(WasmEnv& env, V8Export index);
    ExportCall(const ExportCall&) = delete;
    ExportCall& operator=(const ExportCall&) = delete;
    ~ExportCall();

    v8::Isolate* isolate() const { return isolate_; }

    // Invokes the export with `args`. Traps and return-type mismatches trigger
    // Fault() and return 0 (Run() ignores the return value). Also returns 0 if
    // the instance faulted or was destroyed during the call.
    void Run(base::span<v8::Local<v8::Value>> args);
    uint32_t RunI32(base::span<v8::Local<v8::Value>> args);
    uint64_t RunI64(base::span<v8::Local<v8::Value>> args);
    float RunF32(base::span<v8::Local<v8::Value>> args);
    double RunF64(base::span<v8::Local<v8::Value>> args);

   private:
    // Invokes `function_`, faulting on V8 exceptions. Callers must still check
    // `env_` on return because an import may have faulted or destroyed the env.
    v8::MaybeLocal<v8::Value> Call(base::span<v8::Local<v8::Value>> args);
    void WrongResult();

    const WasmEnvPtr env_;
    v8::Isolate* const isolate_;
    v8::HandleScope handle_scope_;
    v8::Local<v8::Context> context_;
    v8::Context::Scope context_scope_;
    // Keeps the export (and instance) alive even if the env is destroyed
    // mid-call.
    v8::Local<v8::Function> function_;
  };

  // Error message recorded on a Wasm trap or export return-type mismatch; empty
  // for other faults.
  const std::string& trap_message() const { return trap_message_; }

 private:
  V8WasmEnv(v8::Local<v8::Context> context,
            scoped_refptr<base::SingleThreadTaskRunner> task_runner);

  bool AttachExports(v8::Local<v8::Object> exports, std::string* error);

  // Keeps the export at `index` of kV8ExportNames. Returns false if there is
  // none.
  bool AttachExport(v8::Local<v8::Object> exports, size_t index);

  // Asks the guest for the ABI version that it was built with. Returns false,
  // with the two versions in `error`, if it is not the version of the host.
  bool CheckAbiVersion(std::string* error);

  // WasmEnv:
  GuestMemory GetGuestMemory() override;

  v8::Isolate* const isolate_;
  v8::Global<v8::Context> context_;
  v8::Global<v8::Object> instance_;
  v8::Global<v8::WasmMemoryObject> memory_object_;
  // Non-null only for fixed-size memories; keeps backing bytes alive without
  // re-querying V8.
  std::shared_ptr<v8::BackingStore> memory_store_;
  std::array<v8::Global<v8::Function>, kV8ExportNames.size()> exports_;
  std::string trap_message_;
};

}  // namespace cobalt::wasm

#endif  // COBALT_WASM_V8_V8_WASM_ENV_H_
