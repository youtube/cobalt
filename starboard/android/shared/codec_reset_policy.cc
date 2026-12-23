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

#include "starboard/android/shared/codec_reset_policy.h"

#include <sstream>
#include <string>
#include <vector>

namespace starboard {
namespace {

constexpr int kAndroidApiLevelU = 34;

std::string JoinReasons(const std::vector<const char*>& reasons) {
  if (reasons.empty()) {
    return "default";
  }
  std::ostringstream oss;
  for (size_t i = 0; i < reasons.size(); ++i) {
    if (i > 0) {
      oss << ",";
    }
    oss << reasons[i];
  }
  return oss.str();
}

}  // namespace

const char* ToString(CodecResetStrategy strategy) {
  switch (strategy) {
    case CodecResetStrategy::kTeardownAndRecreate:
      return "teardown_and_recreate";
    case CodecResetStrategy::kFlushInPlace:
      return "flush_in_place";
  }
  return "unknown";
}

CodecResetPolicy ResolveCodecResetPolicy(const CodecResetInputs& inputs) {
  // A secure codec can keep its surface connected while it releases, so a
  // codec recreated right away on the same surface fails to configure.
  const bool enable_flush_during_seek =
      inputs.require_secured_decoder || inputs.api_level >= kAndroidApiLevelU ||
      inputs.force_flush_decoder_during_reset_sf ||
      inputs.enable_flush_during_seek_ef ||
      inputs.enable_flush_during_seek_mime;
  const bool apply_pre_android_u_delays = inputs.api_level < kAndroidApiLevelU;

  return CodecResetPolicy{
      /*on_seek=*/enable_flush_during_seek
          ? CodecResetStrategy::kFlushInPlace
          : CodecResetStrategy::kTeardownAndRecreate,
      /*on_teardown=*/
      (enable_flush_during_seek && !inputs.skip_flush_on_teardown_ef)
          ? CodecResetStrategy::kFlushInPlace
          : CodecResetStrategy::kTeardownAndRecreate,
      /*reset_delay_usec=*/
      apply_pre_android_u_delays ? inputs.raw_reset_delay_usec : 0,
      /*flush_delay_usec=*/
      apply_pre_android_u_delays ? inputs.raw_flush_delay_usec : 0,
  };
}

std::string FormatCodecResetPolicyExplainPlan(const CodecResetInputs& inputs,
                                              const CodecResetPolicy& policy) {
  std::vector<const char*> seek_reasons;
  if (inputs.require_secured_decoder) {
    seek_reasons.push_back("secure_decoder");
  }
  if (inputs.api_level >= kAndroidApiLevelU) {
    seek_reasons.push_back("api>=34");
  }
  if (inputs.force_flush_decoder_during_reset_sf) {
    seek_reasons.push_back("sf");
  }
  if (inputs.enable_flush_during_seek_ef) {
    seek_reasons.push_back("ef");
  }
  if (inputs.enable_flush_during_seek_mime) {
    seek_reasons.push_back("mime");
  }

  std::ostringstream oss;
  oss << "CodecResetPolicy{on_seek=" << ToString(policy.on_seek) << "("
      << JoinReasons(seek_reasons)
      << "), on_teardown=" << ToString(policy.on_teardown);
  if (policy.on_seek == CodecResetStrategy::kFlushInPlace &&
      policy.on_teardown == CodecResetStrategy::kTeardownAndRecreate &&
      inputs.skip_flush_on_teardown_ef) {
    oss << "(skip_flush_on_teardown_ef)";
  }
  oss << ", reset_delay_usec=" << policy.reset_delay_usec;
  if (inputs.api_level >= kAndroidApiLevelU &&
      inputs.raw_reset_delay_usec > 0) {
    oss << "(clamped_api>=34)";
  }
  oss << ", flush_delay_usec=" << policy.flush_delay_usec;
  if (inputs.api_level >= kAndroidApiLevelU &&
      inputs.raw_flush_delay_usec > 0) {
    oss << "(clamped_api>=34)";
  }
  oss << ", api_level=" << inputs.api_level << "}";
  return oss.str();
}

}  // namespace starboard
