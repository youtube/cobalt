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

#include "third_party/blink/renderer/modules/cobalt/wasm/cobalt_wasm_context.h"

#include <memory>
#include <utility>

#include "base/check.h"
#include "cobalt/wasm/v8/v8_wasm_env.h"
#include "third_party/blink/public/platform/task_type.h"
#include "third_party/blink/renderer/bindings/core/v8/v8_throw_dom_exception.h"
#include "third_party/blink/renderer/core/dom/dom_exception.h"
#include "third_party/blink/renderer/modules/cobalt/wasm/wasm_fetch_backend.h"
#include "third_party/blink/renderer/platform/bindings/script_state.h"
#include "third_party/blink/renderer/platform/bindings/v8_throw_exception.h"

namespace blink {

// static
const char CobaltWasmContext::kSupplementName[] = "CobaltWasmContext";

// static
CobaltWasmContext& CobaltWasmContext::From(ExecutionContext& context) {
  CobaltWasmContext* supplement =
      Supplement<ExecutionContext>::From<CobaltWasmContext>(context);
  if (!supplement) {
    supplement = MakeGarbageCollected<CobaltWasmContext>(context);
    Supplement<ExecutionContext>::ProvideTo(context, supplement);
  }
  return *supplement;
}

CobaltWasmContext::CobaltWasmContext(ExecutionContext& context)
    : Supplement<ExecutionContext>(context),
      ExecutionContextLifecycleObserver(&context) {}

CobaltWasmContext::~CobaltWasmContext() {
  // ContextDestroyed() has destroyed the env, before the context, which owns
  // this object, could be collected.
  DCHECK(!env_);
}

cobalt::wasm::V8WasmEnv* CobaltWasmContext::CreateEnv(
    ScriptState* script_state) {
  v8::Isolate* isolate = script_state->GetIsolate();
  ExecutionContext* context = GetExecutionContext();
  if (!context || context->IsContextDestroyed()) {
    V8ThrowException::ThrowTypeError(isolate,
                                     "The execution context is destroyed.");
    return nullptr;
  }
  // Null if the thread has an env, or has had one. `env_` is set only to a
  // new env: a second call must not destroy the env of the first one, whose
  // instance can be running. The env gets the fetch backend of this context:
  // the requests of the guest are made as fetch() of the context makes them.
  std::unique_ptr<cobalt::wasm::V8WasmEnv> env =
      cobalt::wasm::V8WasmEnv::Create(
          script_state->GetContext(),
          context->GetTaskRunner(TaskType::kInternalDefault),
          std::make_unique<WasmFetchBackend>(*context));
  if (!env) {
    V8ThrowDOMException::Throw(
        isolate, DOMExceptionCode::kInvalidStateError,
        "A thread has one Cobalt Wasm instance in its life, and this thread "
        "has its instance, or has had it.");
    return nullptr;
  }
  DCHECK(!env_);
  env_ = std::move(env);
  return env_.get();
}

void CobaltWasmContext::DestroyEnv() {
  // Moved out first: destroying the env makes every WasmEnvPtr to it null,
  // and host code can react to that.
  std::unique_ptr<cobalt::wasm::V8WasmEnv> env = std::move(env_);
}

void CobaltWasmContext::ContextDestroyed() {
  DestroyEnv();
}

void CobaltWasmContext::Trace(Visitor* visitor) const {
  Supplement<ExecutionContext>::Trace(visitor);
  ExecutionContextLifecycleObserver::Trace(visitor);
}

}  // namespace blink
