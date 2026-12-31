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

#include "starboard/linux/shared/decode_target_internal.h"

#include <GLES2/gl2.h>

#include <cstdint>
#include <vector>

#include "starboard/common/size.h"
#include "starboard/decode_target.h"
#include "starboard/shared/starboard/player/filter/cpu_video_frame.h"
#include "starboard/testing/fake_graphics_context_provider.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace starboard {
namespace {

constexpr int kWidth = 16;
constexpr int kHeight = 8;
constexpr int kPlaneCount = 3;

scoped_refptr<CpuVideoFrame> CreateGrayYV12Frame() {
  static const std::vector<uint8_t> kLuma(kWidth * kHeight, 0x80);
  static const std::vector<uint8_t> kChroma(kWidth * kHeight / 4, 0x80);
  return CpuVideoFrame::CreateYV12Frame(
      /*bit_depth=*/8, Size(kWidth, kHeight),
      /*source_y_pitch_in_bytes=*/kWidth,
      /*source_uv_pitch_in_bytes=*/kWidth / 2, /*timestamp=*/0, kLuma.data(),
      kChroma.data(), kChroma.data());
}

TEST(DecodeTargetInternalTest, ReleaseDeletesTexturesOfAllPlanes) {
  FakeGraphicsContextProvider fake_graphics_context_provider;
  SbDecodeTargetGraphicsContextProvider* provider =
      fake_graphics_context_provider.decoder_target_provider();

  SbDecodeTarget decode_target =
      DecodeTargetCreate(provider, CreateGrayYV12Frame(),
                         /*decode_target=*/kSbDecodeTargetInvalid);
  ASSERT_TRUE(SbDecodeTargetIsValid(decode_target));

  SbDecodeTargetInfo info = {};
  ASSERT_TRUE(SbDecodeTargetGetInfo(decode_target, &info));
  ASSERT_EQ(info.format, kSbDecodeTargetFormat3PlaneYUVI420);

  fake_graphics_context_provider.RunOnGlesContextThread([&info] {
    for (int i = 0; i < kPlaneCount; ++i) {
      EXPECT_EQ(glIsTexture(info.planes[i].texture), GL_TRUE) << "plane " << i;
    }
  });

  DecodeTargetRelease(provider, decode_target);

  fake_graphics_context_provider.RunOnGlesContextThread([&info] {
    for (int i = 0; i < kPlaneCount; ++i) {
      EXPECT_EQ(glIsTexture(info.planes[i].texture), GL_FALSE)
          << "plane " << i << " texture leaked";
    }
  });
}

}  // namespace
}  // namespace starboard
