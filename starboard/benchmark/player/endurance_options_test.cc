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

#include "starboard/benchmark/player/endurance_options.h"

#include <chrono>
#include <string>
#include <vector>

#include "starboard/common/result.h"
#include "testing/gmock/include/gmock/gmock.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace starboard {
namespace {

using ::testing::ElementsAre;
using ::testing::HasSubstr;

constexpr char kCsvFlag[] = "--endurance_csv=/tmp/results.csv";

// Returns the error of parsing |args|, which must fail.
std::string ParseError(const std::vector<std::string>& args) {
  const Result<EnduranceOptions> options = ParseEnduranceOptions(args);
  EXPECT_FALSE(options.has_value());
  return options.has_value() ? std::string() : options.error();
}

TEST(EnduranceOptionsTest, UsesDefaultsWhenOnlyCsvIsGiven) {
  const Result<EnduranceOptions> options = ParseEnduranceOptions({kCsvFlag});

  ASSERT_TRUE(options.has_value()) << options.error();
  EXPECT_EQ(options->iterations, 20);
  EXPECT_EQ(options->gap, std::chrono::milliseconds(0));
  EXPECT_EQ(options->hang_timeout, std::chrono::seconds(30));
  EXPECT_THAT(options->video_files,
              ElementsAre("vertical_1080p_24_fps_399_av1.dmp"));
  EXPECT_EQ(options->audio_file, "beneath_the_canopy_aac_stereo.dmp");
  EXPECT_EQ(options->output_mode, kSbPlayerOutputModePunchOut);
  EXPECT_EQ(options->csv_path, "/tmp/results.csv");
}

TEST(EnduranceOptionsTest, ReadsEveryFlag) {
  const Result<EnduranceOptions> options = ParseEnduranceOptions({
      "--endurance_iterations=7",
      "--endurance_gap_ms=250",
      "--endurance_hang_timeout_ms=1500",
      "--endurance_video=a.dmp,b.dmp",
      "--endurance_audio=c.dmp",
      "--endurance_output_mode=decode_to_texture",
      kCsvFlag,
  });

  ASSERT_TRUE(options.has_value()) << options.error();
  EXPECT_EQ(options->iterations, 7);
  EXPECT_EQ(options->gap, std::chrono::milliseconds(250));
  EXPECT_EQ(options->hang_timeout, std::chrono::milliseconds(1500));
  EXPECT_THAT(options->video_files, ElementsAre("a.dmp", "b.dmp"));
  EXPECT_EQ(options->audio_file, "c.dmp");
  EXPECT_EQ(options->output_mode, kSbPlayerOutputModeDecodeToTexture);
}

TEST(EnduranceOptionsTest, IgnoresArgumentsOfOtherTools) {
  const Result<EnduranceOptions> options = ParseEnduranceOptions({
      "player_endurance_tests",
      "--gtest_filter=SbPlayerEnduranceTest.*",
      "--iterations=3",
      kCsvFlag,
  });

  ASSERT_TRUE(options.has_value()) << options.error();
  EXPECT_EQ(options->iterations, 20);
}

TEST(EnduranceOptionsTest, AudioNoneOrEmptyMeansNoAudio) {
  for (const char* flag : {"--endurance_audio=none", "--endurance_audio="}) {
    const Result<EnduranceOptions> options =
        ParseEnduranceOptions({flag, kCsvFlag});

    ASSERT_TRUE(options.has_value()) << options.error();
    EXPECT_EQ(options->audio_file, "") << flag;
  }
}

TEST(EnduranceOptionsTest, RequiresAbsoluteCsvPath) {
  constexpr char kRequired[] = "--endurance_csv=<absolute path> is required";
  EXPECT_THAT(ParseError({}), HasSubstr(kRequired));
  EXPECT_THAT(ParseError({"--endurance_csv=results.csv"}),
              HasSubstr(kRequired));
  EXPECT_THAT(ParseError({"--endurance_csv="}), HasSubstr(kRequired));
}

TEST(EnduranceOptionsTest, RejectsMalformedFlags) {
  EXPECT_THAT(ParseError({"--endurance_iterations", kCsvFlag}),
              HasSubstr("Malformed flag '--endurance_iterations'"));
  EXPECT_THAT(ParseError({"--endurance_=3", kCsvFlag}),
              HasSubstr("Malformed flag"));
  EXPECT_THAT(ParseError({"--endurance-iterations=3", kCsvFlag}),
              HasSubstr("Malformed flag"));
  EXPECT_THAT(ParseError({"--enduranceiterations=3", kCsvFlag}),
              HasSubstr("Malformed flag"));
}

TEST(EnduranceOptionsTest, RejectsUnknownAndDuplicateFlags) {
  EXPECT_THAT(ParseError({"--endurance_iteration=3", kCsvFlag}),
              HasSubstr("Unknown flag '--endurance_iteration'"));
  EXPECT_THAT(ParseError({"--endurance_iterations=3",
                          "--endurance_iterations=4", kCsvFlag}),
              HasSubstr("Duplicate flag '--endurance_iterations'"));
}

TEST(EnduranceOptionsTest, RejectsNumbersOutOfRange) {
  for (const char* value :
       {"0", "-1", "", "abc", "3x", " 3", "1.5", "99999999999999999999"}) {
    EXPECT_THAT(
        ParseError({std::string("--endurance_iterations=") + value, kCsvFlag}),
        HasSubstr("--endurance_iterations must be an integer of at least 1"))
        << "value '" << value << "'";
  }
  EXPECT_THAT(ParseError({"--endurance_gap_ms=-1", kCsvFlag}),
              HasSubstr("--endurance_gap_ms must be an integer of at least 0"));
  EXPECT_THAT(
      ParseError({"--endurance_hang_timeout_ms=0", kCsvFlag}),
      HasSubstr(
          "--endurance_hang_timeout_ms must be an integer of at least 1"));
}

TEST(EnduranceOptionsTest, AcceptsZeroGap) {
  const Result<EnduranceOptions> options =
      ParseEnduranceOptions({"--endurance_gap_ms=0", kCsvFlag});

  ASSERT_TRUE(options.has_value()) << options.error();
  EXPECT_EQ(options->gap, std::chrono::milliseconds(0));
}

TEST(EnduranceOptionsTest, RejectsInvalidVideoLists) {
  for (const char* value : {"", ",", "a.dmp,", ",a.dmp", "a.dmp,,b.dmp",
                            "a.dmp, b.dmp", "a b.dmp"}) {
    EXPECT_THAT(
        ParseError({std::string("--endurance_video=") + value, kCsvFlag}),
        HasSubstr("--endurance_video has invalid entry"))
        << "value '" << value << "'";
  }
}

TEST(EnduranceOptionsTest, ReadsBothOutputModes) {
  const Result<EnduranceOptions> punch_out =
      ParseEnduranceOptions({"--endurance_output_mode=punch_out", kCsvFlag});
  ASSERT_TRUE(punch_out.has_value()) << punch_out.error();
  EXPECT_EQ(punch_out->output_mode, kSbPlayerOutputModePunchOut);

  const Result<EnduranceOptions> decode_to_texture = ParseEnduranceOptions(
      {"--endurance_output_mode=decode_to_texture", kCsvFlag});
  ASSERT_TRUE(decode_to_texture.has_value()) << decode_to_texture.error();
  EXPECT_EQ(decode_to_texture->output_mode, kSbPlayerOutputModeDecodeToTexture);
}

TEST(EnduranceOptionsTest, RejectsUnknownOutputMode) {
  EXPECT_THAT(ParseError({"--endurance_output_mode=texture", kCsvFlag}),
              HasSubstr("--endurance_output_mode must be punch_out or "
                        "decode_to_texture"));
}

TEST(EnduranceOptionsTest, NamesOutputModes) {
  EXPECT_EQ(OutputModeName(kSbPlayerOutputModePunchOut), "punch_out");
  EXPECT_EQ(OutputModeName(kSbPlayerOutputModeDecodeToTexture),
            "decode_to_texture");
  EXPECT_EQ(OutputModeName(kSbPlayerOutputModeInvalid), "invalid");
}

}  // namespace
}  // namespace starboard
