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

#include "third_party/blink/renderer/modules/cobalt/mediasource/video_playback_quality_extensions.h"

#include <cstdint>
#include <optional>

#include "testing/gtest/include/gtest/gtest.h"
#include "third_party/blink/renderer/core/testing/page_test_base.h"
#include "third_party/blink/renderer/modules/mediasource/video_playback_quality.h"
#include "third_party/blink/renderer/platform/testing/empty_web_media_player.h"

namespace blink {
namespace {

class VideoPlaybackQualityExtensionsTest : public PageTestBase {};

TEST_F(VideoPlaybackQualityExtensionsTest, ReturnsNulloptWhenUnavailable) {
  auto* quality = MakeGarbageCollected<VideoPlaybackQuality>(
      GetDocument(), /*total_video_frames=*/10, /*dropped_video_frames=*/1,
      /*corrupted_video_frames=*/0);

  EXPECT_EQ(quality->totalVideoFrames(), 10u);
  EXPECT_EQ(quality->droppedVideoFrames(), 1u);
  EXPECT_EQ(quality->corruptedVideoFrames(), 0u);
  EXPECT_EQ(VideoPlaybackQualityExtensions::decodedVideoFrames(*quality),
            std::nullopt);
  EXPECT_EQ(VideoPlaybackQualityExtensions::presentedVideoFrames(*quality),
            std::nullopt);
  EXPECT_TRUE(
      VideoPlaybackQualityExtensions::presentedVideoFramesAccuracy(*quality)
          .IsNull());
}

TEST_F(VideoPlaybackQualityExtensionsTest,
       ReturnsExact64BitCountersWhenAvailable) {
  constexpr uint64_t kLargeDecoded = (uint64_t{1} << 33) + 123;
  constexpr uint64_t kLargePresented = (uint64_t{1} << 33) + 99;
  auto* quality = MakeGarbageCollected<VideoPlaybackQuality>(
      GetDocument(), /*total_video_frames=*/100, /*dropped_video_frames=*/2,
      /*corrupted_video_frames=*/0, kLargeDecoded, kLargePresented, uint8_t{1});

  EXPECT_EQ(VideoPlaybackQualityExtensions::decodedVideoFrames(*quality),
            kLargeDecoded);
  EXPECT_EQ(VideoPlaybackQualityExtensions::presentedVideoFrames(*quality),
            kLargePresented);
  EXPECT_EQ(
      VideoPlaybackQualityExtensions::presentedVideoFramesAccuracy(*quality),
      "exact");
}

TEST_F(VideoPlaybackQualityExtensionsTest,
       PreservesZeroAndTunnelModeNullSemantics) {
  auto* zero_quality = MakeGarbageCollected<VideoPlaybackQuality>(
      GetDocument(), /*total_video_frames=*/0, /*dropped_video_frames=*/0,
      /*corrupted_video_frames=*/0, uint64_t{0}, std::nullopt);

  EXPECT_EQ(VideoPlaybackQualityExtensions::decodedVideoFrames(*zero_quality),
            0u);
  EXPECT_EQ(VideoPlaybackQualityExtensions::presentedVideoFrames(*zero_quality),
            std::nullopt);
  EXPECT_TRUE(VideoPlaybackQualityExtensions::presentedVideoFramesAccuracy(
                  *zero_quality)
                  .IsNull());

  auto* tunnel_quality = MakeGarbageCollected<VideoPlaybackQuality>(
      GetDocument(), /*total_video_frames=*/50, /*dropped_video_frames=*/0,
      /*corrupted_video_frames=*/0, std::nullopt, uint64_t{48}, uint8_t{1});

  EXPECT_EQ(VideoPlaybackQualityExtensions::decodedVideoFrames(*tunnel_quality),
            std::nullopt);
  EXPECT_EQ(
      VideoPlaybackQualityExtensions::presentedVideoFrames(*tunnel_quality),
      48u);
  EXPECT_EQ(VideoPlaybackQualityExtensions::presentedVideoFramesAccuracy(
                *tunnel_quality),
            "exact");
}

TEST_F(VideoPlaybackQualityExtensionsTest,
       PresentedVideoFramesAccuracyMapsValuesAndNullsWhenPresentedAbsent) {
  auto* exact_quality = MakeGarbageCollected<VideoPlaybackQuality>(
      GetDocument(), 10, 0, 0, uint64_t{10}, uint64_t{10}, uint8_t{1});
  EXPECT_EQ(VideoPlaybackQualityExtensions::presentedVideoFramesAccuracy(
                *exact_quality),
            "exact");

  auto* lower_bound_quality = MakeGarbageCollected<VideoPlaybackQuality>(
      GetDocument(), 10, 0, 0, uint64_t{10}, uint64_t{3}, uint8_t{2});
  EXPECT_EQ(VideoPlaybackQualityExtensions::presentedVideoFramesAccuracy(
                *lower_bound_quality),
            "lower-bound");

  auto* unknown_quality = MakeGarbageCollected<VideoPlaybackQuality>(
      GetDocument(), 10, 0, 0, uint64_t{10}, uint64_t{10}, uint8_t{0});
  EXPECT_TRUE(VideoPlaybackQualityExtensions::presentedVideoFramesAccuracy(
                  *unknown_quality)
                  .IsNull());

  auto* invalid_enum_quality = MakeGarbageCollected<VideoPlaybackQuality>(
      GetDocument(), 10, 0, 0, uint64_t{10}, uint64_t{10}, uint8_t{99});
  EXPECT_TRUE(VideoPlaybackQualityExtensions::presentedVideoFramesAccuracy(
                  *invalid_enum_quality)
                  .IsNull());

  // Accuracy must always be null when presentedVideoFrames is null.
  auto* null_presented_quality = MakeGarbageCollected<VideoPlaybackQuality>(
      GetDocument(), 10, 0, 0, uint64_t{10}, std::nullopt, uint8_t{1});
  EXPECT_TRUE(VideoPlaybackQualityExtensions::presentedVideoFramesAccuracy(
                  *null_presented_quality)
                  .IsNull());
}

class StubWebMediaPlayer : public EmptyWebMediaPlayer {
 public:
  unsigned DecodedFrameCount() const override { return 30; }
  unsigned DroppedFrameCount() const override { return 3; }
  unsigned CorruptedFrameCount() const override { return 1; }
};

TEST_F(VideoPlaybackQualityExtensionsTest,
       DefaultSnapshotFallbackPreservesStandardCountersAndNullStarboardFields) {
  StubWebMediaPlayer player;
  const WebMediaPlayer::VideoPlaybackQualityMetrics metrics =
      player.GetVideoPlaybackQualityMetrics();

  auto* quality = MakeGarbageCollected<VideoPlaybackQuality>(
      GetDocument(), metrics.total_video_frames, metrics.dropped_video_frames,
      metrics.corrupted_video_frames, metrics.starboard_decoded_video_frames,
      metrics.starboard_presented_video_frames,
      metrics.starboard_presented_video_frames_accuracy);

  EXPECT_EQ(quality->totalVideoFrames(), 30u);
  EXPECT_EQ(quality->droppedVideoFrames(), 3u);
  EXPECT_EQ(quality->corruptedVideoFrames(), 1u);
  EXPECT_EQ(VideoPlaybackQualityExtensions::decodedVideoFrames(*quality),
            std::nullopt);
  EXPECT_EQ(VideoPlaybackQualityExtensions::presentedVideoFrames(*quality),
            std::nullopt);
  EXPECT_TRUE(
      VideoPlaybackQualityExtensions::presentedVideoFramesAccuracy(*quality)
          .IsNull());
}

}  // namespace
}  // namespace blink
