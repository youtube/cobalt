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
#include "base/strings/stringprintf.h"
#include "cobalt/wasm/gen/host/runtime_host.h"
#include "cobalt/wasm/gen/host/runtime_raw.h"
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

// Tracks whether a V8WasmEnv exists on this thread, including faulted ones
// (unlike WasmEnv::Current(), which clears on Fault()).
constinit thread_local bool thread_has_env = false;

v8::Local<v8::String> ToV8String(v8::Isolate* isolate, const char* text) {
  return v8::String::NewFromUtf8(isolate, text).ToLocalChecked();
}

// Extracts the V8 message string without invoking script (unlike converting
// the thrown exception object itself to string).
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
    return nullptr;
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
      // Imports are grouped by namespace in the table; use a null-prototype
      // object so lookups only see bound imports.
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
    // Omit signature and accept any receiver so V8 dispatches `import.fast`
    // directly from Wasm. Env lookup happens via WasmEnv::ForImport().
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
  instance_.Reset(isolate_, instance);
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
  v8::Local<v8::Value> memory;
  if (!exports->Get(context, ToV8String(isolate_, "memory")).ToLocal(&memory) ||
      !memory->IsWasmMemoryObject()) {
    *error = "the instance does not export its memory";
    return false;
  }
  v8::Local<v8::WasmMemoryObject> memory_object =
      memory.As<v8::WasmMemoryObject>();
  // Reject shared memory because host code reads guest memory in place without
  // synchronization, which would be vulnerable to concurrent writes.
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
    // Fixed-size memory never relocates; hold its BackingStore directly.
    memory_store_ = buffer->GetBackingStore();
  }
  // The version first: a module of another version may lack other exports.
  constexpr size_t kAbiVersion =
      static_cast<size_t>(V8Export::cobalt_runtime_abi_version);
  if (!AttachExport(exports, kAbiVersion)) {
    *error = base::StringPrintf(
        "the module does not tell its ABI version, and the host needs the "
        "Cobalt Wasm ABI %u.%u",
        COBALT_RUNTIME_ABI_VERSION_MAJOR, COBALT_RUNTIME_ABI_VERSION_MINOR);
    return false;
  }
  if (!CheckAbiVersion(error)) {
    return false;
  }
  for (size_t i = 0; i < kV8ExportNames.size(); ++i) {
    if (i != kAbiVersion && !AttachExport(exports, i)) {
      *error = std::string("the instance does not export ") + kV8ExportNames[i];
      return false;
    }
  }
  return true;
}

bool V8WasmEnv::AttachExport(v8::Local<v8::Object> exports, size_t index) {
  v8::Local<v8::Value> function;
  if (!exports
           ->Get(context_.Get(isolate_),
                 ToV8String(isolate_, kV8ExportNames[index]))
           .ToLocal(&function) ||
      !function->IsFunction()) {
    return false;
  }
  exports_[index].Reset(isolate_, function.As<v8::Function>());
  return true;
}

bool V8WasmEnv::CheckAbiVersion(std::string* error) {
  constexpr uint32_t kHostVersion =
      COBALT_RUNTIME_ABI_VERSION_MAJOR << 16 | COBALT_RUNTIME_ABI_VERSION_MINOR;
  // The start function of the module can have faulted the instance already, and
  // the call can.
  const WasmEnvPtr env = GetWeakPtr();
  const uint32_t guest_version =
      env ? raw::cobalt_runtime_abi_version(*this) : 0;
  if (!env) {
    *error = "the instance faulted before it told its ABI version";
    return false;
  }
  if (guest_version != kHostVersion) {
    *error = base::StringPrintf(
        "the module is built for the Cobalt Wasm ABI %u.%u, and the host has "
        "%u.%u",
        guest_version >> 16, guest_version & 0xFFFF,
        COBALT_RUNTIME_ABI_VERSION_MAJOR, COBALT_RUNTIME_ABI_VERSION_MINOR);
    return false;
  }
  return true;
}

WasmEnv::GuestMemory V8WasmEnv::GetGuestMemory() {
  if (memory_object_.IsEmpty()) {
    return {};
  }
  if (memory_store_) {
    // SAFETY: `memory_store_` owns ByteLength() bytes at Data().
    return {.bytes = UNSAFE_BUFFERS(base::span<uint8_t>(
                static_cast<uint8_t*>(memory_store_->Data()),
                memory_store_->ByteLength())),
            .is_fixed = true};
  }
  // Growable memory may relocate on guest execution; query V8 without
  // allocating on the V8 heap or running script (safe on the fast call path).
  v8::HandleScope handle_scope(isolate_);
  v8::Local<v8::ArrayBuffer> buffer = memory_object_.Get(isolate_)->Buffer();
  // SAFETY: `buffer` holds ByteLength() bytes at Data() until guest code runs.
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
  DCHECK(!function_.IsEmpty());
}

V8WasmEnv::ExportCall::~ExportCall() = default;

v8::MaybeLocal<v8::Value> V8WasmEnv::ExportCall::Call(
    base::span<v8::Local<v8::Value>> args) {
  // Suppress microtasks so only guest Wasm code and host imports run here.
  v8::MicrotasksScope no_microtasks(context_,
                                    v8::MicrotasksScope::kDoNotRunMicrotasks);
  v8::TryCatch try_catch(isolate_);
  v8::MaybeLocal<v8::Value> result =
      function_->Call(isolate_, context_, v8::Undefined(isolate_),
                      static_cast<int>(args.size()), args.data());
  if (try_catch.HasCaught()) {
    if (env_) {
      V8WasmEnv& env = static_cast<V8WasmEnv&>(*env_);
      env.trap_message_ = ExceptionText(isolate_, try_catch);
      env.Fault();
    }
    return {};
  }
  return result;
}

void V8WasmEnv::ExportCall::WrongResult() {
  V8WasmEnv& env = static_cast<V8WasmEnv&>(*env_);
  env.trap_message_ =
      "an export returned a value of another type than the IDL files give it";
  env.Fault();
}

void V8WasmEnv::ExportCall::Run(base::span<v8::Local<v8::Value>> args) {
  Call(args);
}

uint32_t V8WasmEnv::ExportCall::RunI32(base::span<v8::Local<v8::Value>> args) {
  v8::Local<v8::Value> value;
  uint32_t result = 0;
  if (Call(args).ToLocal(&value) && env_ && !ResultFromV8(value, &result)) {
    WrongResult();
  }
  return result;
}

uint64_t V8WasmEnv::ExportCall::RunI64(base::span<v8::Local<v8::Value>> args) {
  v8::Local<v8::Value> value;
  uint64_t result = 0;
  if (Call(args).ToLocal(&value) && env_ && !ResultFromV8(value, &result)) {
    WrongResult();
  }
  return result;
}

float V8WasmEnv::ExportCall::RunF32(base::span<v8::Local<v8::Value>> args) {
  v8::Local<v8::Value> value;
  float result = 0;
  if (Call(args).ToLocal(&value) && env_ && !ResultFromV8(value, &result)) {
    WrongResult();
  }
  return result;
}

double V8WasmEnv::ExportCall::RunF64(base::span<v8::Local<v8::Value>> args) {
  v8::Local<v8::Value> value;
  double result = 0;
  if (Call(args).ToLocal(&value) && env_ && !ResultFromV8(value, &result)) {
    WrongResult();
  }
  return result;
}

}  // namespace cobalt::wasm
