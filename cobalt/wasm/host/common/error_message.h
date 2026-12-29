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

#ifndef COBALT_WASM_HOST_COMMON_ERROR_MESSAGE_H_
#define COBALT_WASM_HOST_COMMON_ERROR_MESSAGE_H_

#include <string_view>

#include "base/check.h"
#include "base/containers/span.h"
#include "base/strings/string_util.h"
#include "cobalt/wasm/gen/host/runtime_host.h"

namespace cobalt::wasm {

// Writes `message` into `error_message` as the IDL type ErrorMessage asks:
// UTF-8 text that ends with a 0 byte, cut at a character boundary to fit. An
// empty `message` writes the empty string.
inline void WriteErrorMessage(std::string_view message,
                              CobaltRuntimeErrorMessage* error_message) {
  DCHECK(error_message);
  const std::string_view text =
      base::TruncateUTF8ToByteSize(message, error_message->size() - 1);
  base::span(*error_message)
      .first(text.size())
      .copy_from(base::as_byte_span(text));
  (*error_message)[text.size()] = 0;
}

}  // namespace cobalt::wasm

#endif  // COBALT_WASM_HOST_COMMON_ERROR_MESSAGE_H_
