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

#include "cobalt/wasm/v8/v8_wasm_env.h"

#include <string_view>
#include <utility>

#include "base/check.h"
#include "base/compiler_specific.h"
#include "cobalt/wasm/v8/v8_wasm_values.h"
#include "v8/include/v8-array-buffer.h"
#include "v8/include/v8-exception.h"
#include "v8/include/v8-microtask-queue.h"
#include "v8/include/v8-object.h"
#include "v8/include/v8-primitive.h"
#include "v8/include/v8-template.h"
#include "v8/include/v8-value.h"
#include "v8/include/v8-wasm.h"

namespace cobalt::wasm {

namespace {

// Whether this thread has an env: one that exists, also if its instance is
// dead. A thread has one at a time (Create). WasmEnv::Current() does not
// tell: it is null for an env whose instance is dead.
constinit thread_local bool thread_has_env = false;

v8::Local<v8::String> ToV8String(v8::Isolate* isolate, const char* text) {
  return v8::String::NewFromUtf8(isolate, text).ToLocalChecked();
}

// The text of the exception that `try_catch` has caught. It is the text of
// the message that V8 made when the exception was thrown: reading it runs no
// script. Turning the exception itself into text would.
std::string ExceptionText(v8::Isolate* isolate, const v8::TryCatch& try_catch) {
  v8::Local<v8::Message> message = try_catch.Message();
  if (message.IsEmpty()) {
    return "unknown error";
  }
  v8::String::Utf8Value text(isolate, message->Get());
  return *text ? std::string(*text, text.length()) : "unknown error";
}

}  // namespace

// static
std::unique_ptr<V8WasmEnv> V8WasmEnv::Create(
    v8::Local<v8::Context> context,
    scoped_refptr<base::SingleThreadTaskRunner> task_runner) {
  if (thread_has_env) {
    return nullptr;  // A thread has one env at a time.
  }
  return std::unique_ptr<V8WasmEnv>(
      new V8WasmEnv(context, std::move(task_runner)));
}

bool V8WasmEnv::AddImports(v8::Local<v8::Object> import_object) {
  v8::Local<v8::Context> context = context_.Get(isolate_);
  std::string_view current_namespace;
  v8::Local<v8::Object> namespace_object;
  for (const V8Import& import : GetV8Imports()) {
    if (namespace_object.IsEmpty() ||
        current_namespace != import.wasm_namespace) {
      // A new object for the namespace: the imports of one namespace are in
      // a row in the table. It has no prototype: a lookup finds only what
      // is put here.
      current_namespace = import.wasm_namespace;
      namespace_object =
          v8::Object::New(isolate_, v8::Null(isolate_), nullptr, nullptr, 0);
      if (import_object
              ->CreateDataProperty(context,
                                   ToV8String(isolate_, import.wasm_namespace),
                                   namespace_object)
              .IsNothing()) {
        return false;
      }
    }
    // The function has no signature and accepts any receiver: only then
    // does V8 call `fast` straight from the guest's code. It has no data: it
    // finds its env through the thread (WasmEnv::ForImport).
    v8::Local<v8::FunctionTemplate> function_template =
        v8::FunctionTemplate::New(
            isolate_, import.slow, v8::Local<v8::Value>(),
            v8::Local<v8::Signature>(),
            static_cast<int>(import.fast.ArgumentCount()) - 1,
            v8::ConstructorBehavior::kThrow, v8::SideEffectType::kHasSideEffect,
            &import.fast);
    function_template->SetAcceptAnyReceiver(true);
    v8::Local<v8::Function> function;
    if (!function_template->GetFunction(context).ToLocal(&function) ||
        namespace_object
            ->CreateDataProperty(context, ToV8String(isolate_, import.name),
                                 function)
            .IsNothing()) {
      return false;
    }
  }
  return true;
}

bool V8WasmEnv::Attach(v8::Local<v8::Object> instance, std::string* error) {
  v8::TryCatch try_catch(isolate_);
  v8::Local<v8::Value> exports;
  if (!instance->Get(context_.Get(isolate_), ToV8String(isolate_, "exports"))
           .ToLocal(&exports) ||
      !exports->IsObject()) {
    *error = "the instance has no exports";
    return false;
  }
  if (!AttachExports(exports.As<v8::Object>(), error)) {
    return false;
  }
  // The env keeps the instance alive from now on, until it is destroyed.
  instance_.Reset(isolate_, instance);
  // The instance is ready: from now on the guest may call its imports
  // (R14.7), and the host can call the exports.
  return true;
}

V8WasmEnv::V8WasmEnv(v8::Local<v8::Context> context,
                     scoped_refptr<base::SingleThreadTaskRunner> task_runner)
    : WasmEnv(std::move(task_runner)),
      isolate_(v8::Isolate::GetCurrent()),
      context_(isolate_, context) {
  DCHECK(!thread_has_env);
  thread_has_env = true;
}

V8WasmEnv::~V8WasmEnv() {
  DCHECK(thread_has_env);
  thread_has_env = false;
}

bool V8WasmEnv::AttachExports(v8::Local<v8::Object> exports,
                              std::string* error) {
  v8::Local<v8::Context> context = context_.Get(isolate_);
  // Instantiation fails if the memory or an export of the IDL files is
  // missing (R14.6). The Wasm types of the exports are not checked here.
  v8::Local<v8::Value> memory;
  if (!exports->Get(context, ToV8String(isolate_, "memory")).ToLocal(&memory) ||
      !memory->IsWasmMemoryObject()) {
    *error = "the instance does not export its memory";
    return false;
  }
  v8::Local<v8::WasmMemoryObject> memory_object =
      memory.As<v8::WasmMemoryObject>();
  // The memory is not shared, and not larger than R14.1 allows. Host code
  // reads the guest's data in place: with a shared memory, another thread
  // could change it between a check and a use.
  v8::Local<v8::ArrayBuffer> buffer = memory_object->Buffer();
  if (buffer->IsSharedArrayBuffer()) {
    *error = "the memory of the instance is shared";
    return false;
  }
  if (buffer->ByteLength() > kMaxGuestMemorySize) {
    *error = "the memory of the instance is 2 GiB or larger";
    return false;
  }
  memory_object_.Reset(isolate_, memory_object);
  if (memory_object->IsAtMaximum()) {
    // The memory can't grow, so it never moves: its place is good for the
    // life of the env. `memory_store_` keeps the bytes alive.
    memory_store_ = buffer->GetBackingStore();
  }
  for (size_t i = 0; i < kV8ExportNames.size(); ++i) {
    v8::Local<v8::Value> function;
    if (!exports->Get(context, ToV8String(isolate_, kV8ExportNames[i]))
             .ToLocal(&function) ||
        !function->IsFunction()) {
      *error = std::string("the instance does not export ") + kV8ExportNames[i];
      return false;
    }
    exports_[i].Reset(isolate_, function.As<v8::Function>());
  }
  return true;
}

WasmEnv::GuestMemory V8WasmEnv::GetGuestMemory() {
  if (memory_object_.IsEmpty()) {
    return {};  // Not attached: the env has no memory yet.
  }
  if (memory_store_) {
    // A memory that can't grow: it is where it was when it was attached.
    // SAFETY: the backing store holds ByteLength() bytes at Data().
    return {.bytes = UNSAFE_BUFFERS(base::span<uint8_t>(
                static_cast<uint8_t*>(memory_store_->Data()),
                memory_store_->ByteLength())),
            .is_fixed = true};
  }
  // The memory can grow, and move, whenever guest code runs: V8 tells where
  // it is now. This creates handles. It allocates nothing in V8's heap and
  // runs no script, so a fast function may do it.
  v8::HandleScope handle_scope(isolate_);
  v8::Local<v8::ArrayBuffer> buffer = memory_object_.Get(isolate_)->Buffer();
  // SAFETY: the buffer holds ByteLength() bytes at Data(). They stay there
  // until guest code runs again.
  return {.bytes = UNSAFE_BUFFERS(base::span<uint8_t>(
              static_cast<uint8_t*>(buffer->Data()), buffer->ByteLength())),
          .is_fixed = false};
}

V8WasmEnv::ExportCall::ExportCall(WasmEnv& env, V8Export index)
    : env_(env.GetWeakPtr()),
      isolate_(static_cast<V8WasmEnv&>(env).isolate_),
      handle_scope_(isolate_),
      context_(static_cast<V8WasmEnv&>(env).context_.Get(isolate_)),
      context_scope_(context_),
      function_(
          static_cast<V8WasmEnv&>(env).exports_[static_cast<size_t>(index)].Get(
              isolate_)) {
  DCHECK(env_);
  // The function is there once the exports are attached.
  DCHECK(!function_.IsEmpty());
}

V8WasmEnv::ExportCall::~ExportCall() = default;

v8::MaybeLocal<v8::Value> V8WasmEnv::ExportCall::Call(
    base::span<v8::Local<v8::Value>> args) {
  // The binding runs no script in this function, and lets no microtask of a
  // script run: only the guest's code runs, and the imports that it calls.
  v8::MicrotasksScope no_microtasks(context_,
                                    v8::MicrotasksScope::kDoNotRunMicrotasks);
  v8::TryCatch try_catch(isolate_);
  v8::MaybeLocal<v8::Value> result =
      function_->Call(isolate_, context_, v8::Undefined(isolate_),
                      static_cast<int>(args.size()), args.data());
  if (try_catch.HasCaught()) {
    // The guest trapped, or V8 could not convert an argument to the type
    // that the guest module has for it. Either is a fault. The env is looked
    // for only here: the instance can be dead or gone already, if a call
    // that the guest made was a fault, or the env was destroyed.
    if (env_) {
      V8WasmEnv& env = static_cast<V8WasmEnv&>(*env_);
      env.trap_message_ = ExceptionText(isolate_, try_catch);
      env.Fault();
    }
    return {};
  }
  // The guest returned. The instance can be dead or gone all the same: a
  // fault in an import does not throw. This function does not look: a caller
  // that uses the value, or the env, does.
  return result;
}

void V8WasmEnv::ExportCall::WrongResult() {
  V8WasmEnv& env = static_cast<V8WasmEnv&>(*env_);
  env.trap_message_ =
      "an export returned a value of another type than the IDL files give it";
  env.Fault();
}

void V8WasmEnv::ExportCall::Run(base::span<v8::Local<v8::Value>> args) {
  // An export with no result: what the guest returned is not looked at.
  Call(args);
}

uint32_t V8WasmEnv::ExportCall::RunI32(base::span<v8::Local<v8::Value>> args) {
  v8::Local<v8::Value> value;
  uint32_t result = 0;
  // The zero value if the instance is dead or gone after the call (R15.3):
  // Call() has not looked.
  if (Call(args).ToLocal(&value) && env_ && !ResultFromV8(value, &result)) {
    WrongResult();
  }
  return result;
}

uint64_t V8WasmEnv::ExportCall::RunI64(base::span<v8::Local<v8::Value>> args) {
  v8::Local<v8::Value> value;
  uint64_t result = 0;
  // As in RunI32().
  if (Call(args).ToLocal(&value) && env_ && !ResultFromV8(value, &result)) {
    WrongResult();
  }
  return result;
}

float V8WasmEnv::ExportCall::RunF32(base::span<v8::Local<v8::Value>> args) {
  v8::Local<v8::Value> value;
  float result = 0;
  // As in RunI32().
  if (Call(args).ToLocal(&value) && env_ && !ResultFromV8(value, &result)) {
    WrongResult();
  }
  return result;
}

double V8WasmEnv::ExportCall::RunF64(base::span<v8::Local<v8::Value>> args) {
  v8::Local<v8::Value> value;
  double result = 0;
  // As in RunI32().
  if (Call(args).ToLocal(&value) && env_ && !ResultFromV8(value, &result)) {
    WrongResult();
  }
  return result;
}

}  // namespace cobalt::wasm
