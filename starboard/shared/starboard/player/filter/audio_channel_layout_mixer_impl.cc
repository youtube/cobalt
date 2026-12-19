// Copyright 2019 The Cobalt Authors. All Rights Reserved.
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

// clang-format off
#include "starboard/shared/starboard/player/filter/audio_channel_layout_mixer.h"
// clang-format on

#include <limits>
#include <vector>

#include "starboard/common/check_op.h"
#include "starboard/common/log.h"
#include "starboard/common/span.h"
#include "starboard/shared/starboard/media/media_util.h"

namespace starboard {

namespace {

// 1 -> 2
const float kMonoToStereoMatrix[] = {
    1.0f,  // output.L = input
    1.0f,  // output.R = input
};

// 1 -> 4
const float kMonoToQuadMatrix[] = {
    1.0f,  // output.L = input
    1.0f,  // output.R = input
    0.0f,  // output.SL = 0
    0.0f,  // output.SR = 0
};

// 1 -> 5.1
const float kMonoToFivePointOneMatrix[] = {
    0.0f,  // output.L = 0
    0.0f,  // output.R = 0
    1.0f,  // output.C = input
    0.0f,  // output.LFE = 0
    0.0f,  // output.SL = 0
    0.0f,  // output.SR = 0
};

// 2 -> 4
const float kStereoToQuadMatrix[] = {
    1.0f, 0.0f,  // output.L = input.L
    0.0f, 1.0f,  // output.R = input.R
    0.0f, 0.0f,  // output.SL = 0
    0.0f, 0.0f,  // output.SR = 0
};

// 2 -> 5.1
const float kStereoToFivePointOneMatrix[] = {
    1.0f, 0.0f,  // output.L = input.L
    0.0f, 1.0f,  // output.R = input.R
    0.0f, 0.0f,  // output.C = 0
    0.0f, 0.0f,  // output.LFE = 0
    0.0f, 0.0f,  // output.SL = 0
    0.0f, 0.0f,  // output.SR = 0
};

// 4 -> 5.1
const float kQuadToFivePointOneMatrix[] = {
    1.0f, 0.0f, 0.0f, 0.0f,  // output.L = input.L
    0.0f, 1.0f, 0.0f, 0.0f,  // output.R = input.R
    0.0f, 0.0f, 0.0f, 0.0f,  // output.C = 0
    0.0f, 0.0f, 0.0f, 0.0f,  // output.LFE = 0
    0.0f, 0.0f, 1.0f, 0.0f,  // output.SL = input.SL
    0.0f, 0.0f, 0.0f, 1.0f,  // output.SR = input.SR
};

// 2 -> 1
const float kStereoToMonoMatrix[] = {
    0.5f,
    0.5f,  // output = 0.5 * (input.L + input.R)
};

// 4 -> 1
const float kQuadToMonoMatrix[] = {
    // output = 0.25 * (input.L + input.R + input.SL + input.SR)
    0.25f,
    0.25f,
    0.25f,
    0.25f,
};

// 5.1 -> 1
const float kFivePointOneToMonoMatrix[] = {
    // output = sqrt(0.5) * (input.L + input.R) + input.C + 0.5 * (input.SL +
    //          input.SR)
    0.7071f, 0.7071f, 1.0f, 0.0f, 0.5f, 0.5f,
};

// 4 -> 2
const float kQuadToStereoMatrix[] = {
    0.5f, 0.0f, 0.5f, 0.0f,  // output.L = 0.5 * (input.L + input.SL)
    0.0f, 0.5f, 0.0f, 0.5f,  // output.R = 0.5 * (input.R + input.SR)
};

// 5.1 -> 2
const float kFivePointOneToStereoMatrix[] = {
    // output.L = L + sqrt(0.5) * (input.C + input.SL)
    1.0f,
    0.0f,
    0.7071f,
    0.0f,
    0.7071f,
    0.0f,
    // output.R = R + sqrt(0.5) * (input.C + input.SR)
    0.0f,
    1.0f,
    0.7071f,
    0.0f,
    0.0f,
    0.7071f,
};

// 5.1 -> 4
const float kFivePointOneToQuadMatrix[] = {
    // output.L = L + sqrt(0.5) * input.C
    1.0f,
    0.0f,
    0.7071f,
    0.0f,
    0.0f,
    0.0f,
    // output.R = R + sqrt(0.5) * input.C
    0.0f,
    1.0f,
    0.7071f,
    0.0f,
    0.0f,
    0.0f,
    // output.SL = input.SL
    0.0f,
    0.0f,
    0.0f,
    0.0f,
    1.0f,
    0.0f,
    // output.SR = input.SR
    0.0f,
    0.0f,
    0.0f,
    0.0f,
    0.0f,
    1.0f,
};

template <typename SampleType>
SampleType ClipSample(float sample);

template <>
float ClipSample<float>(float sample) {
  return sample;
}

template <>
int16_t ClipSample<int16_t>(float sample) {
  if (sample > std::numeric_limits<int16_t>::max()) {
    return std::numeric_limits<int16_t>::max();
  }
  if (sample < std::numeric_limits<int16_t>::min()) {
    return std::numeric_limits<int16_t>::min();
  }
  return sample;
}

// Apply a matrix of [output_frame.size(), input_frame.size()] to |input_frame|
// and store the result in |output_frame|.
template <typename SampleType>
void MixFrameWithMatrix(span<const SampleType> input_frame,
                        const float* matrix,
                        span<SampleType> output_frame) {
  const size_t input_channels = input_frame.size();
  for (size_t output_index = 0; output_index < output_frame.size();
       output_index++) {
    float output_sample = 0;
    for (size_t input_index = 0; input_index < input_channels; input_index++) {
      output_sample += input_frame[input_index] *
                       matrix[output_index * input_channels + input_index];
    }
    output_frame[output_index] = ClipSample<SampleType>(output_sample);
  }
}

class AudioChannelLayoutMixerImpl : public AudioChannelLayoutMixer {
 public:
  AudioChannelLayoutMixerImpl(SbMediaAudioSampleType sample_type,
                              int output_channels);

