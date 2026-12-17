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

#include "media/mojo/mojom/pipeline_status_mojom_traits.h"

#include <cstdint>
#include <utility>
#include <vector>

#include "build/build_config.h"
#include "media/base/pipeline_status.h"
#include "media/mojo/mojom/media_types.mojom.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace media {

#if BUILDFLAG(USE_STARBOARD_MEDIA)
TEST(PipelineStatisticsStructTraitsTest, RoundTripValidStarboardMetrics) {
  for (StarboardPresentedFramesAccuracy accuracy :
       {StarboardPresentedFramesAccuracy::kUnknown,
        StarboardPresentedFramesAccuracy::kExact,
        StarboardPresentedFramesAccuracy::kLowerBound}) {
    PipelineStatistics input;
    input.audio_bytes_decoded = 1024;
    input.video_bytes_decoded = 4096;
    input.video_frames_decoded = 120;
    input.video_frames_dropped = 3;
    input.audio_memory_usage = 512;
    input.video_memory_usage = 2048;
    input.has_starboard_decoded_video_frames = true;
    input.starboard_decoded_video_frames = (uint64_t{1} << 33) + 17;
    input.has_starboard_presented_video_frames = true;
    input.starboard_presented_video_frames = (uint64_t{1} << 33) + 11;
    input.starboard_presented_video_frames_accuracy = accuracy;

    std::vector<uint8_t> data = mojom::PipelineStatistics::Serialize(&input);
    PipelineStatistics output;
    ASSERT_TRUE(
        mojom::PipelineStatistics::Deserialize(std::move(data), &output));
    EXPECT_EQ(output, input);
  }
}

TEST(PipelineStatisticsStructTraitsTest,
     RejectsOutOfRangePresentedFramesAccuracy) {
  for (int raw_accuracy : {3, 99, 255}) {
    StarboardPresentedFramesAccuracy parsed =
        StarboardPresentedFramesAccuracy::kExact;
    EXPECT_FALSE(
        (mojo::EnumTraits<mojom::StarboardPresentedFramesAccuracy,
                          StarboardPresentedFramesAccuracy>::
             FromMojom(static_cast<mojom::StarboardPresentedFramesAccuracy>(
                           raw_accuracy),
                       &parsed)))
        << "raw_accuracy=" << raw_accuracy;
  }
}
#endif  // BUILDFLAG(USE_STARBOARD_MEDIA)

}  // namespace media
