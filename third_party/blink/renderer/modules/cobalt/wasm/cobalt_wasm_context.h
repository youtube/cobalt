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
#include "third_party/blink/renderer/platform/scheduler/public/frame_or_worker_scheduler.h"
#include "third_party/blink/renderer/platform/supplementable.h"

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

  // ExecutionContextLifecycleObserver:
  void ContextDestroyed() override;

  void Trace(Visitor* visitor) const override;

 private:
  void OnSchedulingLifecycleStateChanged(
      scheduler::SchedulingLifecycleState state);

  std::unique_ptr<cobalt::wasm::V8WasmEnv> env_;
  // Tells `env_` when the page is hidden or visible.
  std::unique_ptr<FrameOrWorkerScheduler::LifecycleObserverHandle>
      page_visibility_observer_;
};

}  // namespace blink

#endif  // THIRD_PARTY_BLINK_RENDERER_MODULES_COBALT_WASM_COBALT_WASM_CONTEXT_H_
