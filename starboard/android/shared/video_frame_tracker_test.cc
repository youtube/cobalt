// Copyright 2021 The Cobalt Authors. All Rights Reserved.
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

#include "starboard/android/shared/video_frame_tracker.h"

#include <string>

#include "testing/gtest/include/gtest/gtest.h"

namespace starboard {
namespace {

TEST(VideoFrameTrackerTest, DroppedFrameCountIsCumulative) {
  VideoFrameTracker video_frame_tracker(100);

  video_frame_tracker.OnInputBuffer(10000);
  video_frame_tracker.OnInputBuffer(20000);
  video_frame_tracker.OnInputBuffer(30000);
  video_frame_tracker.OnInputBuffer(40000);
  video_frame_tracker.OnInputBuffer(50000);
  video_frame_tracker.OnInputBuffer(60000);
  video_frame_tracker.OnInputBuffer(70000);
  video_frame_tracker.OnInputBuffer(80000);

  video_frame_tracker.OnFrameRendered(10000);
  video_frame_tracker.OnFrameRendered(20000);
  // Frame with timestamp 30000 was dropped
  video_frame_tracker.OnFrameRendered(40000);

  EXPECT_EQ(video_frame_tracker.UpdateAndGetDroppedFrames(), 1);
  video_frame_tracker.OnFrameRendered(50000);
  // Frame with timestamp 60000 was dropped
  video_frame_tracker.OnFrameRendered(70000);
  // Frame with timestamp 80000 is not rendered and not dropped.

  EXPECT_EQ(video_frame_tracker.UpdateAndGetDroppedFrames(), 2);
}

TEST(VideoFrameTrackerTest, OnlySkewOverMaxAllowedShouldResultInDroppedFrame) {
  VideoFrameTracker video_frame_tracker(100);

  video_frame_tracker.OnInputBuffer(100000);
  video_frame_tracker.OnInputBuffer(200000);
  video_frame_tracker.OnInputBuffer(300000);
  video_frame_tracker.OnInputBuffer(400000);
  video_frame_tracker.OnInputBuffer(500000);
  video_frame_tracker.OnInputBuffer(600000);

  video_frame_tracker.OnFrameRendered(104999);  // 4999us late -> not dropped
  video_frame_tracker.OnFrameRendered(195001);  // 4999us early -> not dropped
  video_frame_tracker.OnFrameRendered(300000);

  EXPECT_EQ(video_frame_tracker.UpdateAndGetDroppedFrames(), 0);

  video_frame_tracker.OnFrameRendered(394999);  // 5001us early -> dropped
  video_frame_tracker.OnFrameRendered(505001);  // 5001us late -> dropped
  video_frame_tracker.OnFrameRendered(600000);

  EXPECT_EQ(video_frame_tracker.UpdateAndGetDroppedFrames(), 2);
}

TEST(VideoFrameTrackerTest, MultipleFramesDroppedAreReportedCorrectly) {
  VideoFrameTracker video_frame_tracker(100);

  video_frame_tracker.OnInputBuffer(10000);
  video_frame_tracker.OnInputBuffer(20000);
  video_frame_tracker.OnInputBuffer(30000);
  video_frame_tracker.OnInputBuffer(40000);
  video_frame_tracker.OnInputBuffer(50000);
  video_frame_tracker.OnInputBuffer(60000);
  video_frame_tracker.OnInputBuffer(70000);
  video_frame_tracker.OnInputBuffer(80000);
  video_frame_tracker.OnInputBuffer(90000);

  video_frame_tracker.OnFrameRendered(10000);
  video_frame_tracker.OnFrameRendered(20000);
  // Frame with timestamp 30000 was dropped.
  video_frame_tracker.OnFrameRendered(40000);
  // Frames with timestamp 50000, 60000, 70000, 80000 were dropped.
  video_frame_tracker.OnFrameRendered(90000);

  EXPECT_EQ(video_frame_tracker.UpdateAndGetDroppedFrames(), 5);
}

TEST(VideoFrameTrackerTest, RenderQueueIsClearedOnSeek) {
  VideoFrameTracker video_frame_tracker(100);

  video_frame_tracker.OnInputBuffer(10000);
  video_frame_tracker.OnInputBuffer(20000);
  video_frame_tracker.OnInputBuffer(30000);

  // These frames are not rendered but due to the seek below should not count as
  // dropped.
  video_frame_tracker.OnInputBuffer(40000);
  video_frame_tracker.OnInputBuffer(50000);
  video_frame_tracker.OnInputBuffer(60000);

  video_frame_tracker.OnFrameRendered(10000);
  // Frame with timestamp 20000 was dropped and should be registered.
  video_frame_tracker.OnFrameRendered(30000);
  // Frames 40000, 50000, 60000 were never rendered.

  const int64_t kSeekToTime = 90'000;  // 90ms
  video_frame_tracker.Seek(kSeekToTime);
  ASSERT_EQ(kSeekToTime, video_frame_tracker.seek_to_time());

  video_frame_tracker.OnInputBuffer(90000);
  video_frame_tracker.OnInputBuffer(100000);
  video_frame_tracker.OnInputBuffer(110000);
  video_frame_tracker.OnInputBuffer(120000);

  video_frame_tracker.OnFrameRendered(90000);
  video_frame_tracker.OnFrameRendered(100000);

  EXPECT_EQ(video_frame_tracker.UpdateAndGetDroppedFrames(), 1);
}

TEST(VideoFrameTrackerTest, UnorderedInputFramesAreHandled) {
  VideoFrameTracker video_frame_tracker(100);

  // Order of input frames should not matter as long as they are before the
  // render timestamp.
  video_frame_tracker.OnInputBuffer(20000);
  video_frame_tracker.OnInputBuffer(30000);
  video_frame_tracker.OnInputBuffer(10000);
  video_frame_tracker.OnInputBuffer(40000);
  video_frame_tracker.OnInputBuffer(60000);
  video_frame_tracker.OnInputBuffer(80000);

  video_frame_tracker.OnFrameRendered(10000);
  video_frame_tracker.OnFrameRendered(20000);
  video_frame_tracker.OnFrameRendered(30000);
  video_frame_tracker.OnFrameRendered(40000);

  // Add more input frames after the first frames are rendered.
  video_frame_tracker.OnInputBuffer(50000);
  video_frame_tracker.OnInputBuffer(70000);
  video_frame_tracker.OnInputBuffer(90000);

  EXPECT_EQ(video_frame_tracker.UpdateAndGetDroppedFrames(), 0);

  video_frame_tracker.OnFrameRendered(50000);
  video_frame_tracker.OnFrameRendered(60000);
  video_frame_tracker.OnFrameRendered(70000);
  video_frame_tracker.OnFrameRendered(80000);

  EXPECT_EQ(video_frame_tracker.UpdateAndGetDroppedFrames(), 0);
}

TEST(VideoFrameTrackerTest, StalePreSeekRenderedCallbacksAreIgnoredPostSeek) {
  VideoFrameTracker video_frame_tracker(
      /*max_pending_frames_size=*/100,
      /*ignore_stale_rendered_frames_after_seek=*/true);

  video_frame_tracker.OnInputBuffer(10000);
  video_frame_tracker.OnInputBuffer(20000);
  video_frame_tracker.OnFrameRendered(10000);

  // Seek back to 0 (e.g. looping)
  video_frame_tracker.Seek(0);

  // Post-seek new stream input buffers queued starting at 0
  video_frame_tracker.OnInputBuffer(0);
  video_frame_tracker.OnInputBuffer(10000);
  video_frame_tracker.OnInputBuffer(20000);

  // A stale OnFrameRendered callback from pre-seek flushed stream arrives
  video_frame_tracker.OnFrameRendered(20000);

  // Should NOT count as dropped frame because stale callback is ignored
  // post-seek
  EXPECT_EQ(video_frame_tracker.UpdateAndGetDroppedFrames(), 0);

  // Actual post-seek frames rendered
  video_frame_tracker.OnFrameRendered(0);
  video_frame_tracker.OnFrameRendered(10000);

  EXPECT_EQ(video_frame_tracker.UpdateAndGetDroppedFrames(), 0);
}

TEST(VideoFrameTrackerTest,
     StalePreSeekRenderedCallbackMatchingSecondFrameIsIgnoredPostSeek) {
  VideoFrameTracker video_frame_tracker(
      /*max_pending_frames_size=*/100,
      /*ignore_stale_rendered_frames_after_seek=*/true);

  video_frame_tracker.Seek(0);

  // Post-seek stream: input frames 0, 10000, 20000
  video_frame_tracker.OnInputBuffer(0);
  video_frame_tracker.OnInputBuffer(10000);
  video_frame_tracker.OnInputBuffer(20000);

  // A stale OnFrameRendered callback from pre-seek flushed stream arrives
  // with timestamp 10000 (matching the second expected frame). When checking
  // only 1 frame post-seek, this is ignored as a stale pre-seek frame.
  video_frame_tracker.OnFrameRendered(10000);
  EXPECT_EQ(video_frame_tracker.UpdateAndGetDroppedFrames(), 0);

  // When the actual first post-seek frame (0) is rendered, it unlocks normal
  // tracking.
  video_frame_tracker.OnFrameRendered(0);
  video_frame_tracker.OnFrameRendered(10000);
  EXPECT_EQ(video_frame_tracker.UpdateAndGetDroppedFrames(), 0);
}

TEST(VideoFrameTrackerTest,
     ReleaseTrackingIgnoresStaleBackwardSeekBurstAndCountsDroppedFirstFrame) {
  VideoFrameTracker video_frame_tracker(
      /*max_pending_frames_size=*/612,
      /*ignore_stale_rendered_frames_after_seek=*/true,
      /*track_frame_releases=*/true);

  video_frame_tracker.Seek(0);

  // Queue 6s of 60fps post-seek input buffers starting at 0.
  for (int i = 0; i < 360; ++i) {
    video_frame_tracker.OnInputBuffer(i * 16'667);
  }

  // Stale callbacks arriving before any post-seek frame is released are
  // ignored.
  video_frame_tracker.OnFrameRendered(4'200'000, /*render_ns=*/50'000'000);
  video_frame_tracker.OnFrameRendered(4'216'667, /*render_ns=*/66'667'000);

  // Release the initial post-seek burst (frames 0..3) starting at t=100ms.
  video_frame_tracker.OnFrameReleased(0, /*release_system_time_us=*/100'000);
  video_frame_tracker.OnFrameReleased(16'667, 100'100);
  video_frame_tracker.OnFrameReleased(33'334, 100'200);
  video_frame_tracker.OnFrameReleased(50'001, 100'300);

  // Nine consecutive stale pre-seek callbacks around 4.2s..4.35s arrive after
  // the post-seek release burst. They exceed max_released_pts_after_seek_ and
  // rendered before first_post_seek_release_us_, so all are rejected.
  for (int i = 0; i < 9; ++i) {
    video_frame_tracker.OnFrameRendered(
        4'200'000 + i * 16'667,
        /*render_at_system_time_ns=*/(70'000 + i * 2'000) * 1'000);
  }
  EXPECT_EQ(video_frame_tracker.UpdateAndGetDroppedFrames(), 0);

  // SurfaceFlinger drops frame 0 (lead=1) and renders frame 1, then drops
  // frame 2 and renders frame 3. Tracking must NOT wedge on dropped frame 0.
  video_frame_tracker.OnFrameRendered(16'667, /*render_ns=*/117'000'000);
  EXPECT_EQ(video_frame_tracker.UpdateAndGetDroppedFrames(), 1);

  video_frame_tracker.OnFrameRendered(50'001, /*render_ns=*/150'000'000);
  EXPECT_EQ(video_frame_tracker.UpdateAndGetDroppedFrames(), 2);
}

TEST(VideoFrameTrackerTest,
     ReleaseTrackingRejectsOverlappingPtsRenderedBeforePostSeekRelease) {
  VideoFrameTracker video_frame_tracker(
      /*max_pending_frames_size=*/100,
      /*ignore_stale_rendered_frames_after_seek=*/true,
      /*track_frame_releases=*/true);

  video_frame_tracker.Seek(0);
  video_frame_tracker.OnInputBuffer(0);
  video_frame_tracker.OnInputBuffer(16'667);
  video_frame_tracker.OnInputBuffer(33'334);

  // Post-seek frames 0..2 are released at t=200ms.
  video_frame_tracker.OnFrameReleased(0, /*release_system_time_us=*/200'000);
  video_frame_tracker.OnFrameReleased(16'667, 200'100);
  video_frame_tracker.OnFrameReleased(33'334, 200'200);

  // A delayed callback from a tiny backward seek overlaps PTS 33'334, but
  // its render timestamp (180ms) precedes first_post_seek_release_us_ (200ms).
  video_frame_tracker.OnFrameRendered(33'334, /*render_ns=*/180'000'000);
  EXPECT_EQ(video_frame_tracker.UpdateAndGetDroppedFrames(), 0);

  // Real post-seek frames render at >= 200ms without false drops.
  video_frame_tracker.OnFrameRendered(0, /*render_ns=*/216'000'000);
  video_frame_tracker.OnFrameRendered(16'667, /*render_ns=*/233'000'000);
  video_frame_tracker.OnFrameRendered(33'334, /*render_ns=*/250'000'000);
  EXPECT_EQ(video_frame_tracker.UpdateAndGetDroppedFrames(), 0);
}

TEST(VideoFrameTrackerTest,
     TunnelModeFallbackIgnoresFarStaleBurstAndUnlocksOnDroppedFirstFrame) {
  VideoFrameTracker video_frame_tracker(
      /*max_pending_frames_size=*/612,
      /*ignore_stale_rendered_frames_after_seek=*/true,
      /*track_frame_releases=*/false);

  video_frame_tracker.Seek(0);
  for (int i = 0; i < 360; ++i) {
    video_frame_tracker.OnInputBuffer(i * 16'667);
  }

  // Consecutive stale pre-seek callbacks far ahead of seek_to_time_ (4.2s+)
  // must NOT unlock tracking.
  for (int i = 0; i < 9; ++i) {
    video_frame_tracker.OnFrameRendered(4'200'000 + i * 16'667);
  }
  EXPECT_EQ(video_frame_tracker.UpdateAndGetDroppedFrames(), 0);

  // If frame 0 is dropped in tunnel mode, two consecutive increasing callbacks
  // near seek_to_time_ unlock tracking and count frame 0 as dropped.
  video_frame_tracker.OnFrameRendered(16'667);
  video_frame_tracker.OnFrameRendered(33'334);
  EXPECT_EQ(video_frame_tracker.UpdateAndGetDroppedFrames(), 1);

  // Subsequent interior drops are tracked normally.
  video_frame_tracker.OnFrameRendered(66'668);
  EXPECT_EQ(video_frame_tracker.UpdateAndGetDroppedFrames(), 2);
}

}  // namespace
}  // namespace starboard
