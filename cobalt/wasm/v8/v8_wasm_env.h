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

// The engine layer for V8 (cobalt/wasm/cobalt_wasm_idl_engine_binding.md;
// rule references R... are in cobalt/wasm/cobalt_wasm_idl_spec.md). It is
// written by hand. The generated binding for V8 (v8_import_binding.cc,
// v8_export_binding.cc) is built on it. The one generated file that it
// includes is the binding table, v8_binding_table.h: the imports and the
// exports of the IDL files.

namespace cobalt::wasm {

// The env of an instance in V8. A thread has one instance at a time.
//
// The env keeps the instance alive: it holds the WebAssembly.Instance
// object, and the function of each export, until it is destroyed. So the
// instance lives as long as its env, whether or not script holds it: the
// owner of the env decides when both end.
class V8WasmEnv final : public WasmEnv {
 public:
  // The steps of an instantiation, for an embedder that has V8 instantiate
  // the module itself, as Blink does. They run on the thread of the
  // instance, with `context` entered.
  //
  // 1. Creates the env of the instance that is about to be made in
  // `context`, on the current thread, which becomes the thread of the
  // instance. `task_runner` runs tasks on that thread. Returns null if the
  // thread has an env already, also one whose instance is dead: a thread has
  // one at a time.
  static std::unique_ptr<V8WasmEnv> Create(
      v8::Local<v8::Context> context,
      scoped_refptr<base::SingleThreadTaskRunner> task_runner);

  // 2. Adds the import binding to `import_object`: one object for each
  // `cobalt_` namespace, with a function for each import. The embedder then
  // has V8 instantiate the module with `import_object`. Returns false if V8
  // has thrown.
  [[nodiscard]] bool AddImports(v8::Local<v8::Object> import_object);

  // 3. Takes the memory and the function of every export from `instance`,
  // the WebAssembly.Instance that V8 has made, and keeps the instance. The
  // instance is ready then: the guest may call its imports from now on, and
  // the host can call its exports. Returns false, with the reason in
  // `*error`, if the instance does not export its memory and every export
  // of the IDL files (R14.6). The embedder then destroys the env.
  //
  // A guest module does not call an import while it is instantiated
  // (R14.7): the guest and the page ensure that, and nothing here checks
  // it. Such an import would run on an env that has no memory and no
  // exports yet.
  [[nodiscard]] bool Attach(v8::Local<v8::Object> instance, std::string* error);

  ~V8WasmEnv() override;

  // For the export binding: one call of one export. A raw export function
  // makes one, converts its arguments, and calls one of the Run functions.
  class ExportCall {
   public:
    // `env` is a V8WasmEnv, and is not dead (R16.27).
    ExportCall(WasmEnv& env, V8Export index);
    ExportCall(const ExportCall&) = delete;
    ExportCall& operator=(const ExportCall&) = delete;
    ~ExportCall();

    v8::Isolate* isolate() const { return isolate_; }

    // Calls the export with `args`. Run() is for an export with no result,
    // and the others give the result of the Wasm type in their name. They
    // give the zero value (R15.3) if the instance is dead or gone after the
    // call:
    //   - the guest has trapped, which is reported as a fault here;
    //   - a call that the guest made was a fault;
    //   - the env was destroyed during the call;
    //   - the result is not of the Wasm type that the IDL files give the
    //     export, which is reported as a fault here too. Run() does not look
    //     at what the guest returned.
    void Run(base::span<v8::Local<v8::Value>> args);
    uint32_t RunI32(base::span<v8::Local<v8::Value>> args);
    uint64_t RunI64(base::span<v8::Local<v8::Value>> args);
    float RunF32(base::span<v8::Local<v8::Value>> args);
    double RunF64(base::span<v8::Local<v8::Value>> args);

   private:
    // Makes the call. If the guest trapped, it reports the fault, unless the
    // instance is dead or gone already, and returns nothing. If the guest
    // returned, it returns what the guest returned, and does not look whether
    // the instance is dead or gone: the caller does, before it uses the
    // value or the env.
    v8::MaybeLocal<v8::Value> Call(base::span<v8::Local<v8::Value>> args);

    // The export has returned a value of another type than the IDL files
    // give it: a fault.
    void WrongResult();

    // The env of the call. Null once the instance is dead or gone: after
    // the guest has run, the env is used only if this is not null.
    const WasmEnvPtr env_;
    v8::Isolate* const isolate_;
    v8::HandleScope handle_scope_;
    v8::Local<v8::Context> context_;
    v8::Context::Scope context_scope_;
    // The function of the export. It keeps the function alive, and with it
    // the instance, to the end of the call, also if the env is destroyed
    // during the call.
    v8::Local<v8::Function> function_;
  };

  // What ended the instance, if a trap or a result of the wrong type did.
  // It is empty after another fault.
  const std::string& trap_message() const { return trap_message_; }

 private:
  V8WasmEnv(v8::Local<v8::Context> context,
            scoped_refptr<base::SingleThreadTaskRunner> task_runner);

  // Takes the memory and the functions of the exports from `exports`, the
  // exports object of the instance.
  bool AttachExports(v8::Local<v8::Object> exports, std::string* error);

  // WasmEnv: asks V8 where the guest's memory is. Empty before the exports
  // are attached.
  GuestMemory GetGuestMemory() override;

  v8::Isolate* const isolate_;
  v8::Global<v8::Context> context_;

  // The WebAssembly.Instance, once it is attached. The env keeps it alive
  // until the env is destroyed.
  v8::Global<v8::Object> instance_;

  // The guest's memory. Empty until the exports are attached. A memory does
  // not keep its instance alive.
  v8::Global<v8::WasmMemoryObject> memory_object_;
  // For a memory that can't grow: what keeps its bytes alive. Such a memory
  // never moves, and GetGuestMemory() says that it is fixed. It is empty for
  // a memory that can grow: GetGuestMemory() then asks V8 each time.
  std::shared_ptr<v8::BackingStore> memory_store_;

  // The function of each export, by index. Empty until the exports are
  // attached. The env keeps the functions alive until it is destroyed.
  std::array<v8::Global<v8::Function>, kV8ExportNames.size()> exports_;

  std::string trap_message_;
};

}  // namespace cobalt::wasm

#endif  // COBALT_WASM_V8_V8_WASM_ENV_H_
