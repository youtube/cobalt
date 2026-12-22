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

#include <cstdint>
#include <string>

#include "testing/gmock/include/gmock/gmock.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace starboard {
namespace {

using ::testing::HasSubstr;

TEST(CodecResetPolicyTest, Exhaustive192CombinationsMatchLegacyRules) {
  constexpr int kApiLevels[] = {33, 34, 35};
  constexpr int64_t kRawResetDelayUsec = 25'000;
  constexpr int64_t kRawFlushDelayUsec = 15'000;

  int total_cases = 0;
  for (int api_level : kApiLevels) {
    for (bool require_secured_decoder : {false, true}) {
      for (bool force_flush_sf : {false, true}) {
        for (bool enable_flush_ef : {false, true}) {
          for (bool enable_flush_mime : {false, true}) {
            for (bool skip_flush_on_teardown_ef : {false, true}) {
              for (bool nonzero_delays : {false, true}) {
                ++total_cases;
                CodecResetInputs inputs;
                inputs.api_level = api_level;
                inputs.require_secured_decoder = require_secured_decoder;
                inputs.force_flush_decoder_during_reset_sf = force_flush_sf;
                inputs.enable_flush_during_seek_ef = enable_flush_ef;
                inputs.enable_flush_during_seek_mime = enable_flush_mime;
                inputs.skip_flush_on_teardown_ef = skip_flush_on_teardown_ef;
                inputs.raw_reset_delay_usec =
                    nonzero_delays ? kRawResetDelayUsec : 0;
                inputs.raw_flush_delay_usec =
                    nonzero_delays ? kRawFlushDelayUsec : 0;

                SCOPED_TRACE(::testing::Message()
                             << "api=" << api_level
                             << " secure=" << require_secured_decoder << " sf="
                             << force_flush_sf << " ef=" << enable_flush_ef
                             << " mime=" << enable_flush_mime
                             << " skip_teardown=" << skip_flush_on_teardown_ef
                             << " nonzero_delays=" << nonzero_delays);

                const CodecResetPolicy policy = ResolveCodecResetPolicy(inputs);

                const bool expected_flush =
                    require_secured_decoder || api_level >= 34 ||
                    force_flush_sf || enable_flush_ef || enable_flush_mime;
                const CodecResetStrategy expected_on_seek =
                    expected_flush ? CodecResetStrategy::kFlushInPlace
                                   : CodecResetStrategy::kTeardownAndRecreate;
                const CodecResetStrategy expected_on_teardown =
                    (expected_flush && !skip_flush_on_teardown_ef)
                        ? CodecResetStrategy::kFlushInPlace
                        : CodecResetStrategy::kTeardownAndRecreate;
                const int64_t expected_reset_delay =
                    (api_level < 34 && nonzero_delays) ? kRawResetDelayUsec : 0;
                const int64_t expected_flush_delay =
                    (api_level < 34 && nonzero_delays) ? kRawFlushDelayUsec : 0;

                EXPECT_EQ(policy.on_seek, expected_on_seek);
                EXPECT_EQ(policy.on_teardown, expected_on_teardown);
                EXPECT_EQ(policy.reset_delay_usec, expected_reset_delay);
                EXPECT_EQ(policy.flush_delay_usec, expected_flush_delay);
              }
            }
          }
        }
      }
    }
  }
  EXPECT_EQ(total_cases, 192);
}

TEST(CodecResetPolicyTest, IndependentResetAndFlushDelaysClampedAtApi34) {
  CodecResetInputs reset_only_pre34;
  reset_only_pre34.api_level = 33;
  reset_only_pre34.raw_reset_delay_usec = 12'000;
  reset_only_pre34.raw_flush_delay_usec = 0;
  CodecResetPolicy policy = ResolveCodecResetPolicy(reset_only_pre34);
  EXPECT_EQ(policy.reset_delay_usec, 12'000);
  EXPECT_EQ(policy.flush_delay_usec, 0);

  CodecResetInputs flush_only_pre34;
  flush_only_pre34.api_level = 33;
  flush_only_pre34.raw_reset_delay_usec = 0;
  flush_only_pre34.raw_flush_delay_usec = 34'000;
  policy = ResolveCodecResetPolicy(flush_only_pre34);
  EXPECT_EQ(policy.reset_delay_usec, 0);
  EXPECT_EQ(policy.flush_delay_usec, 34'000);

  CodecResetInputs both_at_api34 = reset_only_pre34;
  both_at_api34.api_level = 34;
  both_at_api34.raw_flush_delay_usec = 34'000;
  policy = ResolveCodecResetPolicy(both_at_api34);
  EXPECT_EQ(policy.reset_delay_usec, 0);
  EXPECT_EQ(policy.flush_delay_usec, 0);
}

TEST(CodecResetPolicyTest, FormatExplainPlanReportsSourcesSuppressionAndClamp) {
  CodecResetInputs default_pre34;
  default_pre34.api_level = 33;
  const CodecResetPolicy default_policy =
      ResolveCodecResetPolicy(default_pre34);
  const std::string default_plan =
      FormatCodecResetPolicyExplainPlan(default_pre34, default_policy);
  EXPECT_THAT(default_plan,
              HasSubstr("on_seek=teardown_and_recreate(default)"));
  EXPECT_THAT(default_plan, HasSubstr("on_teardown=teardown_and_recreate"));
  EXPECT_THAT(default_plan, HasSubstr("api_level=33"));

  CodecResetInputs complex_api34;
  complex_api34.api_level = 34;
  complex_api34.require_secured_decoder = true;
  complex_api34.enable_flush_during_seek_ef = true;
  complex_api34.skip_flush_on_teardown_ef = true;
  complex_api34.raw_reset_delay_usec = 10'000;
  complex_api34.raw_flush_delay_usec = 20'000;
  const CodecResetPolicy complex_policy =
      ResolveCodecResetPolicy(complex_api34);
  const std::string complex_plan =
      FormatCodecResetPolicyExplainPlan(complex_api34, complex_policy);
  EXPECT_THAT(complex_plan,
              HasSubstr("on_seek=flush_in_place(secure_decoder,api>=34,ef)"));
  EXPECT_THAT(
      complex_plan,
      HasSubstr(
          "on_teardown=teardown_and_recreate(skip_flush_on_teardown_ef)"));
  EXPECT_THAT(complex_plan, HasSubstr("reset_delay_usec=0(clamped_api>=34)"));
  EXPECT_THAT(complex_plan, HasSubstr("flush_delay_usec=0(clamped_api>=34)"));
}

}  // namespace
}  // namespace starboard
