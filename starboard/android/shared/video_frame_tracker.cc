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
#include <mutex>
#include <utility>

#include "starboard/common/log.h"
#include "starboard/common/time.h"

namespace starboard {
namespace {

const int64_t kMaxAllowedSkew = 5'000;  // 5ms
// Allow some lead over elapsed playback time, but not a burst seconds ahead
// immediately after a backward seek.
constexpr int64_t kTunnelRenderLeadUs = 250'000;
// PlayerWorker::SetPlaybackRate caps playback at 4x. Tunnel playback can
// change speed directly on the audio track without scaling video PTS.
constexpr int64_t kMaxPlaybackRate = 4;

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
    if (pending_post_seek_rendered_timestamp_ ==
        frames_to_be_rendered_.front()) {
      pending_post_seek_rendered_timestamp_.reset();
    }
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
  if (release_state_ == ReleaseState::kDisabled || frame_timestamp < 0) {
    return;
  }
  // Some releases never get a callback. Bound the history even when the
  // platform stops reporting rendered frames entirely.
  pending_releases_.push_back({frame_timestamp, release_system_time_us});
  if (pending_releases_.size() >
      static_cast<size_t>(max_pending_frames_size_)) {
    if (pending_first_render_ && pending_first_render_->timestamp ==
                                     pending_releases_.front().timestamp) {
      pending_first_render_.reset();
    }
    pending_releases_.erase(pending_releases_.begin());
  }
}

void VideoFrameTracker::OnFrameRendered(int64_t frame_timestamp,
                                        int64_t render_at_system_time_ns) {
  int64_t render_time_us =
      render_at_system_time_ns > 0 ? render_at_system_time_ns / 1'000 : 0;
  std::lock_guard lock(rendered_frames_mutex_);
  if (release_state_ != ReleaseState::kDisabled) {
    if (frame_timestamp < 0 || pending_releases_.empty()) {
      ++ignored_rendered_frames_on_decoder_thread_;
      return;
    }
    // A pre-seek render can overlap a post-seek PTS and even occur after the
    // first release. Compare it to the release of that particular frame.
    auto distance = [frame_timestamp](const TimedFrame& frame) {
      return std::abs(frame.timestamp - frame_timestamp);
    };
    auto release =
        std::min_element(pending_releases_.begin(), pending_releases_.end(),
                         [distance](const TimedFrame& a, const TimedFrame& b) {
                           return distance(a) < distance(b);
                         });
    if (distance(*release) > kMaxAllowedSkew ||
        (render_time_us > 0 && render_time_us < release->system_time_us)) {
      ++ignored_rendered_frames_on_decoder_thread_;
      return;
    }
    if (release_state_ == ReleaseState::kAwaitingFirstRender) {
      // A surface can still present an old buffer after we release the same
      // PTS again. Don't retire earlier releases until a second increasing
      // match confirms the gap. A single initial drop can be counted right
      // away if the clock is valid and no old releases were outstanding.
      const auto skipped = release - pending_releases_.begin();
      if (pending_first_render_ &&
          pending_first_render_->timestamp < release->timestamp) {
        rendered_frames_on_decoder_thread_.push_back(*pending_first_render_);
      } else if (skipped > 1 ||
                 (skipped == 1 &&
                  (render_time_us == 0 || had_pending_releases_at_seek_))) {
        pending_first_render_ = TimedFrame{release->timestamp, render_time_us};
        return;
      }
      pending_first_render_.reset();
      release_state_ = ReleaseState::kTracking;
    }
    // Earlier releases are now accounted for as rendered or dropped.
    pending_releases_.erase(pending_releases_.begin(), release + 1);
  } else if (seek_system_time_us_ > 0 && render_time_us == 0) {
    // In tunnel mode, receipt bounds the render time when the codec omits
    // it. Capture it here, not when the player later drains the batch.
    render_time_us = CurrentMonotonicTime();
  }
  rendered_frames_on_decoder_thread_.push_back(
      {frame_timestamp, render_time_us});
}

void VideoFrameTracker::Seek(int64_t seek_to_time) {
  SB_CHECK(thread_checker_.CalledOnValidThread());

  // Ensure that all dropped frames before seeking are captured.
  UpdateDroppedFrames();

  frames_to_be_rendered_.clear();
  seek_to_time_ = seek_to_time;
  pending_post_seek_rendered_timestamp_.reset();
  awaiting_first_frame_after_seek_ =
      ignore_stale_rendered_frames_after_seek_ && !track_frame_releases_;
  std::lock_guard lock(rendered_frames_mutex_);
  rendered_frames_on_decoder_thread_.clear();
  had_pending_releases_at_seek_ = !pending_releases_.empty();
  pending_releases_.clear();
  pending_first_render_.reset();
  release_state_ =
      ignore_stale_rendered_frames_after_seek_ && track_frame_releases_
          ? ReleaseState::kAwaitingFirstRender
          : ReleaseState::kDisabled;
  seek_system_time_us_ =
      awaiting_first_frame_after_seek_ ? CurrentMonotonicTime() : 0;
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
    ignored_rendered_frames_ +=
        std::exchange(ignored_rendered_frames_on_decoder_thread_, 0);
  }

