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

#ifndef COBALT_WASM_V8_V8_WASM_VALUES_H_
#define COBALT_WASM_V8_V8_WASM_VALUES_H_

#include <stdint.h>

#include "v8/include/v8-context.h"
#include "v8/include/v8-function-callback.h"
#include "v8/include/v8-isolate.h"
#include "v8/include/v8-local-handle.h"
#include "v8/include/v8-primitive.h"
#include "v8/include/v8-value.h"

// How a Wasm value crosses between a raw function (R16.27 of
// cobalt/wasm/cobalt_wasm_idl_spec.md) and V8, where V8 handles it as a
// JavaScript value: an i32 as a Number, an i64 as a BigInt, an f32 and an f64
// as a Number. Hand-written, for the generated binding.

namespace cobalt::wasm {

// An argument of an import, in the slow function. Returns false if the
// conversion throws: only for a value that does not come from Wasm.
inline bool ArgFromV8(v8::Local<v8::Context> context,
                      v8::Local<v8::Value> value,
                      uint32_t* out) {
  return value->Uint32Value(context).To(out);
}

inline bool ArgFromV8(v8::Local<v8::Context> context,
                      v8::Local<v8::Value> value,
                      uint64_t* out) {
  v8::Local<v8::BigInt> big_int;
  if (!value->ToBigInt(context).ToLocal(&big_int)) {
    return false;
  }
  *out = big_int->Uint64Value();
  return true;
}

inline bool ArgFromV8(v8::Local<v8::Context> context,
                      v8::Local<v8::Value> value,
                      float* out) {
  double number;
  if (!value->NumberValue(context).To(&number)) {
    return false;
  }
  *out = static_cast<float>(number);
  return true;
}

inline bool ArgFromV8(v8::Local<v8::Context> context,
                      v8::Local<v8::Value> value,
                      double* out) {
  return value->NumberValue(context).To(out);
}

// An argument of an export.
inline v8::Local<v8::Value> ArgToV8(v8::Isolate* isolate, uint32_t value) {
  return v8::Integer::NewFromUnsigned(isolate, value);
}

inline v8::Local<v8::Value> ArgToV8(v8::Isolate* isolate, uint64_t value) {
  return v8::BigInt::NewFromUnsigned(isolate, value);
}

inline v8::Local<v8::Value> ArgToV8(v8::Isolate* isolate, float value) {
  return v8::Number::New(isolate, value);
}

inline v8::Local<v8::Value> ArgToV8(v8::Isolate* isolate, double value) {
  return v8::Number::New(isolate, value);
}

// The result of an import, in the slow function.
inline void SetResult(const v8::FunctionCallbackInfo<v8::Value>& info,
                      uint32_t value) {
  info.GetReturnValue().Set(value);
}

inline void SetResult(const v8::FunctionCallbackInfo<v8::Value>& info,
                      uint64_t value) {
  info.GetReturnValue().Set(
      v8::BigInt::NewFromUnsigned(info.GetIsolate(), value));
}

inline void SetResult(const v8::FunctionCallbackInfo<v8::Value>& info,
                      float value) {
  info.GetReturnValue().Set(static_cast<double>(value));
}

inline void SetResult(const v8::FunctionCallbackInfo<v8::Value>& info,
                      double value) {
  info.GetReturnValue().Set(value);
}

// The result of an export. Returns false, and leaves `*out` as it is, if the
// value is not of the kind that the Wasm type has in JavaScript: the guest
// module then has another type for the export than the IDL files give it
// (R14.4), which nothing has checked before (R14.6).
inline bool ResultFromV8(v8::Local<v8::Value> value, uint32_t* out) {
  if (!value->IsInt32()) {
    return false;
  }
  *out = static_cast<uint32_t>(value.As<v8::Int32>()->Value());
  return true;
}

inline bool ResultFromV8(v8::Local<v8::Value> value, uint64_t* out) {
  if (!value->IsBigInt()) {
    return false;
  }
  *out = value.As<v8::BigInt>()->Uint64Value();
  return true;
}

inline bool ResultFromV8(v8::Local<v8::Value> value, float* out) {
  if (!value->IsNumber()) {
    return false;
  }
  *out = static_cast<float>(value.As<v8::Number>()->Value());
  return true;
}

inline bool ResultFromV8(v8::Local<v8::Value> value, double* out) {
  if (!value->IsNumber()) {
    return false;
  }
  *out = value.As<v8::Number>()->Value();
  return true;
}

}  // namespace cobalt::wasm

#endif  // COBALT_WASM_V8_V8_WASM_VALUES_H_
