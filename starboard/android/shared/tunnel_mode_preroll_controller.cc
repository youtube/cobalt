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

#include "starboard/android/shared/tunnel_mode_preroll_controller.h"

#include <list>
#include <utility>

#include "starboard/common/check_op.h"
#include "starboard/common/log.h"
#include "starboard/shared/starboard/player/filter/video_frame_internal.h"

namespace starboard {
namespace {

const int64_t kNeedMoreInputCheckIntervalInTunnelMode = 50'000;  // 50ms
// According to b/487397946#comment3, after the first non-DECODE_ONLY frame is
// rendered, the rest of the playback should play without frame drops. So,
// tunnel mode prerolling only needs 1 frame.
const int kTunnelModePrerollFrameCount = 1;

// TODO: Merge this with VideoFrameTracker, maybe?
class VideoRenderAlgorithmTunneled : public VideoRenderAlgorithm {
 public:
  explicit VideoRenderAlgorithmTunneled(VideoFrameTracker* frame_tracker)
      : frame_tracker_(frame_tracker) {
    SB_DCHECK(frame_tracker_);
  }

  void Render(MediaTimeProvider* media_time_provider,
              std::list<scoped_refptr<VideoFrame>>* frames,
              VideoRendererSink::DrawFrameCB draw_frame_cb) override {
    // Clear output frames.
    while (!frames->empty() && !frames->front()->is_end_of_stream()) {
      frames->pop_front();
    }
  }
  void Seek(int64_t seek_to_time) override {
    frame_tracker_->Seek(seek_to_time);
  }
  int GetDroppedFrames() override {
    return frame_tracker_->UpdateAndGetDroppedFrames();
  }

 private:
  VideoFrameTracker* frame_tracker_;
};

}  // namespace

TunnelModePrerollController::TunnelModePrerollController(
    JobQueue* job_queue,
    VideoFrameTracker* video_frame_tracker,
    size_t max_pending_inputs_size,
    GetPendingInputsCB get_pending_inputs_cb)
    : JobOwner(job_queue),
      video_frame_tracker_(video_frame_tracker),
      max_pending_inputs_size_(max_pending_inputs_size),
      get_pending_inputs_cb_(std::move(get_pending_inputs_cb)) {
  SB_DCHECK(video_frame_tracker_);
  SB_DCHECK(get_pending_inputs_cb_);
}

TunnelModePrerollController::~TunnelModePrerollController() = default;

std::unique_ptr<VideoRenderAlgorithm>
TunnelModePrerollController::CreateRenderAlgorithm() const {
  return std::make_unique<VideoRenderAlgorithmTunneled>(video_frame_tracker_);
}

void TunnelModePrerollController::SetDecoderStatusCB(
    const DecoderStatusCB& decoder_status_cb) {
  SB_CHECK(BelongsToCurrentThread());
  SB_DCHECK(decoder_status_cb);
  SB_DCHECK(!decoder_status_cb_);
  decoder_status_cb_ = decoder_status_cb;
}

void TunnelModePrerollController::OnInputBuffersWritten(
    const InputBuffers& input_buffers) {
  if (!prerolling_.load()) {
    return;
  }
  for (const auto& input_buffer : input_buffers) {
    if (input_buffer->timestamp() >= video_frame_tracker_->seek_to_time()) {
      prerolled_frames_++;
    }
  }
  if (prerolled_frames_ >= kTunnelModePrerollFrameCount) {
    TryToSignalPreroll();
  }
}

void TunnelModePrerollController::OnFirstFrameReady() {
  first_frame_rendered_.store(true);
  TryToSignalPreroll();
}

void TunnelModePrerollController::ScheduleNeedMoreInputCheck() {
  SB_CHECK(BelongsToCurrentThread());
  // In tunnel mode playback when need data is not signaled above, it is
  // possible that the VideoDecoder won't get a chance to send kNeedMoreInput
  // to the renderer again.  Schedule a task to check back.
  Schedule(std::bind(&TunnelModePrerollController::CheckForNeedMoreInput, this),
           kNeedMoreInputCheckIntervalInTunnelMode);
}

void TunnelModePrerollController::Reset() {
  SB_CHECK(BelongsToCurrentThread());
  CancelPendingJobs();
  prerolling_.store(true);
  first_frame_rendered_.store(false);
  prerolled_frames_.store(0);
}

void TunnelModePrerollController::TryToSignalPreroll() {
  if (!first_frame_rendered_ ||
      prerolled_frames_ < kTunnelModePrerollFrameCount) {
    return;
  }

  if (prerolling_.exchange(false)) {
    SB_LOG(INFO) << "Tunnel mode preroll finished.";
    // TODO: Currently the decoder sends a dummy frame to the renderer to signal
    //       preroll finish.  We should investigate a better way for prerolling
    //       when the video is rendered directly by the decoder, maybe by always
    //       sending placeholder frames.
    decoder_status_cb_(VideoDecoder::kNeedMoreInput,
                       new VideoFrame(video_frame_tracker_->seek_to_time()));
  }
}

void TunnelModePrerollController::CheckForNeedMoreInput() {
  SB_CHECK(BelongsToCurrentThread());

  // There's a race condition when suspending the app. If surface view is
  // destroyed before this function is called, |media_decoder_| could be null
  // here, in such case |pending_inputs| will be std::nullopt.
  std::optional<size_t> pending_inputs = get_pending_inputs_cb_();
  if (!pending_inputs.has_value()) {
    SB_LOG(INFO) << "Trying to call CheckForNeedMoreInput() when"
                 << " media_decoder_ is null.";
    return;
  }

  if (*pending_inputs < max_pending_inputs_size_) {
    decoder_status_cb_(VideoDecoder::kNeedMoreInput, nullptr);
    return;
  }

  Schedule(std::bind(&TunnelModePrerollController::CheckForNeedMoreInput, this),
           kNeedMoreInputCheckIntervalInTunnelMode);
}

}  // namespace starboard
