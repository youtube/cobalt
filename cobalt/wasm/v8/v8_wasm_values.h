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

// Conversions between Wasm ABI scalar types and V8 JavaScript values (i32/f32/
// f64 as Number, i64 as BigInt), used by the generated V8 bindings.

namespace cobalt::wasm {

// Converts a slow-path import argument from V8. Returns false if conversion
// throws (only possible for non-Wasm callers).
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

// Converts an export argument to V8.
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

// Sets the return value of a slow-path import.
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

// Extracts an export return value, validating its JS type against the expected
// Wasm type (export signatures are not checked at attach time). Leaves `*out`
// unchanged and returns false on mismatch.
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
