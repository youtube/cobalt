// Copyright 2023 The Cobalt Authors. All Rights Reserved.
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

#include "starboard/shared/starboard/player/filter/audio_resampler.h"

#include <math.h>
#include <stdint.h>
#include <string.h>

#include <optional>
#include <tuple>
#include <vector>

#include "starboard/common/string.h"
#include "starboard/shared/starboard/player/filter/interleaved_sinc_resampler.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace starboard {
namespace {

using ::testing::Combine;
using ::testing::ValuesIn;

using AudioResamplerTestParam = ::testing::
    tuple<SbMediaAudioSampleType, int, SbMediaAudioSampleType, int, int>;

SbMediaAudioSampleType kSampleTypesToTest[] = {
    kSbMediaAudioSampleTypeInt16Deprecated,
    kSbMediaAudioSampleTypeFloat32,
};
int kSampleRatesToTest[] = {22050, 44100, 48000};
int kChannelsToTest[] = {1, 2, 6, 8};

const char* ConvertSampleTypeToString(SbMediaAudioSampleType sample_type) {
  if (sample_type == kSbMediaAudioSampleTypeInt16Deprecated) {
    return "int16";
  } else if (sample_type == kSbMediaAudioSampleTypeFloat32) {
    return "float32";
  }
  SB_NOTREACHED();
  return "";
}

class AudioResamplerTest
    : public ::testing::TestWithParam<AudioResamplerTestParam> {
 protected:
  AudioResamplerTest() {
    const AudioResamplerTestParam& param = GetParam();
    source_sample_type_ = std::get<0>(param);
    source_sample_rate_ = std::get<1>(param);
    destination_sample_type_ = std::get<2>(param);
    destination_sample_rate_ = std::get<3>(param);
    channels_ = std::get<4>(param);

    GenerateAudioInputs();
  }

  void GenerateAudioInputs() {
    const int kNumberOfInputs = 40;
    const int kSamplesPerInput = 1024;

    int total_frames = 0;
    for (int i = 0; i < kNumberOfInputs; i++) {
      int sample_size =
          source_sample_type_ == kSbMediaAudioSampleTypeInt16Deprecated
              ? sizeof(int16_t)
              : sizeof(float);
      int audio_size = kSamplesPerInput * channels_ * sample_size;
      DecodedAudio input(channels_, source_sample_type_,
                         1'000'000LL * total_frames / source_sample_rate_,
                         audio_size);
      total_frames += kSamplesPerInput;
      inputs_.push_back(std::move(input));
    }
  }

  SbMediaAudioSampleType source_sample_type_;
  int source_sample_rate_;
  SbMediaAudioSampleType destination_sample_type_;
  int destination_sample_rate_;
  int channels_;

  std::vector<DecodedAudio> inputs_;
};

TEST_P(AudioResamplerTest, SunnyDay) {
  std::unique_ptr<AudioResampler> resampler = AudioResampler::Create(
      source_sample_type_, source_sample_rate_, destination_sample_type_,
      destination_sample_rate_, channels_);

  int total_input_frames = 0;
  std::vector<DecodedAudio> outputs;
  for (const auto& input : inputs_) {
    std::optional<DecodedAudio> output =
        resampler->Resample(input.CloneForTesting());
    total_input_frames += input.frames();
    if (output.has_value()) {
      outputs.push_back(std::move(*output));
    }
  }
  std::optional<DecodedAudio> output = resampler->WriteEndOfStream();
  if (output.has_value()) {
    outputs.push_back(std::move(*output));
  }

  // Theoretically, if the input is too small, the last output could consist
  // of multiple inputs. But as our audio unit is always larger than resampler
  // block size. The amount of outputs should be always same as the inputs, and
  // they should have same timestamp.
  EXPECT_EQ(inputs_.size(), outputs.size());
  int total_output_frames = 0;
  for (size_t i = 0; i < outputs.size(); i++) {
    EXPECT_EQ(inputs_[i].timestamp(), outputs[i].timestamp());
    total_output_frames += outputs[i].frames();
    EXPECT_NEAR(
        inputs_[i].frames() * destination_sample_rate_ / source_sample_rate_,
        outputs[i].frames(), 5);
  }
  EXPECT_NEAR(
      total_input_frames * destination_sample_rate_ / source_sample_rate_,
      total_output_frames, 5);
}

std::string GetTestConfigName(
    ::testing::TestParamInfo<AudioResamplerTestParam> info) {
  const AudioResamplerTestParam& param = info.param;
  SbMediaAudioSampleType source_sample_type = std::get<0>(param);
  int source_sample_rate = std::get<1>(param);
  SbMediaAudioSampleType destination_sample_type = std::get<2>(param);
  int destination_sample_rate = std::get<3>(param);
  int channels = std::get<4>(param);
  std::string name = FormatString(
      "%s_%d_to_%s_%d_channels_%d",
      ConvertSampleTypeToString(source_sample_type), source_sample_rate,
      ConvertSampleTypeToString(destination_sample_type),
      destination_sample_rate, channels);
  return name;
}

INSTANTIATE_TEST_SUITE_P(AudioResamplerTests,
                         AudioResamplerTest,
                         Combine(ValuesIn(kSampleTypesToTest),
                                 ValuesIn(kSampleRatesToTest),
                                 ValuesIn(kSampleTypesToTest),
                                 ValuesIn(kSampleRatesToTest),
                                 ValuesIn(kChannelsToTest)),
                         GetTestConfigName);

void RunResamplerAcrossCounterOffset(int source_sample_rate,
                                     int destination_sample_rate,
                                     int64_t initial_input_frames) {
  constexpr int kChannels = 2;
  constexpr int kNumberOfInputs = 10;
  constexpr int kSamplesPerInput = 1024;

  std::unique_ptr<AudioResampler> resampler = AudioResampler::CreateForTesting(
      kSbMediaAudioSampleTypeFloat32, source_sample_rate,
      kSbMediaAudioSampleTypeFloat32, destination_sample_rate, kChannels,
      initial_input_frames);

  std::vector<int64_t> input_timestamps;
  std::vector<DecodedAudio> outputs;
  int total_input_frames = 0;
  for (int i = 0; i < kNumberOfInputs; ++i) {
    int audio_size = kSamplesPerInput * kChannels * sizeof(float);
    int64_t timestamp = 1'000'000LL * total_input_frames / source_sample_rate;
    DecodedAudio input(kChannels, kSbMediaAudioSampleTypeFloat32, timestamp,
                       audio_size);
    memset(input.data(), 0, audio_size);
    input_timestamps.push_back(timestamp);
    total_input_frames += kSamplesPerInput;

    std::optional<DecodedAudio> output = resampler->Resample(std::move(input));
    if (output.has_value()) {
      outputs.push_back(std::move(*output));
    }
  }
  std::optional<DecodedAudio> eos_output = resampler->WriteEndOfStream();
  if (eos_output.has_value()) {
    outputs.push_back(std::move(*eos_output));
  }

  ASSERT_EQ(kNumberOfInputs, static_cast<int>(outputs.size()))
      << "rates=" << source_sample_rate << "->" << destination_sample_rate
      << " initial_input_frames=" << initial_input_frames;
  int expected_frames_per_output =
      static_cast<int>(round(static_cast<double>(kSamplesPerInput) *
                             destination_sample_rate / source_sample_rate));
  int total_output_frames = 0;
  for (size_t i = 0; i < outputs.size(); ++i) {
    EXPECT_EQ(input_timestamps[i], outputs[i].timestamp());
    EXPECT_GT(outputs[i].frames(), 0);
    EXPECT_NEAR(expected_frames_per_output, outputs[i].frames(), 5);
    total_output_frames += outputs[i].frames();
  }
  EXPECT_GT(total_output_frames, 0);
  EXPECT_NEAR(static_cast<int64_t>(total_input_frames) *
                  destination_sample_rate / source_sample_rate,
              total_output_frames, 5);
}

TEST(AudioResamplerCounterOverflowTest, CrossesInt32Max) {
  constexpr int64_t kInt32Boundary = (1LL << 31) - 2048;
  RunResamplerAcrossCounterOffset(44100, 44100, kInt32Boundary);
  RunResamplerAcrossCounterOffset(48000, 48000, kInt32Boundary);
  RunResamplerAcrossCounterOffset(44100, 48000, kInt32Boundary);
  RunResamplerAcrossCounterOffset(48000, 44100, kInt32Boundary);
  // Also cross INT32_MAX specifically on the output frame counter for non-1:1
  // ratios.
  RunResamplerAcrossCounterOffset(44100, 48000,
                                  (1LL << 31) * 44100LL / 48000LL - 2048);
  RunResamplerAcrossCounterOffset(48000, 44100,
                                  (1LL << 31) * 48000LL / 44100LL - 2048);
}

TEST(AudioResamplerCounterOverflowTest, CrossesUint32Max) {
  constexpr int64_t kUint32Boundary = (1LL << 32) - 2048;
  RunResamplerAcrossCounterOffset(44100, 44100, kUint32Boundary);
  RunResamplerAcrossCounterOffset(48000, 48000, kUint32Boundary);
  RunResamplerAcrossCounterOffset(44100, 48000, kUint32Boundary);
  RunResamplerAcrossCounterOffset(48000, 44100, kUint32Boundary);
  // Also cross UINT32_MAX specifically on the output frame counter for non-1:1
  // ratios.
  RunResamplerAcrossCounterOffset(44100, 48000,
                                  (1LL << 32) * 44100LL / 48000LL - 2048);
  RunResamplerAcrossCounterOffset(48000, 44100,
                                  (1LL << 32) * 48000LL / 44100LL - 2048);
}

TEST(AudioResamplerCounterOverflowTest,
     InterleavedSincResamplerCrosses32BitBoundaries) {
  constexpr int kChannels = 2;
  constexpr int kInputFramesPerBuffer = 1024;
  constexpr int kBufferSize = 512 + 32;  // kBlockSize + kKernelSize
  const int64_t kBoundaries[] = {
      1LL << 31,
      1LL << 32,
  };
  const double kRatios[] = {
      1.0,
      44100.0 / 48000.0,
      48000.0 / 44100.0,
  };

  std::vector<float> input(kInputFramesPerBuffer * kChannels, 0.0f);
  for (int64_t boundary : kBoundaries) {
    for (double ratio : kRatios) {
      // Cross the boundary on both the input counter (frames_queued_) and the
      // output counter (frames_resampled_).
      const int64_t kInitialInputs[] = {
          boundary - 2048,
          static_cast<int64_t>(boundary * ratio) - 2048,
      };
      for (int64_t initial_input : kInitialInputs) {
        InterleavedSincResampler resampler(ratio, kChannels);
        int64_t initial_output =
            static_cast<int64_t>(round(initial_input / ratio));
        resampler.AdvanceFrameCountersForTesting(initial_output, initial_input);

        int output_frames_per_iter =
            static_cast<int>(floor(kInputFramesPerBuffer / ratio));
        std::vector<float> output(output_frames_per_iter * kChannels, 0.0f);

        // Queue two buffers to cross the 32-bit boundary with kBufferSize
        // lookahead headroom.
        resampler.QueueBuffer(input.data(), kInputFramesPerBuffer);
        resampler.QueueBuffer(input.data(), kInputFramesPerBuffer);

        for (int i = 0; i < 8; ++i) {
          ASSERT_TRUE(resampler.HasEnoughData(output_frames_per_iter))
              << "initial_input=" << initial_input << " ratio=" << ratio
              << " iter=" << i;
          int expected_cached =
              static_cast<int>((2 + i) * kInputFramesPerBuffer - kBufferSize -
                               i * output_frames_per_iter * ratio);
          EXPECT_NEAR(resampler.GetNumberOfCachedFrames(), expected_cached, 2)
              << "initial_input=" << initial_input << " ratio=" << ratio
              << " iter=" << i;
          resampler.Resample(output.data(), output_frames_per_iter);
          resampler.QueueBuffer(input.data(), kInputFramesPerBuffer);
        }
      }
    }
  }
}

}  // namespace

}  // namespace starboard
