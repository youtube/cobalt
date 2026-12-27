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

#include "third_party/blink/renderer/modules/cobalt/wasm/cobalt_web_assembly.h"

#include <string>
#include <string_view>

#include "cobalt/wasm/gen/host/runtime_host.h"
#include "cobalt/wasm/v8/v8_wasm_env.h"
#include "third_party/blink/renderer/bindings/core/v8/script_promise.h"
#include "third_party/blink/renderer/core/execution_context/execution_context.h"
#include "third_party/blink/renderer/modules/cobalt/wasm/cobalt_wasm_context.h"
#include "third_party/blink/renderer/platform/bindings/exception_state.h"
#include "third_party/blink/renderer/platform/bindings/script_state.h"
#include "third_party/blink/renderer/platform/bindings/v8_binding.h"
#include "third_party/blink/renderer/platform/bindings/v8_throw_exception.h"
#include "third_party/blink/renderer/platform/heap/garbage_collected.h"
#include "third_party/blink/renderer/platform/heap/member.h"
#include "third_party/blink/renderer/platform/wtf/text/wtf_string.h"
#include "third_party/blink/renderer/platform/wtf/vector.h"
#include "v8/include/v8-container.h"
#include "v8/include/v8-context.h"
#include "v8/include/v8-function.h"
#include "v8/include/v8-object.h"
#include "v8/include/v8-primitive.h"
#include "v8/include/v8-promise.h"

