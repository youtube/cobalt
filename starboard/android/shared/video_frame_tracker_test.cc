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

#include "starboard/common/time.h"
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
  video_frame_tracker.OnFrameRendered(4'200'000,
                                      /*render_at_system_time_ns=*/50'000'000);
  video_frame_tracker.OnFrameRendered(4'216'667,
                                      /*render_at_system_time_ns=*/66'667'000);

  // Release the initial post-seek burst (frames 0..3) starting at t=100ms.
  video_frame_tracker.OnFrameReleased(0, /*release_system_time_us=*/100'000);
  video_frame_tracker.OnFrameReleased(16'667, 100'100);
  video_frame_tracker.OnFrameReleased(33'334, 100'200);
  video_frame_tracker.OnFrameReleased(50'001, 100'300);

  // Reject a PTS inside the input window but beyond all releases, even with
  // a recent render time or no system timestamp.
  video_frame_tracker.OnFrameRendered(4'200'000,
                                      /*render_at_system_time_ns=*/120'000'000);
  video_frame_tracker.OnFrameRendered(4'216'667);

  // A burst of stale callbacks from before the first release follows.
  for (int i = 0; i < 9; ++i) {
    video_frame_tracker.OnFrameRendered(
        4'200'000 + i * 16'667,
        /*render_at_system_time_ns=*/(70'000 + i * 2'000) * 1'000);
  }
  EXPECT_EQ(video_frame_tracker.UpdateAndGetDroppedFrames(), 0);

  // SurfaceFlinger drops frame 0 (lead=1) and renders frame 1, then drops
  // frame 2 and renders frame 3. Tracking must NOT wedge on dropped frame 0.
  video_frame_tracker.OnFrameRendered(16'667,
                                      /*render_at_system_time_ns=*/117'000'000);
  EXPECT_EQ(video_frame_tracker.UpdateAndGetDroppedFrames(), 1);

  video_frame_tracker.OnFrameRendered(50'001,
                                      /*render_at_system_time_ns=*/150'000'000);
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

  // Neither callback can be for this frame: the first predates all releases
  // and the second falls between the releases of frames 1 and 2.
  video_frame_tracker.OnFrameRendered(33'334,
                                      /*render_at_system_time_ns=*/180'000'000);
  video_frame_tracker.OnFrameRendered(33'334,
                                      /*render_at_system_time_ns=*/200'150'000);
  EXPECT_EQ(video_frame_tracker.UpdateAndGetDroppedFrames(), 0);

  // Real post-seek frames render at >= 200ms without false drops.
  video_frame_tracker.OnFrameRendered(0,
                                      /*render_at_system_time_ns=*/216'000'000);
  video_frame_tracker.OnFrameRendered(16'667,
                                      /*render_at_system_time_ns=*/233'000'000);
  video_frame_tracker.OnFrameRendered(33'334,
                                      /*render_at_system_time_ns=*/250'000'000);
  EXPECT_EQ(video_frame_tracker.UpdateAndGetDroppedFrames(), 0);
}

TEST(VideoFrameTrackerTest, ReleaseTrackingRequiresAReleaseSinceLastSeek) {
  VideoFrameTracker tracker(/*max_pending_frames_size=*/100,
                            /*ignore_stale_rendered_frames_after_seek=*/true,
                            /*track_frame_releases=*/true);
  tracker.Seek(0);
  tracker.OnFrameReleased(20'000, 100'000);
  tracker.Seek(0);
  tracker.OnInputBuffer(0);
  tracker.OnInputBuffer(20'000);
  tracker.OnInputBuffer(40'000);
  tracker.OnFrameReleased(0, 200'000);
  tracker.OnFrameReleased(40'000, 200'100);

  // The old callback is below the latest release but has no matching release.
  tracker.OnFrameRendered(20'000);
  EXPECT_EQ(tracker.UpdateAndGetDroppedFrames(), 0);
  tracker.OnFrameRendered(0);
  tracker.OnFrameRendered(40'000);
  EXPECT_EQ(tracker.UpdateAndGetDroppedFrames(), 1);
}

TEST(VideoFrameTrackerTest, ReleaseTrackingBoundsReleaseHistoryToCapacity) {
  VideoFrameTracker tracker(/*max_pending_frames_size=*/2,
                            /*ignore_stale_rendered_frames_after_seek=*/true,
                            /*track_frame_releases=*/true);
  tracker.Seek(0);
  tracker.OnInputBuffer(0);
  tracker.OnInputBuffer(10'000);
  tracker.OnInputBuffer(20'000);

  // The third release evicts the oldest one from the bounded history.
  tracker.OnFrameReleased(0, /*release_system_time_us=*/100'000);
  tracker.OnFrameReleased(10'000, /*release_system_time_us=*/100'100);
  tracker.OnFrameReleased(20'000, /*release_system_time_us=*/100'200);

  // A callback for the evicted release no longer matches a release.
  tracker.OnFrameRendered(0, /*render_at_system_time_ns=*/116'000'000);
  EXPECT_EQ(tracker.UpdateAndGetDroppedFrames(), 0);

  // Callbacks for the retained releases still match, so frame 0 is dropped.
  tracker.OnFrameRendered(10'000, /*render_at_system_time_ns=*/133'000'000);
  tracker.OnFrameRendered(20'000, /*render_at_system_time_ns=*/150'000'000);
  EXPECT_EQ(tracker.UpdateAndGetDroppedFrames(), 1);
}

TEST(VideoFrameTrackerTest, AmbiguousFirstRenderDoesNotConsumeEarlierReleases) {
  for (int64_t render_ns : {0, 115'000'000}) {
    SCOPED_TRACE(render_ns);
    VideoFrameTracker tracker(/*max_pending_frames_size=*/100,
                              /*ignore_stale_rendered_frames_after_seek=*/true,
                              /*track_frame_releases=*/true);
    tracker.Seek(0);
    for (int i = 0; i < 4; ++i) {
      tracker.OnInputBuffer(i * 16'667);
      tracker.OnFrameReleased(i * 16'667, 110'000 + i * 100);
    }
    // The old frame was still on the surface timeline when we re-released
    // the same PTS. Its render time alone cannot rule it out.
    tracker.OnFrameRendered(33'334, render_ns);
    EXPECT_EQ(tracker.UpdateAndGetDroppedFrames(), 0);
    for (int i = 0; i < 4; ++i) {
      tracker.OnFrameRendered(i * 16'667, (120'000 + i * 16'667) * 1'000);
    }
    EXPECT_EQ(tracker.UpdateAndGetDroppedFrames(), 0);
  }
}

TEST(VideoFrameTrackerTest, OverlappingSecondReleaseWaitsForConfirmation) {
  VideoFrameTracker tracker(/*max_pending_frames_size=*/100,
                            /*ignore_stale_rendered_frames_after_seek=*/true,
                            /*track_frame_releases=*/true);
  tracker.Seek(0);
  tracker.OnInputBuffer(16'667);
  tracker.OnFrameReleased(16'667, 90'000);
  tracker.Seek(0);
  tracker.OnInputBuffer(0);
  tracker.OnInputBuffer(16'667);
  tracker.OnFrameReleased(0, 100'000);
  tracker.OnFrameReleased(16'667, 100'100);
  tracker.OnFrameRendered(16'667, 101'000'000);
  EXPECT_EQ(tracker.UpdateAndGetDroppedFrames(), 0);
  tracker.OnFrameRendered(0, 102'000'000);
  tracker.OnFrameRendered(16'667, 118'667'000);
  EXPECT_EQ(tracker.UpdateAndGetDroppedFrames(), 0);
}

TEST(VideoFrameTrackerTest, NextReleaseConfirmsMultipleInitialDrops) {
  VideoFrameTracker tracker(/*max_pending_frames_size=*/100,
                            /*ignore_stale_rendered_frames_after_seek=*/true,
                            /*track_frame_releases=*/true);
  tracker.Seek(0);
  for (int i = 0; i < 5; ++i) {
    tracker.OnInputBuffer(i * 16'667);
    tracker.OnFrameReleased(i * 16'667, 100'000 + i * 100);
  }
  tracker.OnFrameRendered(33'334);
  EXPECT_EQ(tracker.UpdateAndGetDroppedFrames(), 0);
  tracker.OnFrameRendered(66'668);
  EXPECT_EQ(tracker.UpdateAndGetDroppedFrames(), 3);  // 0, 1 and 3.
}

TEST(VideoFrameTrackerTest, PreSeekRenderDoesNotCancelTunnelCandidate) {
  VideoFrameTracker tracker(/*max_pending_frames_size=*/100,
                            /*ignore_stale_rendered_frames_after_seek=*/true);
  const int64_t before_seek_ns = (CurrentMonotonicTime() - 1) * 1'000;
  tracker.Seek(0);
  for (int i = 0; i < 5; ++i) {
    tracker.OnInputBuffer(i * 16'667);
  }
  const int64_t now_us = CurrentMonotonicTime();
  tracker.OnFrameRendered(16'667, now_us * 1'000);
  EXPECT_EQ(tracker.UpdateAndGetDroppedFrames(), 0);
  tracker.OnFrameRendered(66'668, before_seek_ns);
  tracker.OnFrameRendered(33'334, (now_us + 16'667) * 1'000);
  EXPECT_EQ(tracker.UpdateAndGetDroppedFrames(), 1);
  tracker.OnFrameRendered(50'001, (now_us + 33'334) * 1'000);
  EXPECT_EQ(tracker.UpdateAndGetDroppedFrames(), 1);
}

TEST(VideoFrameTrackerTest, TunnelRejectsFarBurstAfterFirstMatch) {
  for (bool has_render_time : {false, true}) {
    SCOPED_TRACE(has_render_time);
    VideoFrameTracker tracker(/*max_pending_frames_size=*/612,
                              /*ignore_stale_rendered_frames_after_seek=*/true);
    tracker.Seek(0);
    const int64_t now_us = CurrentMonotonicTime();
    for (int i = 0; i < 360; ++i) {
      tracker.OnInputBuffer(i * 16'667);
    }
    tracker.OnFrameRendered(0, now_us * 1'000);
    EXPECT_EQ(tracker.UpdateAndGetDroppedFrames(), 0);
    for (int i = 252; i < 261; ++i) {
      tracker.OnFrameRendered(i * 16'667,
                              has_render_time ? (now_us + 25'000) * 1'000 : 0);
    }
    EXPECT_EQ(tracker.UpdateAndGetDroppedFrames(), 0);
    tracker.OnFrameRendered(16'667, (now_us + 30'000) * 1'000);
    tracker.OnFrameRendered(50'001, (now_us + 65'000) * 1'000);
    EXPECT_EQ(tracker.UpdateAndGetDroppedFrames(), 1);
  }
}

TEST(VideoFrameTrackerTest, TunnelRecoversWithSparseUntimedCallbacks) {
  VideoFrameTracker tracker(/*max_pending_frames_size=*/100,
                            /*ignore_stale_rendered_frames_after_seek=*/true);
  tracker.Seek(0);
  for (int i = 0; i < 6; ++i) {
    tracker.OnInputBuffer(i * 200'000);
  }
  tracker.OnFrameRendered(200'000);
  tracker.OnFrameRendered(600'000);
  tracker.OnFrameRendered(800'000);
  EXPECT_EQ(tracker.UpdateAndGetDroppedFrames(), 2);
}

TEST(VideoFrameTrackerTest, TunnelRecoversAtDoubleSpeed) {
  VideoFrameTracker tracker(/*max_pending_frames_size=*/100,
                            /*ignore_stale_rendered_frames_after_seek=*/true);
  tracker.Seek(0);
  const int64_t now_us = CurrentMonotonicTime();
  for (int i = 0; i < 8; ++i) {
    tracker.OnInputBuffer(i * 500'000);
  }
  // A 2x stream advances by 1 s of media in 500 ms of wall time.
  tracker.OnFrameRendered(2'000'000, (now_us + 1'000'000) * 1'000);
  tracker.OnFrameRendered(2'500'000, (now_us + 1'250'000) * 1'000);
  EXPECT_EQ(tracker.UpdateAndGetDroppedFrames(), 4);
}

TEST(VideoFrameTrackerTest, TunnelModeRecoversAfterFirstDropAtFiveFps) {
  VideoFrameTracker tracker(/*max_pending_frames_size=*/100,
                            /*ignore_stale_rendered_frames_after_seek=*/true);
  tracker.Seek(0);
  tracker.OnInputBuffer(0);
  tracker.OnInputBuffer(200'000);
  tracker.OnInputBuffer(400'000);
  tracker.OnInputBuffer(600'000);
  tracker.OnInputBuffer(800'000);

  tracker.OnFrameRendered(200'000);
  EXPECT_EQ(tracker.UpdateAndGetDroppedFrames(), 0);
  tracker.OnFrameRendered(400'000);
  tracker.OnFrameRendered(800'000);
  EXPECT_EQ(tracker.UpdateAndGetDroppedFrames(), 2);  // 0 and 600 ms.
}

TEST(VideoFrameTrackerTest, TunnelModeWindowAdvancesWithRenderTime) {
  VideoFrameTracker tracker(/*max_pending_frames_size=*/100,
                            /*ignore_stale_rendered_frames_after_seek=*/true);
  tracker.Seek(0);
  const int64_t now_us = CurrentMonotonicTime();
  tracker.OnInputBuffer(0);
  tracker.OnInputBuffer(100'000);
  tracker.OnInputBuffer(200'000);
  tracker.OnInputBuffer(300'000);
  tracker.OnInputBuffer(400'000);

  // Both callbacks are past the initial window, but not ahead of playback.
  tracker.OnFrameRendered(300'000, (now_us + 300'000) * 1'000);
  tracker.OnFrameRendered(400'000, (now_us + 400'000) * 1'000);
  EXPECT_EQ(tracker.UpdateAndGetDroppedFrames(), 3);
}

TEST(VideoFrameTrackerTest, TunnelModeIgnoresCallbacksBetweenQueuedFrames) {
  VideoFrameTracker tracker(/*max_pending_frames_size=*/100,
                            /*ignore_stale_rendered_frames_after_seek=*/true);
  tracker.Seek(0);
  tracker.OnInputBuffer(0);
  tracker.OnInputBuffer(100'000);
  tracker.OnInputBuffer(200'000);

  tracker.OnFrameRendered(20'000);
  tracker.OnFrameRendered(40'000);
  EXPECT_EQ(tracker.UpdateAndGetDroppedFrames(), 0);
  tracker.OnFrameRendered(0);
  tracker.OnFrameRendered(200'000);
  EXPECT_EQ(tracker.UpdateAndGetDroppedFrames(), 1);
}

TEST(VideoFrameTrackerTest, TunnelModeRequiresConsecutiveMatches) {
  VideoFrameTracker tracker(/*max_pending_frames_size=*/100,
                            /*ignore_stale_rendered_frames_after_seek=*/true);
  tracker.Seek(0);
  tracker.OnInputBuffer(0);
  tracker.OnInputBuffer(50'000);
  tracker.OnInputBuffer(100'000);
  tracker.OnInputBuffer(150'000);
  tracker.OnInputBuffer(4'000'000);

  tracker.OnFrameRendered(50'000);
  tracker.OnFrameRendered(4'000'000);  // Queued but too far ahead.
  tracker.OnFrameRendered(100'000);
  tracker.OnFrameRendered(5'000'000);  // Outside the queue.
  tracker.OnFrameRendered(150'000);
  EXPECT_EQ(tracker.UpdateAndGetDroppedFrames(), 0);
  tracker.OnFrameRendered(0);
  tracker.OnFrameRendered(100'000);
  EXPECT_EQ(tracker.UpdateAndGetDroppedFrames(), 1);
}

TEST(VideoFrameTrackerTest, TunnelModeDiscardsCandidateEvictedByCapacity) {
  VideoFrameTracker tracker(/*max_pending_frames_size=*/3,
                            /*ignore_stale_rendered_frames_after_seek=*/true);
  tracker.Seek(0);
  tracker.OnInputBuffer(0);
  tracker.OnInputBuffer(10'000);
  tracker.OnInputBuffer(20'000);
  tracker.OnInputBuffer(30'000);

  // Frame 0 is dropped, so frame 10'000 only becomes a candidate.
  tracker.OnFrameRendered(10'000);
  EXPECT_EQ(tracker.UpdateAndGetDroppedFrames(), 0);

  // Exceeding the capacity evicts frames 0 and 10'000, including the
  // candidate.
  tracker.OnInputBuffer(40'000);
  tracker.OnInputBuffer(50'000);

  // The evicted candidate must not pair with the next match.
  tracker.OnFrameRendered(30'000);
  EXPECT_EQ(tracker.UpdateAndGetDroppedFrames(), 0);

  // A second increasing match unlocks tracking; frame 20'000 is dropped.
  tracker.OnFrameRendered(40'000);
  EXPECT_EQ(tracker.UpdateAndGetDroppedFrames(), 1);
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