  while (!frames_to_be_rendered_.empty() &&
         frames_to_be_rendered_.front() < seek_to_time_) {
    // It is possible that the initial frame rendered time is before the
    // seek to time, when the platform decides to render a frame earlier
    // than the seek to time during preroll. This shouldn't be an issue
    // after we align seek time to the next video key frame.
    frames_to_be_rendered_.pop_front();
  }

  for (const auto& frame : rendered_frames_on_tracker_thread_) {
    // A render proven to belong to an older seek says nothing about the
    // current sequence. In particular, don't discard a valid first match.
    if (frame.system_time_us > 0 &&
        frame.system_time_us < seek_system_time_us_) {
      ++ignored_rendered_frames_;
      continue;
    }
    if (frames_to_be_rendered_.empty()) {
      pending_post_seek_rendered_timestamp_.reset();
      ++ignored_rendered_frames_;
      continue;
    }
    if (frame.timestamp < 0 ||
        frames_to_be_rendered_.front() - frame.timestamp > kMaxAllowedSkew ||
        frame.timestamp - frames_to_be_rendered_.back() > kMaxAllowedSkew) {
      pending_post_seek_rendered_timestamp_.reset();
      ++ignored_rendered_frames_;
      continue;
    }
    if (seek_system_time_us_ > 0 && !ConfirmTunnelFrame(frame)) {
      continue;
    }
    AccountForRenderedFrame(frame.timestamp);
  }
  rendered_frames_on_tracker_thread_.clear();

  if (ignored_rendered_frames_ > 0) {
    SB_LOG(WARNING) << "Ignored " << ignored_rendered_frames_
                    << " stale or unmatched OnFrameRendered callbacks.";
    ignored_rendered_frames_ = 0;
  }
}

bool VideoFrameTracker::ConfirmTunnelFrame(const TimedFrame& frame) {
  // A stale burst can arrive even after the first valid callback. Bound
  // jumps from the queue front throughout recovery, not just at startup.
  const int64_t elapsed_us = frame.system_time_us - seek_system_time_us_;
  const int64_t max_lead_us =
      elapsed_us * kMaxPlaybackRate + kTunnelRenderLeadUs;
  if (!awaiting_first_frame_after_seek_ &&
      frame.timestamp - frames_to_be_rendered_.front() <= max_lead_us) {
    return true;
  }
  int index = 0;
  for (int64_t pts : frames_to_be_rendered_) {
    // Allow two sparse matches even if both are preceded by a drop
    // (rendered indices 1 and 3). Never extend this exception to a burst.
    if (index > 3 && pts - frames_to_be_rendered_.front() > max_lead_us) {
      break;
    }
    if (pts - frame.timestamp > kMaxAllowedSkew) {
      break;
    }
    if (frame.timestamp - pts > kMaxAllowedSkew) {
      ++index;
      continue;
    }
    if (awaiting_first_frame_after_seek_ && index != 0) {
      if (!pending_post_seek_rendered_timestamp_ ||
          pts <= *pending_post_seek_rendered_timestamp_) {
        pending_post_seek_rendered_timestamp_ = pts;
        return false;
      }
      AccountForRenderedFrame(*pending_post_seek_rendered_timestamp_);
    }
    pending_post_seek_rendered_timestamp_.reset();
    awaiting_first_frame_after_seek_ = false;
    return true;
  }
  pending_post_seek_rendered_timestamp_.reset();
  ++ignored_rendered_frames_;
  return false;
}

void VideoFrameTracker::AccountForRenderedFrame(int64_t timestamp) {
  while (!frames_to_be_rendered_.empty()) {
    const int64_t pts = frames_to_be_rendered_.front();
    if (pts - timestamp > kMaxAllowedSkew) {
      break;
    }
    if (timestamp - pts > kMaxAllowedSkew) {
      SB_LOG(WARNING) << "Video frame dropped:" << pts
                      << ", current frame timestamp:" << timestamp
                      << ", frames in the backlog:"
                      << frames_to_be_rendered_.size();
      ++dropped_frames_;
    }
    frames_to_be_rendered_.pop_front();
  }
}

}  // namespace starboard