namespace blink {

namespace {

// Namespace prefix reserved for Cobalt Wasm host imports.
constexpr std::string_view kReservedPrefix = "cobalt_";

// Copies enumerable string-keyed properties (own and inherited) from
// `import_object` into a fresh null-prototype object so Cobalt's import
// bindings are never exposed to script getters. Throws on `cobalt_*` keys.
v8::MaybeLocal<v8::Object> CopyImportObject(
    v8::Local<v8::Context> context,
    v8::Local<v8::Object> import_object) {
  v8::Isolate* isolate = context->GetIsolate();
  Vector<v8::Local<v8::Name>> names;
  Vector<v8::Local<v8::Value>> values;
  if (!import_object.IsEmpty()) {
    v8::Local<v8::Array> property_names;
    if (!import_object
             ->GetPropertyNames(context,
                                v8::KeyCollectionMode::kIncludePrototypes,
                                static_cast<v8::PropertyFilter>(
                                    v8::ONLY_ENUMERABLE | v8::SKIP_SYMBOLS),
                                v8::IndexFilter::kIncludeIndices,
                                v8::KeyConversionMode::kConvertToString)
             .ToLocal(&property_names)) {
      return {};
    }
    for (uint32_t i = 0; i < property_names->Length(); ++i) {
      v8::Local<v8::Value> name;
      v8::Local<v8::Value> value;
      if (!property_names->Get(context, i).ToLocal(&name) ||
          !name->IsString()) {
        return {};
      }
      v8::String::Utf8Value utf8(isolate, name);
      if (*utf8 &&
          std::string_view(*utf8, utf8.length()).starts_with(kReservedPrefix)) {
        V8ThrowException::ThrowTypeError(
            isolate,
            "The import object has a property whose name starts with "
            "\"cobalt_\". These names are reserved for Cobalt.");
        return {};
      }
      if (!import_object->Get(context, name).ToLocal(&value)) {
        return {};
      }
      names.push_back(name.As<v8::Name>());
      values.push_back(value);
    }
  }
  return v8::Object::New(isolate, v8::Null(isolate), names.data(),
                         values.data(), names.size());
}

// Delegates to JS WebAssembly.instantiate() (V8 exposes no C++ equivalent).
v8::MaybeLocal<v8::Promise> CallWebAssemblyInstantiate(
    v8::Local<v8::Context> context,
    v8::Local<v8::Value> source,
    v8::Local<v8::Object> imports) {
  v8::Isolate* isolate = context->GetIsolate();
  v8::Local<v8::Value> web_assembly;
  v8::Local<v8::Value> instantiate;
  if (!context->Global()
           ->Get(context, V8AtomicString(isolate, "WebAssembly"))
           .ToLocal(&web_assembly)) {
    return {};
  }
  if (!web_assembly->IsObject()) {
    V8ThrowException::ThrowTypeError(isolate, "WebAssembly is not available.");
    return {};
  }
  if (!web_assembly.As<v8::Object>()
           ->Get(context, V8AtomicString(isolate, "instantiate"))
           .ToLocal(&instantiate)) {
    return {};
  }
  if (!instantiate->IsFunction()) {
    V8ThrowException::ThrowTypeError(
        isolate, "WebAssembly.instantiate is not a function.");
    return {};
  }
  v8::Local<v8::Value> arguments[] = {source, imports};
  v8::Local<v8::Value> result;
  if (!instantiate.As<v8::Function>()
           ->Call(context, web_assembly, std::size(arguments), arguments)
           .ToLocal(&result)) {
    return {};
  }
  if (!result->IsPromise()) {
    // Possible if script monkey-patched WebAssembly.instantiate.
    V8ThrowException::ThrowTypeError(
        isolate, "WebAssembly.instantiate did not return a promise.");
    return {};
  }
  return result.As<v8::Promise>();
}

// Extracts the WebAssembly.Instance from WebAssembly.instantiate()'s result
// (either `{module, instance}` for bytes or the instance itself for a Module).
v8::MaybeLocal<v8::Object> InstanceOf(v8::Local<v8::Context> context,
                                      v8::Local<v8::Value> result) {
  v8::Isolate* isolate = context->GetIsolate();
  if (!result->IsObject()) {
    return {};
  }
  v8::TryCatch try_catch(isolate);
  v8::Local<v8::Value> instance = result;
  // Check own property only so a prototype getter cannot spoof `instance`.
  v8::Local<v8::String> name = V8AtomicString(isolate, "instance");
  if (result.As<v8::Object>()->HasOwnProperty(context, name).FromMaybe(false) &&
      !result.As<v8::Object>()->Get(context, name).ToLocal(&instance)) {
    return {};
  }
  if (!instance->IsObject()) {
    return {};
  }
  return instance.As<v8::Object>();
}

// Promise fulfillment reaction: attaches the instantiated Wasm instance to
// V8WasmEnv before resolving to script.
class OnInstantiated final
    : public ThenCallable<IDLAny, OnInstantiated, IDLAny> {
 public:
  explicit OnInstantiated(CobaltWasmContext* wasm_context)
      : wasm_context_(wasm_context) {}

  ScriptValue React(ScriptState* script_state, ScriptValue result) {
    v8::Isolate* isolate = script_state->GetIsolate();
    std::string error;
    cobalt::wasm::V8WasmEnv* env = wasm_context_->env();
    v8::Local<v8::Object> instance;
    if (!env) {
      error = "the execution context is destroyed";
    } else if (!InstanceOf(script_state->GetContext(), result.V8Value())
                    .ToLocal(&instance)) {
      error = "WebAssembly.instantiate() gave no instance";
    } else if (env->Attach(instance, &error)) {
      return result;
    }
    wasm_context_->DestroyEnv();
    V8ThrowException::ThrowWasmLinkError(
        isolate, String::FromUTF8("CobaltWebAssembly.instantiate(): " + error));
    return ScriptValue();
  }

  void Trace(Visitor* visitor) const override {
    visitor->Trace(wasm_context_);
    ThenCallable<IDLAny, OnInstantiated, IDLAny>::Trace(visitor);
  }

 private:
  Member<CobaltWasmContext> wasm_context_;
};

// Promise rejection reaction: destroys the pending env and rethrows `reason`.
class OnInstantiateFailed final
    : public ThenCallable<IDLAny, OnInstantiateFailed, IDLAny> {
 public:
  explicit OnInstantiateFailed(CobaltWasmContext* wasm_context)
      : wasm_context_(wasm_context) {}

  ScriptValue React(ScriptState* script_state, ScriptValue reason) {
    wasm_context_->DestroyEnv();
    V8ThrowException::ThrowException(script_state->GetIsolate(),
                                     reason.V8Value());
    return ScriptValue();
  }

  void Trace(Visitor* visitor) const override {
    visitor->Trace(wasm_context_);
    ThenCallable<IDLAny, OnInstantiateFailed, IDLAny>::Trace(visitor);
  }

 private:
  Member<CobaltWasmContext> wasm_context_;
};

ScriptPromise<IDLAny> Instantiate(ScriptState* script_state,
                                  const ScriptValue& source,
                                  v8::Local<v8::Object> import_object,
                                  ExceptionState& exception_state) {
  v8::Isolate* isolate = script_state->GetIsolate();
  v8::Local<v8::Context> context = script_state->GetContext();
  // Propagate V8 exceptions to `exception_state` so bindings reject the
  // returned promise.
  TryRethrowScope rethrow_scope(isolate, exception_state);

  // Copy page imports before creating the env because getters may run script.
  v8::Local<v8::Object> imports;
  if (!CopyImportObject(context, import_object).ToLocal(&imports)) {
    return EmptyPromise();
  }

  CobaltWasmContext& wasm_context =
      CobaltWasmContext::From(*ExecutionContext::From(script_state));
  cobalt::wasm::V8WasmEnv* env = wasm_context.CreateEnv(script_state);
  if (!env) {
    return EmptyPromise();
  }

  v8::Local<v8::Promise> promise;
  if (!env->AddImports(imports) ||
      !CallWebAssemblyInstantiate(context, source.V8Value(), imports)
           .ToLocal(&promise)) {
    wasm_context.DestroyEnv();
    return EmptyPromise();
  }

  // Chain Attach() before returning so script only receives an attached
  // instance.
  ScriptPromise<IDLAny> result =
      ScriptPromise<IDLAny>::FromV8Promise(isolate, promise)
          .Then(script_state,
                MakeGarbageCollected<OnInstantiated>(&wasm_context),
                MakeGarbageCollected<OnInstantiateFailed>(&wasm_context));
  if (result.IsEmpty()) {
    wasm_context.DestroyEnv();
  }
  return result;
}

}  // namespace

// static
ScriptObject CobaltWebAssembly::abiVersion(ScriptState* script_state) {
  v8::Isolate* isolate = script_state->GetIsolate();
  v8::Local<v8::Name> names[] = {V8AtomicString(isolate, "major"),
                                 V8AtomicString(isolate, "minor")};
  v8::Local<v8::Value> values[] = {
      v8::Integer::NewFromUnsigned(
          isolate, cobalt::wasm::COBALT_RUNTIME_ABI_VERSION_MAJOR),
      v8::Integer::NewFromUnsigned(
          isolate, cobalt::wasm::COBALT_RUNTIME_ABI_VERSION_MINOR)};
  return ScriptObject(isolate,
                      v8::Object::New(isolate, v8::Null(isolate), names, values,
                                      std::size(names)));
}

// static
ScriptPromise<IDLString> CobaltWebAssembly::fault(ScriptState* script_state) {
  CobaltWasmContext& wasm_context =
      CobaltWasmContext::From(*ExecutionContext::From(script_state));
  v8::Local<v8::Promise::Resolver> resolver;
  if (!wasm_context.FaultResolver(script_state).ToLocal(&resolver)) {
    // V8 threw.
    return EmptyPromise();
  }
  return ScriptPromise<IDLString>::FromV8Promise(script_state->GetIsolate(),
                                                 resolver->GetPromise());
}

// static
String CobaltWebAssembly::faultMessage(ScriptState* script_state) {
  cobalt::wasm::V8WasmEnv* env =
      CobaltWasmContext::From(*ExecutionContext::From(script_state)).env();
  if (!env || !env->is_dead()) {
    return String();
  }
  return String::FromUTF8(env->fault_message());
}

// static
ScriptPromise<IDLAny> CobaltWebAssembly::instantiate(
    ScriptState* script_state,
    const ScriptValue& source,
    ExceptionState& exception_state) {
  return Instantiate(script_state, source, v8::Local<v8::Object>(),
                     exception_state);
}

// static
ScriptPromise<IDLAny> CobaltWebAssembly::instantiate(
    ScriptState* script_state,
    const ScriptValue& source,
    const ScriptObject& import_object,
    ExceptionState& exception_state) {
  return Instantiate(script_state, source,
                     import_object.V8ObjectFor(script_state), exception_state);
}

}  // namespace blink
