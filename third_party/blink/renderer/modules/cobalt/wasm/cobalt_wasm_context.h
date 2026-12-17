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

#ifndef THIRD_PARTY_BLINK_RENDERER_MODULES_COBALT_WASM_COBALT_WASM_CONTEXT_H_
#define THIRD_PARTY_BLINK_RENDERER_MODULES_COBALT_WASM_COBALT_WASM_CONTEXT_H_

#include <memory>

#include "third_party/blink/renderer/core/execution_context/execution_context.h"
#include "third_party/blink/renderer/core/execution_context/execution_context_lifecycle_observer.h"
#include "third_party/blink/renderer/modules/modules_export.h"
#include "third_party/blink/renderer/platform/heap/garbage_collected.h"
#include "third_party/blink/renderer/platform/supplementable.h"

namespace cobalt::wasm {
class V8WasmEnv;
}  // namespace cobalt::wasm

namespace blink {

class ScriptState;

// The owner of the env of a guest's instance, for one execution context.
// That is a dedicated worker: only there does script have CobaltWebAssembly.
// It is used on the thread of the context only.
//
// The env is created when script asks for an instance. It is destroyed when
// the context is destroyed, which is when the worker ends, or when the
// instantiation fails. Script decides how long the instance lives: when V8
// has collected the instance, the env is dead, and stays here until the
// context is destroyed.
class MODULES_EXPORT CobaltWasmContext final
    : public GarbageCollected<CobaltWasmContext>,
      public Supplement<ExecutionContext>,
      public ExecutionContextLifecycleObserver {
 public:
  static const char kSupplementName[];

  static CobaltWasmContext& From(ExecutionContext& context);

  explicit CobaltWasmContext(ExecutionContext& context);
  CobaltWasmContext(const CobaltWasmContext&) = delete;
  CobaltWasmContext& operator=(const CobaltWasmContext&) = delete;
  ~CobaltWasmContext();

  // Creates the env of the instance that is about to be made in the context
  // of `script_state`. Returns null, with an exception pending, if the
  // context is destroyed, or if the thread has an env already: a thread has
  // one at a time.
  cobalt::wasm::V8WasmEnv* CreateEnv(ScriptState* script_state);

  // The env, or null if there is none.
  cobalt::wasm::V8WasmEnv* env() const { return env_.get(); }

  // The instantiation has failed: destroys the env.
  void DestroyEnv();

  // ExecutionContextLifecycleObserver:
  void ContextDestroyed() override;

  void Trace(Visitor* visitor) const override;

 private:
  std::unique_ptr<cobalt::wasm::V8WasmEnv> env_;
};

}  // namespace blink

#endif  // THIRD_PARTY_BLINK_RENDERER_MODULES_COBALT_WASM_COBALT_WASM_CONTEXT_H_
