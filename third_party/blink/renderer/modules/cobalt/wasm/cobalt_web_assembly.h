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

#ifndef THIRD_PARTY_BLINK_RENDERER_MODULES_COBALT_WASM_COBALT_WEB_ASSEMBLY_H_
#define THIRD_PARTY_BLINK_RENDERER_MODULES_COBALT_WASM_COBALT_WEB_ASSEMBLY_H_

#include "third_party/blink/renderer/bindings/core/v8/idl_types.h"
#include "third_party/blink/renderer/bindings/core/v8/script_promise.h"
#include "third_party/blink/renderer/bindings/core/v8/script_value.h"
#include "third_party/blink/renderer/modules/modules_export.h"
#include "third_party/blink/renderer/platform/bindings/script_wrappable.h"
#include "third_party/blink/renderer/platform/wtf/text/wtf_string.h"

namespace blink {

class ExceptionState;
class ScriptState;

// Implements the CobaltWebAssembly WebIDL namespace.
class MODULES_EXPORT CobaltWebAssembly final : public ScriptWrappable {
  DEFINE_WRAPPERTYPEINFO();

 public:
  // Returns `{major, minor}` from the Cobalt Wasm runtime ABI version.
  static ScriptObject abiVersion(ScriptState* script_state);

  // Returns the promise that a fault of this thread's instance resolves, with
  // the message of the fault.
  static ScriptPromise<IDLString> fault(ScriptState* script_state);

  // Returns the message of the fault that ended this thread's instance, or a
  // null string if there is none.
  static String faultMessage(ScriptState* script_state);

  static ScriptPromise<IDLAny> instantiate(ScriptState* script_state,
                                           const ScriptValue& source,
                                           ExceptionState& exception_state);
  static ScriptPromise<IDLAny> instantiate(ScriptState* script_state,
                                           const ScriptValue& source,
                                           const ScriptObject& import_object,
                                           ExceptionState& exception_state);

 private:
  CobaltWebAssembly() = default;
};

}  // namespace blink

#endif  // THIRD_PARTY_BLINK_RENDERER_MODULES_COBALT_WASM_COBALT_WEB_ASSEMBLY_H_
