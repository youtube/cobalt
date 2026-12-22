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

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <list>
#include <mutex>
#include <vector>

#include "starboard/common/log.h"
#include "starboard/common/time.h"

namespace starboard {
namespace {

const int64_t kMaxAllowedSkew = 5'000;  // 5ms
// Upper bound past |seek_to_time_| within which two consecutive increasing
// OnFrameRendered callbacks unlock tunnel-mode post-seek tracking if the first
// post-seek frame was dropped. Keeps stale pre-seek callbacks seconds ahead
// from unlocking tracking on backward seeks.
const int64_t kMaxTunnelUnlockWindowUs = 250'000;  // 250ms

// TODO: b/409362474 - Add unit test once starboard unittests are enable on
// Android.
void RemoveUnexpectedRenderedFrames(const std::list<int64_t>& frames_to_render,
                                    std::vector<int64_t>* rendered_frames) {
  SB_CHECK(rendered_frames);
  if (rendered_frames->empty()) {
    return;
  }
  if (frames_to_render.empty()) {
    SB_LOG(WARNING) << "There should be no frames to render, though there are "
                       "rendered frames: count="
                    << rendered_frames->size();
    rendered_frames->clear();
    return;
  }

  const int64_t min_valid_rendered_frame =
      std::max<int64_t>(0, frames_to_render.front() - kMaxAllowedSkew);
  const int64_t max_valid_rendered_frame =
      frames_to_render.back() + kMaxAllowedSkew;
  auto is_not_expected = [min_valid_rendered_frame,
                          max_valid_rendered_frame](int64_t timestamp) {
    return timestamp < min_valid_rendered_frame ||
           max_valid_rendered_frame < timestamp;
  };

  auto to_remove = std::remove_if(rendered_frames->begin(),
                                  rendered_frames->end(), is_not_expected);
  const int removed_rendered_frames =
      std::distance(to_remove, rendered_frames->end());
  rendered_frames->erase(to_remove, rendered_frames->end());

  if (removed_rendered_frames > 0) {
    SB_LOG(WARNING)
        << "Removed unexpected timestamps. This can happen during "
           "seek, since flushed frames are reported to be as rendered frames "
           "on Android 14+: # of removed timestamps="
        << removed_rendered_frames;
  }
}
}  // namespace

int64_t VideoFrameTracker::seek_to_time() const {
  return seek_to_time_;
}

void VideoFrameTracker::OnInputBuffer(int64_t timestamp) {
  SB_CHECK(thread_checker_.CalledOnValidThread());

  if (frames_to_be_rendered_.empty()) {
    frames_to_be_rendered_.push_back(timestamp);
    return;
  }

  if (frames_to_be_rendered_.size() >
      static_cast<size_t>(max_pending_frames_size_)) {
    // OnFrameRendered() is only available after API level 23.  Cap the size
    // of |frames_to_be_rendered_| in case OnFrameRendered() is not available.
    SB_LOG(WARNING) << "VideoFrameTracker capacity exceeded ("
                    << max_pending_frames_size_
                    << " frames). Evicting oldest frame with timestamp: "
                    << frames_to_be_rendered_.front();
    frames_to_be_rendered_.pop_front();
  }

  // Sort by |timestamp|, because |timestamp| won't be monotonic if there are
  // B frames.
  for (auto it = frames_to_be_rendered_.end();
       it != frames_to_be_rendered_.begin();) {
    it--;
    if (*it < timestamp) {
      frames_to_be_rendered_.emplace(++it, timestamp);
      return;
    } else if (*it == timestamp) {
      SB_LOG(WARNING) << "feed video AU with same time stamp " << timestamp;
      return;
    }
  }

  frames_to_be_rendered_.emplace_front(timestamp);
}

void VideoFrameTracker::OnFrameReleased(int64_t frame_timestamp,
                                        int64_t release_system_time_us) {
  std::lock_guard lock(rendered_frames_mutex_);
  if (!first_post_seek_release_us_.has_value()) {
    first_post_seek_release_us_ = release_system_time_us;
  }
  if (!max_released_pts_after_seek_.has_value() ||
      frame_timestamp > *max_released_pts_after_seek_) {
    max_released_pts_after_seek_ = frame_timestamp;
  }
}

void VideoFrameTracker::OnFrameRendered(int64_t frame_timestamp,
                                        int64_t render_at_system_time_ns) {
  std::lock_guard lock(rendered_frames_mutex_);
  if (ignore_stale_rendered_frames_after_seek_ && has_seeked_) {
    const int64_t render_at_system_time_us =
        render_at_system_time_ns > 0 ? render_at_system_time_ns / 1'000 : 0;
    if (track_frame_releases_) {
      // Non-tunnel mode: reject callbacks that arrive before any post-seek
      // frame was released, were rendered prior to the first post-seek release,
      // or carry a PTS beyond the highest frame released since Seek().
      if (!first_post_seek_release_us_.has_value() ||
          !max_released_pts_after_seek_.has_value()) {
        return;
      }
      if (render_at_system_time_us > 0 &&
          render_at_system_time_us < *first_post_seek_release_us_) {
        return;
      }
      if (frame_timestamp > *max_released_pts_after_seek_ + kMaxAllowedSkew) {
        return;
      }
    } else if (render_at_system_time_us > 0 &&
               render_at_system_time_us < seek_system_time_us_) {
      // Tunnel mode: reject callbacks rendered before Seek().
      return;
    }
  }
  rendered_frames_on_decoder_thread_.push_back(frame_timestamp);
}

void VideoFrameTracker::Seek(int64_t seek_to_time) {
  SB_CHECK(thread_checker_.CalledOnValidThread());

  // Ensure that all dropped frames before seeking are captured.
  UpdateDroppedFrames();

  frames_to_be_rendered_.clear();
  seek_to_time_ = seek_to_time;
  pending_post_seek_rendered_timestamp_.reset();
  {
    std::lock_guard lock(rendered_frames_mutex_);
    rendered_frames_on_decoder_thread_.clear();
    has_seeked_ = true;
    seek_system_time_us_ = CurrentMonotonicTime();
    first_post_seek_release_us_.reset();
    max_released_pts_after_seek_.reset();
  }
  // When |track_frame_releases_| is enabled, stale pre-seek callbacks are
  // filtered directly in OnFrameRendered() using release timestamps and max
  // released PTS, so tracking never wedges if frame 0 is dropped.
  if (ignore_stale_rendered_frames_after_seek_ && !track_frame_releases_) {
    awaiting_first_frame_after_seek_ = true;
  } else {
    awaiting_first_frame_after_seek_ = false;
  }
}

int VideoFrameTracker::UpdateAndGetDroppedFrames() {
  SB_CHECK(thread_checker_.CalledOnValidThread());
  UpdateDroppedFrames();
  return dropped_frames_;
}

void VideoFrameTracker::UpdateDroppedFrames() {
  SB_CHECK(thread_checker_.CalledOnValidThread());

  {
    std::lock_guard lock(rendered_frames_mutex_);
    rendered_frames_on_tracker_thread_.swap(rendered_frames_on_decoder_thread_);
  }

  while (!frames_to_be_rendered_.empty() &&
         frames_to_be_rendered_.front() < seek_to_time_) {
    // It is possible that the initial frame rendered time is before the
    // seek to time, when the platform decides to render a frame earlier
    // than the seek to time during preroll. This shouldn't be an issue
    // after we align seek time to the next video key frame.
    frames_to_be_rendered_.pop_front();
  }

  RemoveUnexpectedRenderedFrames(frames_to_be_rendered_,
                                 &rendered_frames_on_tracker_thread_);

  // Loop over all timestamps from OnFrameRendered and compare against ones from
  // OnInputBuffer.
  for (auto rendered_timestamp : rendered_frames_on_tracker_thread_) {
    auto to_render_timestamp = frames_to_be_rendered_.begin();
    // Loop over all frames to render until we've caught up to the timestamp of
    // the last rendered frame.
    while (to_render_timestamp != frames_to_be_rendered_.end() &&
           !(*to_render_timestamp - rendered_timestamp > kMaxAllowedSkew)) {
      if (std::abs(*to_render_timestamp - rendered_timestamp) <=
          kMaxAllowedSkew) {
        // This frame was rendered, remove it from frames_to_be_rendered_.
        awaiting_first_frame_after_seek_ = false;
        pending_post_seek_rendered_timestamp_.reset();
        to_render_timestamp = frames_to_be_rendered_.erase(to_render_timestamp);
      } else {
        // Here we know rendered_timestamp - *to_render_timestamp >
        // kMaxAllowedSkew, because the while loop condition guarantees
        // *to_render_timestamp - rendered_timestamp <= kMaxAllowedSkew.
        if (awaiting_first_frame_after_seek_) {
          // Tunnel-mode fallback: ignore stale pre-seek callbacks, but if the
          // initial post-seek frame was dropped, unlock once two consecutive
          // increasing callbacks arrive near |seek_to_time_| so stale pre-seek
          // callbacks seconds ahead cannot falsely unlock tracking.
          if (rendered_timestamp <= seek_to_time_ + kMaxTunnelUnlockWindowUs) {
            if (pending_post_seek_rendered_timestamp_.has_value() &&
                rendered_timestamp >
                    *pending_post_seek_rendered_timestamp_ + kMaxAllowedSkew) {
              const int64_t first_rendered =
                  *pending_post_seek_rendered_timestamp_;
              awaiting_first_frame_after_seek_ = false;
              pending_post_seek_rendered_timestamp_.reset();
              while (to_render_timestamp != frames_to_be_rendered_.end() &&
                     *to_render_timestamp < first_rendered - kMaxAllowedSkew) {
                SB_LOG(WARNING)
                    << "Video frame dropped:" << *to_render_timestamp
                    << ", current frame timestamp:" << first_rendered
                    << ", frames in the backlog:"
                    << frames_to_be_rendered_.size();
                ++dropped_frames_;
                to_render_timestamp =
                    frames_to_be_rendered_.erase(to_render_timestamp);
              }
              if (to_render_timestamp != frames_to_be_rendered_.end() &&
                  std::abs(*to_render_timestamp - first_rendered) <=
                      kMaxAllowedSkew) {
                to_render_timestamp =
                    frames_to_be_rendered_.erase(to_render_timestamp);
              }
              continue;
            }
            pending_post_seek_rendered_timestamp_ = rendered_timestamp;
          }
          break;
        }
        // The rendered frame is too far ahead. The to_render_timestamp frame
        // was dropped.
        SB_LOG(WARNING) << "Video frame dropped:" << *to_render_timestamp
                        << ", current frame timestamp:" << rendered_timestamp
                        << ", frames in the backlog:"
                        << frames_to_be_rendered_.size();
        ++dropped_frames_;
        to_render_timestamp = frames_to_be_rendered_.erase(to_render_timestamp);
      }
    }
  }

  rendered_frames_on_tracker_thread_.clear();
}

}  // namespace starboard