  DecodedAudio Mix(DecodedAudio input) override;

 private:
  template <typename SampleType>
  DecodedAudio Mix(const DecodedAudio& input, const float* matrix);

  DecodedAudio MixMonoToStereoOptimized(const DecodedAudio& input);

  SbMediaAudioSampleType sample_type_;
  int output_channels_;
};

AudioChannelLayoutMixerImpl::AudioChannelLayoutMixerImpl(
    SbMediaAudioSampleType sample_type,
    int output_channels)
    : sample_type_(sample_type), output_channels_(output_channels) {}

DecodedAudio AudioChannelLayoutMixerImpl::Mix(DecodedAudio input) {
  SB_DCHECK_EQ(input.sample_type(), sample_type_);

  if (input.channels() == output_channels_) {
    return input;
  }

  if (input.channels() == 1 && output_channels_ == 2) {
    return MixMonoToStereoOptimized(input);
  }

  const float* matrix = nullptr;
  if (input.channels() == 1) {
    if (output_channels_ == 2) {
      matrix = kMonoToStereoMatrix;
    } else if (output_channels_ == 4) {
      matrix = kMonoToQuadMatrix;
    } else if (output_channels_ == 6) {
      matrix = kMonoToFivePointOneMatrix;
    }
  } else if (input.channels() == 2) {
    if (output_channels_ == 1) {
      matrix = kStereoToMonoMatrix;
    } else if (output_channels_ == 4) {
      matrix = kStereoToQuadMatrix;
    } else if (output_channels_ == 6) {
      matrix = kStereoToFivePointOneMatrix;
    }
  } else if (input.channels() == 4) {
    if (output_channels_ == 1) {
      matrix = kQuadToMonoMatrix;
    } else if (output_channels_ == 2) {
      matrix = kQuadToStereoMatrix;
    } else if (output_channels_ == 6) {
      matrix = kQuadToFivePointOneMatrix;
    }
  } else if (input.channels() == 6) {
    if (output_channels_ == 1) {
      matrix = kFivePointOneToMonoMatrix;
    } else if (output_channels_ == 2) {
      matrix = kFivePointOneToStereoMatrix;
    } else if (output_channels_ == 4) {
      matrix = kFivePointOneToQuadMatrix;
    }
  }

  if (!matrix) {
    SB_NOTREACHED() << "Mixing " << input.channels() << " channels to "
                    << output_channels_ << " channels is not supported.";
    // TODO: b/553577796 - Refactor Mix() to return std::optional<DecodedAudio>
    // to signal errors instead of returning an EOS buffer.
    return DecodedAudio::CreateEOSBuffer();
  }

  if (sample_type_ == kSbMediaAudioSampleTypeInt16Deprecated) {
    return Mix<int16_t>(input, matrix);
  }
  SB_DCHECK_EQ(sample_type_, kSbMediaAudioSampleTypeFloat32);
  return Mix<float>(input, matrix);
}

template <typename SampleType>
DecodedAudio AudioChannelLayoutMixerImpl::Mix(const DecodedAudio& input,
                                              const float* matrix) {
  const size_t frames = static_cast<size_t>(input.frames());
  const size_t input_channels = static_cast<size_t>(input.channels());
  const size_t output_channels = static_cast<size_t>(output_channels_);
  DecodedAudio output(
      output_channels_, sample_type_, input.timestamp(),
      frames * output_channels * GetBytesPerSample(sample_type_));
  span<const SampleType> input_samples = input.as_span<SampleType>();
  span<SampleType> output_samples = output.as_span<SampleType>();
  for (size_t frame_index = 0; frame_index < frames; frame_index++) {
    MixFrameWithMatrix(
        input_samples.subspan(frame_index * input_channels, input_channels),
        matrix,
        output_samples.subspan(frame_index * output_channels, output_channels));
  }
  return output;
}

DecodedAudio AudioChannelLayoutMixerImpl::MixMonoToStereoOptimized(
    const DecodedAudio& input) {
  SB_DCHECK_EQ(output_channels_, 2);
  SB_DCHECK_EQ(input.channels(), 1);

  DecodedAudio output(output_channels_, sample_type_, input.timestamp(),
                      input.size_in_bytes() * 2);
  size_t frames_left = input.frames();
  size_t bytes_per_sample = GetBytesPerSample(sample_type_);
  const uint8_t* src_buffer_ptr = input.data();
  uint8_t* dest_buffer_ptr = output.data();
  while (frames_left > 0) {
    memcpy(dest_buffer_ptr, src_buffer_ptr, bytes_per_sample);
    dest_buffer_ptr += bytes_per_sample;
    memcpy(dest_buffer_ptr, src_buffer_ptr, bytes_per_sample);
    dest_buffer_ptr += bytes_per_sample;
    src_buffer_ptr += bytes_per_sample;
    frames_left--;
  }
  return output;
}

}  // namespace

// static
std::unique_ptr<AudioChannelLayoutMixer> AudioChannelLayoutMixer::Create(
    SbMediaAudioSampleType sample_type,
    int output_channels) {
  return std::make_unique<AudioChannelLayoutMixerImpl>(sample_type,
                                                       output_channels);
}

}  // namespace starboard
