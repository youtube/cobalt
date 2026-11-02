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

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "starboard/common/string.h"
#include "starboard/media.h"
#include "starboard/nplb/player_test_fixture.h"
#include "starboard/nplb/player_test_util.h"
#include "starboard/player.h"
#include "starboard/shared/starboard/player/video_dmp_reader.h"
#include "starboard/testing/fake_graphics_context_provider.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace nplb {
namespace {

using ::starboard::FakeGraphicsContextProvider;
using ::starboard::VideoDmpReader;
using ::testing::ValuesIn;

using GroupedSamples = SbPlayerTestFixture::GroupedSamples;

constexpr int64_t kPrerollDuration = 1'000'000;       // 1 second
constexpr int64_t kFinalSegmentDuration = 1'000'000;  // 1 second
constexpr int64_t kSwitchSeekTime = 2'000'000;        // 2 seconds
constexpr int64_t kFollowUpSeekTime = 4'000'000;      // 4 seconds
constexpr int64_t kMediaTimeAllowance = 500'000;      // 500 ms

struct SbPlayerChangeTypeTestConfig {
  const char* from_filename;
  const char* to_filename;
  SbPlayerOutputMode output_mode;
  const char* key_system;
};

std::vector<SbPlayerChangeTypeTestConfig> BuildChangeTypeTestConfigs(
    const std::vector<const char*>& test_files) {
  std::vector<SbPlayerChangeTypeTestConfig> configs;
  for (const char* key_system : GetKeySystems()) {
    for (SbPlayerOutputMode output_mode : GetPlayerOutputModes()) {
      for (const char* from_filename : test_files) {
        for (const char* to_filename : test_files) {
          if (std::strcmp(from_filename, to_filename) != 0) {
            configs.push_back(
                {from_filename, to_filename, output_mode, key_system});
          }
        }
      }
    }
  }
  return configs;
}

std::vector<SbPlayerChangeTypeTestConfig> GetVideoChangeTypeTestConfigs() {
  static const std::vector<SbPlayerChangeTypeTestConfig> kConfigs =
      BuildChangeTypeTestConfigs(GetVideoTestFiles());
  return kConfigs;
}

std::vector<SbPlayerChangeTypeTestConfig> GetAudioChangeTypeTestConfigs() {
  static const std::vector<SbPlayerChangeTypeTestConfig> kConfigs =
      BuildChangeTypeTestConfigs(GetAudioTestFiles());
  return kConfigs;
}

std::string GetChangeTypeTestConfigName(
    ::testing::TestParamInfo<SbPlayerChangeTypeTestConfig> info) {
  const SbPlayerChangeTypeTestConfig& config = info.param;
  std::string name(starboard::FormatString(
      "from_%s_to_%s_output_%s_key_system_%s", config.from_filename,
      config.to_filename,
      config.output_mode == kSbPlayerOutputModeDecodeToTexture
          ? "decode_to_texture"
          : "punch_out",
      std::strlen(config.key_system) > 0 ? config.key_system : "null"));
  std::replace(name.begin(), name.end(), '.', '_');
  std::replace(name.begin(), name.end(), '(', '_');
  std::replace(name.begin(), name.end(), ')', '_');
  return name;
}

class SbPlayerVideoChangeTypeTest
    : public ::testing::TestWithParam<SbPlayerChangeTypeTestConfig> {
 protected:
  void SetUp() override {
    const SbPlayerChangeTypeTestConfig& config = GetParam();
    if (IsWidevineKeySystem(config.key_system) &&
        !IsWidevineKeySystemProvisioned(config.key_system)) {
      GTEST_SKIP() << "The device isn't provisioned for " << config.key_system
                   << ".";
    }

    VideoDmpReader from_reader(config.from_filename,
                               VideoDmpReader::kEnableReadOnDemand);
    VideoDmpReader to_reader(config.to_filename,
                             VideoDmpReader::kEnableReadOnDemand);

    const std::string from_mime = from_reader.video_mime_type();
    const std::string to_mime = to_reader.video_mime_type();

    if (SbMediaCanPlayMimeAndKeySystem(from_mime.c_str(), config.key_system) ==
        kSbMediaSupportTypeNotSupported) {
      GTEST_SKIP() << "Unsupported source video MIME: " << from_mime;
    }
    if (SbMediaCanPlayMimeAndKeySystem(to_mime.c_str(), config.key_system) ==
        kSbMediaSupportTypeNotSupported) {
      GTEST_SKIP() << "Unsupported target video MIME: " << to_mime;
    }
    if (!SbMediaCanChangeType(from_mime.c_str(), to_mime.c_str())) {
      GTEST_SKIP() << "ChangeType transition from '" << from_mime << "' to '"
                   << to_mime << "' is not supported on this platform.";
    }
    if (!IsOutputModeSupported(config.output_mode, kSbMediaAudioCodecNone,
                               from_reader.video_codec(), config.key_system) ||
        !IsOutputModeSupported(config.output_mode, kSbMediaAudioCodecNone,
                               to_reader.video_codec(), config.key_system)) {
      GTEST_SKIP() << "Unsupported output mode for transition.";
    }
  }

  FakeGraphicsContextProvider fake_graphics_context_provider_;
};

TEST_P(SbPlayerVideoChangeTypeTest, SeekAndSwitchCodec) {
  const SbPlayerChangeTypeTestConfig& config = GetParam();
  SbPlayerTestConfig initial_config(
      /*audio_filename=*/nullptr, config.from_filename, config.output_mode,
      config.key_system);

  SbPlayerTestFixture player_fixture(initial_config,
                                     &fake_graphics_context_provider_);
  if (HasFatalFailure()) {
    return;
  }

  // Phase 1: Play the initial codec until it presents frames.
  const int part1_samples =
      player_fixture.ConvertDurationToVideoBufferCount(kPrerollDuration);
  ASSERT_GT(part1_samples, 0);

  GroupedSamples samples_part1;
  samples_part1.AddVideoSamples(0, part1_samples);
  ASSERT_NO_FATAL_FAILURE(player_fixture.Write(samples_part1));
  ASSERT_NO_FATAL_FAILURE(player_fixture.WaitForPlayerPresenting());

  // Phase 2: Seek and switch to the target codec, then verify it presents.
  ASSERT_NO_FATAL_FAILURE(player_fixture.Seek(kSwitchSeekTime));
  player_fixture.SwitchVideoDmp(config.to_filename);

  const int part2_samples =
      player_fixture.ConvertDurationToVideoBufferCount(kPrerollDuration);
  ASSERT_GT(part2_samples, 0);
  const int64_t part2_offset =
      kSwitchSeekTime - player_fixture.GetVideoSampleTimestamp(0);

  GroupedSamples samples_part2;
  samples_part2.AddVideoSamples(0, part2_samples, part2_offset);
  ASSERT_NO_FATAL_FAILURE(player_fixture.Write(samples_part2));
  ASSERT_NO_FATAL_FAILURE(player_fixture.WaitForPlayerPresenting());

  const int64_t media_time_after_switch = player_fixture.GetCurrentMediaTime();
  EXPECT_GE(media_time_after_switch, kSwitchSeekTime - kMediaTimeAllowance);
  EXPECT_LE(media_time_after_switch,
            kSwitchSeekTime + kPrerollDuration + kMediaTimeAllowance);

  // Phase 3: Follow-up seek staying on the new codec and play through EOS.
  ASSERT_NO_FATAL_FAILURE(player_fixture.Seek(kFollowUpSeekTime));

  const int part3_samples =
      player_fixture.ConvertDurationToVideoBufferCount(kFinalSegmentDuration);
  ASSERT_GT(part3_samples, 0);
  const int64_t part3_offset =
      kFollowUpSeekTime - player_fixture.GetVideoSampleTimestamp(0);

  GroupedSamples samples_part3;
  samples_part3.AddVideoSamples(0, part3_samples, part3_offset);
  samples_part3.AddVideoEOS();
  ASSERT_NO_FATAL_FAILURE(player_fixture.Write(samples_part3));
  ASSERT_NO_FATAL_FAILURE(player_fixture.WaitForPlayerPresenting());
  ASSERT_NO_FATAL_FAILURE(player_fixture.WaitForPlayerEndOfStream());

  EXPECT_NEAR(player_fixture.GetCurrentMediaTime(),
              kFollowUpSeekTime + kFinalSegmentDuration, kMediaTimeAllowance);
  EXPECT_FALSE(player_fixture.HasError());
}

INSTANTIATE_TEST_SUITE_P(SbPlayerVideoChangeTypeTests,
                         SbPlayerVideoChangeTypeTest,
                         ValuesIn(GetVideoChangeTypeTestConfigs()),
                         GetChangeTypeTestConfigName);

class SbPlayerAudioChangeTypeTest
    : public ::testing::TestWithParam<SbPlayerChangeTypeTestConfig> {
 protected:
  void SetUp() override {
    const SbPlayerChangeTypeTestConfig& config = GetParam();
    if (IsWidevineKeySystem(config.key_system) &&
        !IsWidevineKeySystemProvisioned(config.key_system)) {
      GTEST_SKIP() << "The device isn't provisioned for " << config.key_system
                   << ".";
    }

    VideoDmpReader from_reader(config.from_filename,
                               VideoDmpReader::kEnableReadOnDemand);
    VideoDmpReader to_reader(config.to_filename,
                             VideoDmpReader::kEnableReadOnDemand);

    const std::string from_mime = from_reader.audio_mime_type();
    const std::string to_mime = to_reader.audio_mime_type();

    if (SbMediaCanPlayMimeAndKeySystem(from_mime.c_str(), config.key_system) ==
        kSbMediaSupportTypeNotSupported) {
      GTEST_SKIP() << "Unsupported source audio MIME: " << from_mime;
    }
    if (SbMediaCanPlayMimeAndKeySystem(to_mime.c_str(), config.key_system) ==
        kSbMediaSupportTypeNotSupported) {
      GTEST_SKIP() << "Unsupported target audio MIME: " << to_mime;
    }
    if (!SbMediaCanChangeType(from_mime.c_str(), to_mime.c_str())) {
      GTEST_SKIP() << "ChangeType transition from '" << from_mime << "' to '"
                   << to_mime << "' is not supported on this platform.";
    }
    if (!IsOutputModeSupported(config.output_mode, from_reader.audio_codec(),
                               kSbMediaVideoCodecNone, config.key_system) ||
        !IsOutputModeSupported(config.output_mode, to_reader.audio_codec(),
                               kSbMediaVideoCodecNone, config.key_system)) {
      GTEST_SKIP() << "Unsupported output mode for transition.";
    }
  }

  FakeGraphicsContextProvider fake_graphics_context_provider_;
};

TEST_P(SbPlayerAudioChangeTypeTest, SeekAndSwitchCodec) {
  const SbPlayerChangeTypeTestConfig& config = GetParam();
  SbPlayerTestConfig initial_config(config.from_filename,
                                    /*video_filename=*/nullptr,
                                    config.output_mode, config.key_system);

  SbPlayerTestFixture player_fixture(initial_config,
                                     &fake_graphics_context_provider_);
  if (HasFatalFailure()) {
    return;
  }

  // Phase 1: Play the initial codec until it presents.
  const int part1_samples =
      player_fixture.ConvertDurationToAudioBufferCount(kPrerollDuration);
  ASSERT_GT(part1_samples, 0);

  GroupedSamples samples_part1;
  samples_part1.AddAudioSamples(0, part1_samples);
  ASSERT_NO_FATAL_FAILURE(player_fixture.Write(samples_part1));
  ASSERT_NO_FATAL_FAILURE(player_fixture.WaitForPlayerPresenting());

  // Phase 2: Seek and switch to the target codec, then verify it presents.
  ASSERT_NO_FATAL_FAILURE(player_fixture.Seek(kSwitchSeekTime));
  player_fixture.SwitchAudioDmp(config.to_filename);

  const int part2_samples =
      player_fixture.ConvertDurationToAudioBufferCount(kPrerollDuration);
  ASSERT_GT(part2_samples, 0);
  const int64_t part2_offset =
      kSwitchSeekTime - player_fixture.GetAudioSampleTimestamp(0);

  GroupedSamples samples_part2;
  samples_part2.AddAudioSamples(0, part2_samples, part2_offset,
                                /*discarded_duration_from_front=*/0,
                                /*discarded_duration_from_back=*/0);
  ASSERT_NO_FATAL_FAILURE(player_fixture.Write(samples_part2));
  ASSERT_NO_FATAL_FAILURE(player_fixture.WaitForPlayerPresenting());

  const int64_t media_time_after_switch = player_fixture.GetCurrentMediaTime();
  EXPECT_GE(media_time_after_switch, kSwitchSeekTime - kMediaTimeAllowance);
  EXPECT_LE(media_time_after_switch,
            kSwitchSeekTime + kPrerollDuration + kMediaTimeAllowance);

  // Phase 3: Follow-up seek staying on the new codec and play through EOS.
  ASSERT_NO_FATAL_FAILURE(player_fixture.Seek(kFollowUpSeekTime));

  const int part3_samples =
      player_fixture.ConvertDurationToAudioBufferCount(kFinalSegmentDuration);
  ASSERT_GT(part3_samples, 0);
  const int64_t part3_offset =
      kFollowUpSeekTime - player_fixture.GetAudioSampleTimestamp(0);

  GroupedSamples samples_part3;
  samples_part3.AddAudioSamples(0, part3_samples, part3_offset,
                                /*discarded_duration_from_front=*/0,
                                /*discarded_duration_from_back=*/0);
  samples_part3.AddAudioEOS();
  ASSERT_NO_FATAL_FAILURE(player_fixture.Write(samples_part3));
  ASSERT_NO_FATAL_FAILURE(player_fixture.WaitForPlayerPresenting());
  ASSERT_NO_FATAL_FAILURE(player_fixture.WaitForPlayerEndOfStream());

  EXPECT_NEAR(player_fixture.GetCurrentMediaTime(),
              kFollowUpSeekTime + kFinalSegmentDuration, kMediaTimeAllowance);
  EXPECT_FALSE(player_fixture.HasError());
}

INSTANTIATE_TEST_SUITE_P(SbPlayerAudioChangeTypeTests,
                         SbPlayerAudioChangeTypeTest,
                         ValuesIn(GetAudioChangeTypeTestConfigs()),
                         GetChangeTypeTestConfigName);

}  // namespace
}  // namespace nplb
