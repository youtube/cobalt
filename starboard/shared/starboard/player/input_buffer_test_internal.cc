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

#include <cstdint>
#include <vector>

#include "starboard/common/ref_counted.h"
#include "starboard/common/span.h"
#include "starboard/shared/starboard/player/input_buffer_internal.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace starboard {
namespace {

void NoOpDeallocateSample(SbPlayer, void*, const void*) {}

SbPlayerSampleInfo MakeAudioSampleInfo(const uint8_t* data, int size) {
  SbPlayerSampleInfo sample_info = {};
  sample_info.type = kSbMediaTypeAudio;
  sample_info.buffer = data;
  sample_info.buffer_size = size;
  sample_info.timestamp = 1'000'000;
  sample_info.audio_sample_info.stream_info.codec = kSbMediaAudioCodecAac;
  sample_info.audio_sample_info.stream_info.mime = "";
  return sample_info;
}

TEST(InputBufferTest, AsSpan) {
  const std::vector<uint8_t> payload = {0x01, 0x02, 0x03, 0x04, 0x05};
  SbPlayerSampleInfo sample_info =
      MakeAudioSampleInfo(payload.data(), static_cast<int>(payload.size()));
  scoped_refptr<InputBuffer> input_buffer(new InputBuffer(
      &NoOpDeallocateSample, kSbPlayerInvalid, nullptr, sample_info));

  span<const uint8_t> bytes = input_buffer->as_span();
  ASSERT_EQ(bytes.size(), payload.size());
  EXPECT_EQ(bytes.data(), payload.data());
  EXPECT_EQ(bytes[0], 0x01);
  EXPECT_EQ(bytes[4], 0x05);
}

TEST(InputBufferTest, AsSpanEmpty) {
  SbPlayerSampleInfo sample_info = MakeAudioSampleInfo(nullptr, 0);
  scoped_refptr<InputBuffer> input_buffer(new InputBuffer(
      &NoOpDeallocateSample, kSbPlayerInvalid, nullptr, sample_info));

  span<const uint8_t> bytes = input_buffer->as_span();
  EXPECT_TRUE(bytes.empty());
  EXPECT_EQ(bytes.data(), nullptr);
}

TEST(InputBufferTest, AsSpanAfterSetDecryptedContent) {
  const std::vector<uint8_t> encrypted = {0xAA, 0xBB, 0xCC, 0xDD};
  SbPlayerSampleInfo sample_info =
      MakeAudioSampleInfo(encrypted.data(), static_cast<int>(encrypted.size()));
  scoped_refptr<InputBuffer> input_buffer(new InputBuffer(
      &NoOpDeallocateSample, kSbPlayerInvalid, nullptr, sample_info));

  std::vector<uint8_t> decrypted = {0x10, 0x20, 0x30, 0x40};
  input_buffer->SetDecryptedContent(decrypted);

  span<const uint8_t> bytes = input_buffer->as_span();
  ASSERT_EQ(bytes.size(), decrypted.size());
  EXPECT_NE(bytes.data(), encrypted.data());
  EXPECT_EQ(bytes[0], 0x10);
  EXPECT_EQ(bytes[3], 0x40);
}

}  // namespace
}  // namespace starboard
