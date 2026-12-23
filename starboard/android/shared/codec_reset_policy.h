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

#include <cstdint>
#include <string>

namespace starboard {

// Controls how an Android MediaCodec decoder resets its underlying codec
// instance during a seek or teardown.
enum class CodecResetStrategy {
  kTeardownAndRecreate,
  kFlushInPlace,
};

const char* ToString(CodecResetStrategy strategy);

// Plain-value inputs gathered by PlayerComponentsFactory to resolve the
// playback's CodecResetPolicy without touching JNI or global feature state.
//
// Lifetime & Ownership: Stack-allocated value object passed by const reference
// to ResolveCodecResetPolicy() and FormatCodecResetPolicyExplainPlan().
//
// Threading: Value type; safe to read concurrently once constructed.
struct CodecResetInputs {
  int api_level = 0;
  bool require_secured_decoder = false;
  bool force_flush_decoder_during_reset_sf = false;
  bool enable_flush_during_seek_ef = false;
  bool enable_flush_during_seek_mime = false;
  bool skip_flush_on_teardown_ef = false;
  int64_t raw_reset_delay_usec = 0;
  int64_t raw_flush_delay_usec = 0;
};

// Resolved reset behavior and pre-API-34 delays for a MediaCodec decoder
// across seek and teardown resets.
//
// Lifetime & Ownership: Plain immutable value object constructed by
// ResolveCodecResetPolicy() and copied into decoder configuration structs.
//
// Threading: Value type; safe to read concurrently once constructed.
struct CodecResetPolicy {
  CodecResetStrategy on_seek = CodecResetStrategy::kTeardownAndRecreate;
  CodecResetStrategy on_teardown = CodecResetStrategy::kTeardownAndRecreate;
  int64_t reset_delay_usec = 0;
  int64_t flush_delay_usec = 0;
};

// Resolves the codec reset policy from |inputs|, preserving legacy precedence
// and pre-API-34 delay clamping rules.
CodecResetPolicy ResolveCodecResetPolicy(const CodecResetInputs& inputs);

// Formats a single-line summary of |policy| and which inputs enabled,
// suppressed, or clamped each field.
std::string FormatCodecResetPolicyExplainPlan(const CodecResetInputs& inputs,
                                              const CodecResetPolicy& policy);

}  // namespace starboard

#endif  // STARBOARD_ANDROID_SHARED_CODEC_RESET_POLICY_H_
