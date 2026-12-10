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

#include "cobalt/audio/audio_file_reader_wav.h"

#include <cstring>
#include <memory>
#include <vector>

#include "cobalt/audio/audio_helpers.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace cobalt {
namespace audio {
namespace {

const uint16 kFormatCodePCM = 0x0001;
const uint16 kFormatCodeFloat = 0x0003;

// Appends |value| as 2 little-endian bytes.
void AppendUint16LE(std::vector<uint8>* out, uint16 value) {
  out->push_back(value & 0xff);
  out->push_back((value >> 8) & 0xff);
}

// Appends |value| as 4 little-endian bytes.
void AppendUint32LE(std::vector<uint8>* out, uint32 value) {
  out->push_back(value & 0xff);
  out->push_back((value >> 8) & 0xff);
  out->push_back((value >> 16) & 0xff);
  out->push_back((value >> 24) & 0xff);
}

// Appends a 4-character chunk ID such as "RIFF".
void AppendFourCC(std::vector<uint8>* out, const char* fourcc) {
  out->insert(out->end(), fourcc, fourcc + 4);
}

// Builds a WAV file with a 16-byte "fmt " chunk followed by a "data" chunk
// that contains |data| verbatim. The "data" chunk size field is set to
// |data.size()|, regardless of whether that is a multiple of the frame size.
std::vector<uint8> CreateWav(uint16 format_code, uint16 number_of_channels,
                             uint16 bits_per_sample,
                             const std::vector<uint8>& data) {
  const uint32 kSampleRate = 44100;
  const uint16 block_align = number_of_channels * bits_per_sample / 8;

  std::vector<uint8> wav;
  AppendFourCC(&wav, "RIFF");
  // RIFF chunk size: "WAVE" + "fmt " chunk (8 + 16) + "data" chunk (8 + data).
  AppendUint32LE(&wav, static_cast<uint32>(4 + 24 + 8 + data.size()));
  AppendFourCC(&wav, "WAVE");

  AppendFourCC(&wav, "fmt ");
  AppendUint32LE(&wav, 16);
  AppendUint16LE(&wav, format_code);
  AppendUint16LE(&wav, number_of_channels);
  AppendUint32LE(&wav, kSampleRate);
  AppendUint32LE(&wav, kSampleRate * block_align);
  AppendUint16LE(&wav, block_align);
  AppendUint16LE(&wav, bits_per_sample);

  AppendFourCC(&wav, "data");
  AppendUint32LE(&wav, static_cast<uint32>(data.size()));
  wav.insert(wav.end(), data.begin(), data.end());
  return wav;
}

// Encodes int16 samples as 16-bit PCM bytes.
std::vector<uint8> Int16SamplesToBytes(const std::vector<int16>& samples) {
  std::vector<uint8> bytes;
  for (int16 sample : samples) {
    AppendUint16LE(&bytes, static_cast<uint16>(sample));
  }
  return bytes;
}

// Encodes float samples as 32-bit IEEE float bytes.
std::vector<uint8> FloatSamplesToBytes(const std::vector<float>& samples) {
  std::vector<uint8> bytes;
  for (float sample : samples) {
    uint32 sample_as_uint32;
    memcpy(&sample_as_uint32, &sample, sizeof(sample_as_uint32));
    AppendUint32LE(&bytes, sample_as_uint32);
  }
  return bytes;
}

// A well-formed 16-bit stereo file is read with all of its samples.
TEST(AudioFileReaderWAVTest, ParsesInt16Wav) {
  const std::vector<int16> samples = {1, -1, 2, -2, 3, -3};
  std::vector<uint8> wav =
      CreateWav(kFormatCodePCM, 2, 16, Int16SamplesToBytes(samples));

  std::unique_ptr<AudioFileReader> reader =
      AudioFileReaderWAV::TryCreate(wav.data(), wav.size(), kSampleTypeInt16);
  ASSERT_TRUE(reader);
  EXPECT_EQ(2, reader->number_of_channels());
  EXPECT_EQ(3, reader->number_of_frames());

  std::unique_ptr<AudioBus> audio_bus = reader->ResetAndReturnAudioBus();
  ASSERT_TRUE(audio_bus);
  ASSERT_EQ(2u, audio_bus->channels());
  ASSERT_EQ(3u, audio_bus->frames());
  for (size_t frame = 0; frame < 3; ++frame) {
    for (size_t channel = 0; channel < 2; ++channel) {
      EXPECT_EQ(samples[frame * 2 + channel],
                audio_bus->GetInt16Sample(channel, frame));
    }
  }
}

// A "data" chunk smaller than one frame is rejected.
TEST(AudioFileReaderWAVTest, RejectsDataChunkSmallerThanOneFrame) {
  const uint16 kNumberOfChannels = 2;
  const size_t kFrameSizeInBytes = kNumberOfChannels * sizeof(int16);
  std::vector<uint8> wav =
      CreateWav(kFormatCodePCM, kNumberOfChannels, 16,
                std::vector<uint8>(kFrameSizeInBytes - 1, 0x41));

  EXPECT_FALSE(
      AudioFileReaderWAV::TryCreate(wav.data(), wav.size(), kSampleTypeInt16));
}

// A trailing partial frame is dropped when copying 16-bit samples as-is.
TEST(AudioFileReaderWAVTest, DropsPartialTrailingFrameInt16) {
  const std::vector<int16> samples = {1, -1, 2, -2, 3, -3};
  std::vector<uint8> data = Int16SamplesToBytes(samples);
  // Append 3 bytes, which is less than one 2-channel int16 frame.
  data.insert(data.end(), {0x7f, 0x7f, 0x7f});
  std::vector<uint8> wav = CreateWav(kFormatCodePCM, 2, 16, data);

  std::unique_ptr<AudioFileReader> reader =
      AudioFileReaderWAV::TryCreate(wav.data(), wav.size(), kSampleTypeInt16);
  ASSERT_TRUE(reader);
  EXPECT_EQ(3, reader->number_of_frames());

  std::unique_ptr<AudioBus> audio_bus = reader->ResetAndReturnAudioBus();
  ASSERT_TRUE(audio_bus);
  ASSERT_EQ(3u, audio_bus->frames());
  for (size_t frame = 0; frame < 3; ++frame) {
    for (size_t channel = 0; channel < 2; ++channel) {
      EXPECT_EQ(samples[frame * 2 + channel],
                audio_bus->GetInt16Sample(channel, frame));
    }
  }
}

// A trailing partial frame is dropped when copying float samples as-is.
TEST(AudioFileReaderWAVTest, DropsPartialTrailingFrameFloat32) {
  const std::vector<float> samples = {0.5f, -0.5f, 0.25f, -0.25f};
  std::vector<uint8> data = FloatSamplesToBytes(samples);
  // Append 7 bytes, which is less than one 2-channel float32 frame.
  data.insert(data.end(), 7, 0x7f);
  std::vector<uint8> wav = CreateWav(kFormatCodeFloat, 2, 32, data);

  std::unique_ptr<AudioFileReader> reader =
      AudioFileReaderWAV::TryCreate(wav.data(), wav.size(), kSampleTypeFloat32);
  ASSERT_TRUE(reader);
  EXPECT_EQ(2, reader->number_of_frames());

  std::unique_ptr<AudioBus> audio_bus = reader->ResetAndReturnAudioBus();
  ASSERT_TRUE(audio_bus);
  ASSERT_EQ(2u, audio_bus->frames());
  for (size_t frame = 0; frame < 2; ++frame) {
    for (size_t channel = 0; channel < 2; ++channel) {
      EXPECT_EQ(samples[frame * 2 + channel],
                audio_bus->GetFloat32Sample(channel, frame));
    }
  }
}

// A trailing partial frame is dropped when converting 16-bit samples to float.
TEST(AudioFileReaderWAVTest, DropsPartialTrailingFrameWhenConverting) {
  const std::vector<int16> samples = {16384, -16384};
  std::vector<uint8> data = Int16SamplesToBytes(samples);
  data.push_back(0x7f);
  std::vector<uint8> wav = CreateWav(kFormatCodePCM, 2, 16, data);

  std::unique_ptr<AudioFileReader> reader =
      AudioFileReaderWAV::TryCreate(wav.data(), wav.size(), kSampleTypeFloat32);
  ASSERT_TRUE(reader);
  EXPECT_EQ(1, reader->number_of_frames());

  std::unique_ptr<AudioBus> audio_bus = reader->ResetAndReturnAudioBus();
  ASSERT_TRUE(audio_bus);
  ASSERT_EQ(1u, audio_bus->frames());
  EXPECT_GT(audio_bus->GetFloat32Sample(0, 0), 0.f);
  EXPECT_LT(audio_bus->GetFloat32Sample(1, 0), 0.f);
}

// A "data" chunk whose 32-bit size wraps around `offset + chunk_size` in
// ParseChunks() must be rejected instead of reaching ParseWAV_data().
TEST(AudioFileReaderWAVTest, RejectsDataChunkSizeWraparound) {
  std::vector<uint8> wav =
      CreateWav(kFormatCodePCM, 2, 16, Int16SamplesToBytes({1, -1}));
  // In CreateWav(), the "data" chunk header is at offset 36 and its payload
  // starts at offset 44, so 0xffffffe0 wraps uint32(44 + chunk_size) to 12.
  const size_t kDataChunkSizeOffset = 40;
  const uint32 kWrappingChunkSize = 0xffffffe0u;
  wav[kDataChunkSizeOffset] = kWrappingChunkSize & 0xff;
  wav[kDataChunkSizeOffset + 1] = (kWrappingChunkSize >> 8) & 0xff;
  wav[kDataChunkSizeOffset + 2] = (kWrappingChunkSize >> 16) & 0xff;
  wav[kDataChunkSizeOffset + 3] = (kWrappingChunkSize >> 24) & 0xff;

  EXPECT_FALSE(
      AudioFileReaderWAV::TryCreate(wav.data(), wav.size(), kSampleTypeInt16));
}

// An unknown chunk whose 32-bit size wraps `offset + chunk_size` backward in
// ParseChunks() must abort chunk parsing instead of jumping to another offset.
TEST(AudioFileReaderWAVTest, RejectsUnknownChunkSizeWraparound) {
  std::vector<uint8> wav;
  AppendFourCC(&wav, "RIFF");
  // Large enough to cover bytes [8, 48) in a forged wraparound pass to "data",
  // while remaining within size - 8.
  AppendUint32LE(&wav, 40);
  AppendFourCC(&wav, "WAVE");

  // Bytes 12..35: valid 2-channel 16-bit "fmt " chunk.
  AppendFourCC(&wav, "fmt ");
  AppendUint32LE(&wav, 16);
  AppendUint16LE(&wav, kFormatCodePCM);
  AppendUint16LE(&wav, 2);
  AppendUint32LE(&wav, 44100);
  AppendUint32LE(&wav, 44100 * 4);
  AppendUint16LE(&wav, 4);
  AppendUint16LE(&wav, 16);

  // Bytes 36..47: "JUNK" chunk whose payload starts at offset 44 and whose
  // crafted chunk size wraps uint32(44 + chunk_size) back to offset 0.
  AppendFourCC(&wav, "JUNK");
  AppendUint32LE(&wav, 0xffffffd4u);
  wav.insert(wav.end(), 4, 0x00);

  // Bytes 48..59: valid "data" chunk with one complete frame.
  AppendFourCC(&wav, "data");
  AppendUint32LE(&wav, 4);
  const std::vector<uint8> one_frame = Int16SamplesToBytes({1, -1});
  wav.insert(wav.end(), one_frame.begin(), one_frame.end());

  EXPECT_FALSE(
      AudioFileReaderWAV::TryCreate(wav.data(), wav.size(), kSampleTypeInt16));
}

}  // namespace
}  // namespace audio
}  // namespace cobalt
