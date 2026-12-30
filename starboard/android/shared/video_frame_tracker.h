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

#ifndef STARBOARD_ANDROID_SHARED_VIDEO_FRAME_TRACKER_H_
#define STARBOARD_ANDROID_SHARED_VIDEO_FRAME_TRACKER_H_

#include <cstdint>
#include <list>
#include <mutex>
#include <optional>
#include <vector>

#include "starboard/shared/starboard/thread_checker.h"

namespace starboard {

class VideoFrameTracker {
 public:
  explicit VideoFrameTracker(
      int max_pending_frames_size,
      bool ignore_stale_rendered_frames_after_seek = false,
      bool track_frame_releases = false)
      : max_pending_frames_size_(max_pending_frames_size),
        ignore_stale_rendered_frames_after_seek_(
            ignore_stale_rendered_frames_after_seek),
        track_frame_releases_(track_frame_releases) {}

  int64_t seek_to_time() const;

  void OnInputBuffer(int64_t timestamp);

  // Called on the video output thread right before releasing a frame to the
  // surface for presentation. Thread-safe.
  void OnFrameReleased(int64_t frame_timestamp, int64_t release_system_time_us);

  // Called from MediaCodec's OnFrameRendered callback on an arbitrary thread.
  // |render_at_system_time_ns| is in the CLOCK_MONOTONIC timebase (or 0 when
  // unavailable). Thread-safe.
  void OnFrameRendered(int64_t frame_timestamp,
                       int64_t render_at_system_time_ns = 0);

  void Seek(int64_t seek_to_time);

  int UpdateAndGetDroppedFrames();

 private:
  enum class ReleaseState { kDisabled, kAwaitingFirstRender, kTracking };

  struct TimedFrame {
    int64_t timestamp;       // Media PTS in microseconds.
    int64_t system_time_us;  // Monotonic release or render time.
  };

  void UpdateDroppedFrames();
  bool ConfirmTunnelFrame(const TimedFrame& frame);
  void AccountForRenderedFrame(int64_t timestamp);

  ThreadChecker thread_checker_;

  std::list<int64_t> frames_to_be_rendered_;

  const int max_pending_frames_size_;
  const bool ignore_stale_rendered_frames_after_seek_;
  const bool track_frame_releases_;
  bool awaiting_first_frame_after_seek_ = false;
  std::optional<int64_t> pending_post_seek_rendered_timestamp_;
  int dropped_frames_ = 0;
  // Ignored callbacks, logged and reset by each UpdateDroppedFrames().
  int ignored_rendered_frames_ = 0;
  int64_t seek_to_time_ = 0;  // microseconds
  int64_t seek_system_time_us_ = 0;
  std::vector<TimedFrame> rendered_frames_on_tracker_thread_;

  std::mutex rendered_frames_mutex_;
  // Guarded by |rendered_frames_mutex_|.
  ReleaseState release_state_ = ReleaseState::kDisabled;
  bool had_pending_releases_at_seek_ = false;
  // A possible first render. Keep earlier releases until it is confirmed.
  std::optional<TimedFrame> pending_first_render_;
  int ignored_rendered_frames_on_decoder_thread_ = 0;
  std::vector<TimedFrame> rendered_frames_on_decoder_thread_;
  std::vector<TimedFrame> pending_releases_;
};

}  // namespace starboard

#endif  // STARBOARD_ANDROID_SHARED_VIDEO_FRAME_TRACKER_H_
