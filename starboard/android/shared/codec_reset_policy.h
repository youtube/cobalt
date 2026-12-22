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

#ifndef STARBOARD_ANDROID_SHARED_CODEC_RESET_POLICY_H_
#define STARBOARD_ANDROID_SHARED_CODEC_RESET_POLICY_H_

namespace starboard {

// Controls how an Android MediaCodec decoder resets its underlying codec
// instance during a seek or teardown.
enum class CodecResetStrategy {
  kTeardownAndRecreate,
  kFlushInPlace,
};

// Resolved reset behavior for a MediaCodec decoder across seek and teardown
// resets.
//
// Lifetime & Ownership: Plain immutable value object constructed by
// PlayerComponentsFactory and copied into decoder configuration structs.
//
// Threading: Value type; safe to read concurrently once constructed.
struct CodecResetPolicy {
  CodecResetStrategy on_seek = CodecResetStrategy::kTeardownAndRecreate;
  CodecResetStrategy on_teardown = CodecResetStrategy::kTeardownAndRecreate;
};

}  // namespace starboard

#endif  // STARBOARD_ANDROID_SHARED_CODEC_RESET_POLICY_H_
