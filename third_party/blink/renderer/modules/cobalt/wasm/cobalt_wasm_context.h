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
#include "third_party/blink/renderer/platform/bindings/trace_wrapper_v8_reference.h"
#include "third_party/blink/renderer/platform/heap/garbage_collected.h"
#include "third_party/blink/renderer/platform/supplementable.h"
#include "v8/include/v8-local-handle.h"
#include "v8/include/v8-promise.h"

namespace cobalt::wasm {
class V8WasmEnv;
}  // namespace cobalt::wasm

namespace blink {

class ScriptState;

// Owns the V8WasmEnv for a single DedicatedWorker ExecutionContext. Created on
// CobaltWebAssembly.instantiate() and kept alive (along with its Wasm instance)
// until ContextDestroyed() or instantiation failure.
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
  ~CobaltWasmContext() override;

  // Creates and stores a new V8WasmEnv. Throws a V8 exception and returns
  // nullptr if the context is destroyed or the thread already has an env.
  cobalt::wasm::V8WasmEnv* CreateEnv(ScriptState* script_state);

  cobalt::wasm::V8WasmEnv* env() const { return env_.get(); }

  void DestroyEnv();

  // The resolver of the promise that tells script about a fault. There is one
  // for the life of the context, made when it is first asked for: script can
  // have the promise before there is an instance, and after an instantiation
  // that failed. The env of an instance resolves it. Empty if V8 threw.
  v8::MaybeLocal<v8::Promise::Resolver> FaultResolver(
      ScriptState* script_state);

  // ExecutionContextLifecycleObserver:
  void ContextDestroyed() override;

  void Trace(Visitor* visitor) const override;

 private:
  std::unique_ptr<cobalt::wasm::V8WasmEnv> env_;
  TraceWrapperV8Reference<v8::Promise::Resolver> fault_resolver_;
};

}  // namespace blink

#endif  // THIRD_PARTY_BLINK_RENDERER_MODULES_COBALT_WASM_COBALT_WASM_CONTEXT_H_
