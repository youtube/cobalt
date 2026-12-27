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
  // ContextDestroyed() clears `env_` before Oilpan collects this supplement.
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
  v8::Local<v8::Promise::Resolver> fault_resolver;
  if (!FaultResolver(script_state).ToLocal(&fault_resolver)) {
    // V8 threw.
    return nullptr;
  }
  // Fails if this thread already has a live, instantiating, or faulted env
  // (without disturbing an existing `env_`).
  std::unique_ptr<cobalt::wasm::V8WasmEnv> env =
      cobalt::wasm::V8WasmEnv::Create(
          script_state->GetContext(),
          context->GetTaskRunner(TaskType::kInternalDefault), fault_resolver);
  if (!env) {
    V8ThrowDOMException::Throw(
        isolate, DOMExceptionCode::kInvalidStateError,
        "A thread has one Cobalt Wasm instance at a time, and this thread "
        "has its instance, or is instantiating it.");
    return nullptr;
  }
  DCHECK(!env_);
  env_ = std::move(env);
  return env_.get();
}

v8::MaybeLocal<v8::Promise::Resolver> CobaltWasmContext::FaultResolver(
    ScriptState* script_state) {
  v8::Isolate* isolate = script_state->GetIsolate();
  if (fault_resolver_.IsEmpty()) {
    v8::Local<v8::Promise::Resolver> resolver;
    if (!v8::Promise::Resolver::New(script_state->GetContext())
             .ToLocal(&resolver)) {
      return {};
    }
    fault_resolver_.Reset(isolate, resolver);
  }
  return fault_resolver_.Get(isolate);
}

void CobaltWasmContext::DestroyEnv() {
  // Move out before destroying so `env_` is already null during env teardown.
  std::unique_ptr<cobalt::wasm::V8WasmEnv> env = std::move(env_);
}

void CobaltWasmContext::ContextDestroyed() {
  DestroyEnv();
}

void CobaltWasmContext::Trace(Visitor* visitor) const {
  visitor->Trace(fault_resolver_);
  Supplement<ExecutionContext>::Trace(visitor);
  ExecutionContextLifecycleObserver::Trace(visitor);
}

}  // namespace blink
