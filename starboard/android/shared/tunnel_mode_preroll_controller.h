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

#ifndef STARBOARD_ANDROID_SHARED_TUNNEL_MODE_PREROLL_CONTROLLER_H_
#define STARBOARD_ANDROID_SHARED_TUNNEL_MODE_PREROLL_CONTROLLER_H_

#include <atomic>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>

#include "starboard/android/shared/video_frame_tracker.h"
#include "starboard/shared/starboard/player/filter/video_decoder_internal.h"
#include "starboard/shared/starboard/player/filter/video_render_algorithm.h"
#include "starboard/shared/starboard/player/input_buffer_internal.h"
#include "starboard/shared/starboard/player/job_queue.h"

namespace starboard {

// Manages tunnel-mode preroll tracking, periodic need-more-input polling, and
// the tunneled VideoRenderAlgorithm for MediaCodecVideoDecoder.
class TunnelModePrerollController final : private JobQueue::JobOwner {
 public:
  using DecoderStatusCB = VideoDecoder::DecoderStatusCB;
  // Returns the current number of pending inputs in the underlying codec, or
  // std::nullopt if no codec is active.
  using GetPendingInputsCB = std::function<std::optional<size_t>()>;

  TunnelModePrerollController(JobQueue* job_queue,
                              VideoFrameTracker* video_frame_tracker,
                              size_t max_pending_inputs_size,
                              GetPendingInputsCB get_pending_inputs_cb);
  ~TunnelModePrerollController();

  TunnelModePrerollController(const TunnelModePrerollController&) = delete;
  TunnelModePrerollController& operator=(const TunnelModePrerollController&) =
      delete;

  std::unique_ptr<VideoRenderAlgorithm> CreateRenderAlgorithm() const;
  void SetDecoderStatusCB(const DecoderStatusCB& decoder_status_cb);
  void OnInputBuffersWritten(const InputBuffers& input_buffers);
  void OnFirstFrameReady();
  void ScheduleNeedMoreInputCheck();
  void Reset();

 private:
  void TryToSignalPreroll();
  void CheckForNeedMoreInput();

  VideoFrameTracker* const video_frame_tracker_;
  const size_t max_pending_inputs_size_;
  const GetPendingInputsCB get_pending_inputs_cb_;
  DecoderStatusCB decoder_status_cb_;

  // Preroll in tunnel mode is handled here instead of in the renderer.
  std::atomic_bool prerolling_{true};
  std::atomic_bool first_frame_rendered_{false};
  std::atomic_int prerolled_frames_{0};
};

}  // namespace starboard

#endif  // STARBOARD_ANDROID_SHARED_TUNNEL_MODE_PREROLL_CONTROLLER_H_
