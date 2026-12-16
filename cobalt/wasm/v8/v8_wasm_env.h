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
#include "v8/include/v8-fast-api-calls.h"
#include "v8/include/v8-function-callback.h"
#include "v8/include/v8-function.h"
#include "v8/include/v8-isolate.h"
#include "v8/include/v8-local-handle.h"
#include "v8/include/v8-persistent-handle.h"
#include "v8/include/v8-wasm.h"
#include "v8/include/v8-weak-callback-info.h"

// The engine layer for V8. It is written by hand. The generated binding for
// V8 (v8_import_binding.cc, v8_export_binding.cc) is built on it. The one
// generated file that it includes is the binding table, v8_binding_table.h:
// the imports and the exports of the IDL files.

namespace cobalt::wasm {

// The env of an instance in V8. A thread has one instance in its life.
//
// The env does not keep the instance alive. Whoever holds the
// WebAssembly.Instance object, or a thing that belongs to it, such as one of
// its exported functions, does: in a page, that is script. When V8 has
// collected the instance, the instance is dead (R15.7), as after a fault.
class V8WasmEnv final : public WasmEnv {
 public:
  // The steps of an instantiation, for an embedder that has V8 instantiate
  // the module itself, as Blink does. They run on the thread of the
  // instance, with `context` entered.
  //
  // 1. Creates the env of the instance that is about to be made in
  // `context`, on the current thread, which becomes the thread of the
  // instance. `task_runner` runs tasks on that thread. `fetch_backend`
  // makes the requests of the interface fetch, and the env owns it: null
  // for an instance with no network. Returns null if the thread has an env,
  // or has had one.
  static std::unique_ptr<V8WasmEnv> Create(
      v8::Local<v8::Context> context,
      scoped_refptr<base::SingleThreadTaskRunner> task_runner,
      std::unique_ptr<FetchBackend> fetch_backend);

  // 2. Adds the import binding to `import_object`: one object for each
  // `cobalt_` namespace, with a function for each import. The embedder then
  // has V8 instantiate the module with `import_object`. Returns false if V8
  // has thrown.
  [[nodiscard]] bool AddImports(v8::Local<v8::Object> import_object);

  // 3. Takes the memory and the function of every export from `instance`,
  // the WebAssembly.Instance that V8 has made, starts to watch it, and marks
  // the instance ready. Returns false, with the reason in `*error`, if the
  // guest module has called an import while it was instantiated, or if it
  // does not export its memory and every export of the IDL files (R14.6).
  // The embedder then destroys the env.
  [[nodiscard]] bool Attach(v8::Local<v8::Object> instance, std::string* error);

  ~V8WasmEnv() override;

  // WasmEnv:
  base::span<uint8_t> GetMemory(uint32_t address, uint32_t size) override;

  // For the import binding: the env of the instance whose import is called,
  // or null if the import must not run (R15.5): the instance is dead or gone.
  // An import that the guest calls before the instance is instantiated in
  // full is a fault, and does not run either. FromOptions() is for the fast
  // function of an import, and FromV8Info() for the slow one.
  //
  // Both give the env of the thread. In this version they do not use what V8
  // passes to the function: an import's function can outlive its env, but
  // the thread never gets another one, so the function can only meet its
  // own. If a thread can get a second env one day, the function has to carry
  // the id of its env as its data, and these two read it.
  static V8WasmEnv* FromOptions(const v8::FastApiCallbackOptions& options);
  static V8WasmEnv* FromV8Info(const v8::FunctionCallbackInfo<v8::Value>& info);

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
    // Makes the call. Returns nothing if the instance is dead or gone after
    // it.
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
    // The function of the export. From the start of the call to its end it
    // keeps the function alive, and with it the instance.
    v8::Local<v8::Function> function_;
  };

  // What ended the instance, if a trap or a result of the wrong type did.
  // It is empty after another fault, and when V8 has collected the instance.
  const std::string& trap_message() const { return trap_message_; }

 private:
  V8WasmEnv(v8::Local<v8::Context> context,
            scoped_refptr<base::SingleThreadTaskRunner> task_runner,
            std::unique_ptr<FetchBackend> fetch_backend);

  // What FromOptions() and FromV8Info() share.
  static V8WasmEnv* ForImport();

  // Takes the memory and the functions of the exports from `exports`, the
  // exports object of the instance.
  bool AttachExports(v8::Local<v8::Object> exports, std::string* error);

  // V8 has collected the instance.
  static void OnInstanceCollected(const v8::WeakCallbackInfo<V8WasmEnv>& info);

  v8::Isolate* const isolate_;
  v8::Global<v8::Context> context_;
  // Whether the instance is instantiated in full. Until then its imports do
  // not run.
  bool is_ready_ = false;

  // The WebAssembly.Instance, once it is attached. The handle is weak: it
  // does not keep the instance alive, and V8 calls OnInstanceCollected()
  // when it has collected the instance.
  v8::Global<v8::Object> instance_;

  // The guest's memory. Empty until the exports are attached. A memory does
  // not keep its instance alive.
  v8::Global<v8::WasmMemoryObject> memory_object_;
  // For a memory that can't grow: where it is. Such a memory never moves,
  // and `memory_store_` keeps its bytes alive. Both are empty for a memory
  // that can grow: GetMemory() then asks V8 each time.
  std::shared_ptr<v8::BackingStore> memory_store_;
  base::span<uint8_t> memory_;

  // The function of each export, by index. The handles are weak: a function
  // keeps its instance alive. V8 collects the functions with the instance,
  // and not before.
  std::array<v8::Global<v8::Function>, kV8ExportNames.size()> exports_;

  std::string trap_message_;
};

}  // namespace cobalt::wasm

#endif  // COBALT_WASM_V8_V8_WASM_ENV_H_
