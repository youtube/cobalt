/*
 * Copyright (C) 2013 Google Inc. All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are
 * met:
 *
 *     * Redistributions of source code must retain the above copyright
 * notice, this list of conditions and the following disclaimer.
 *     * Redistributions in binary form must reproduce the above
 * copyright notice, this list of conditions and the following disclaimer
 * in the documentation and/or other materials provided with the
 * distribution.
 *     * Neither the name of Google Inc. nor the names of its
 * contributors may be used to endorse or promote products derived from
 * this software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
 * "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
 * LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
 * A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
 * OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
 * SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
 * LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
 * DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
 * THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "third_party/blink/renderer/modules/mediasource/video_playback_quality.h"

#include "build/build_config.h"
#include "third_party/blink/renderer/core/dom/document.h"
#include "third_party/blink/renderer/core/frame/local_dom_window.h"
#include "third_party/blink/renderer/core/timing/dom_window_performance.h"
#include "third_party/blink/renderer/core/timing/window_performance.h"

namespace blink {

#if BUILDFLAG(USE_STARBOARD_MEDIA)
VideoPlaybackQuality::VideoPlaybackQuality(
    const Document& document,
    unsigned total_video_frames,
    unsigned dropped_video_frames,
    unsigned corrupted_video_frames,
    std::optional<uint64_t> decoded_video_frames,
    std::optional<uint64_t> presented_video_frames,
    std::optional<media::StarboardPresentedFramesAccuracy>
        presented_video_frames_accuracy)
    : creation_time_(0),
      total_video_frames_(total_video_frames),
      dropped_video_frames_(dropped_video_frames),
      corrupted_video_frames_(corrupted_video_frames),
      decoded_video_frames_(decoded_video_frames),
      presented_video_frames_(presented_video_frames),
      presented_video_frames_accuracy_(presented_video_frames_accuracy) {
  if (document.domWindow()) {
    creation_time_ =
        DOMWindowPerformance::performance(*(document.domWindow()))->now();
  }
}

String VideoPlaybackQuality::PresentedVideoFramesAccuracy() const {
  if (!presented_video_frames_.has_value() ||
      !presented_video_frames_accuracy_.has_value()) {
    return String();
  }
  switch (*presented_video_frames_accuracy_) {
    case media::StarboardPresentedFramesAccuracy::kExact:
      return String("exact");
    case media::StarboardPresentedFramesAccuracy::kLowerBound:
      return String("lower-bound");
    case media::StarboardPresentedFramesAccuracy::kUnknown:
      return String();
  }
  return String();
}
#else
VideoPlaybackQuality::VideoPlaybackQuality(const Document& document,
                                           unsigned total_video_frames,
                                           unsigned dropped_video_frames,
                                           unsigned corrupted_video_frames)
    : creation_time_(0),
      total_video_frames_(total_video_frames),
      dropped_video_frames_(dropped_video_frames),
      corrupted_video_frames_(corrupted_video_frames) {
  if (document.domWindow()) {
    creation_time_ =
        DOMWindowPerformance::performance(*(document.domWindow()))->now();
  }
}
#endif  // BUILDFLAG(USE_STARBOARD_MEDIA)

}  // namespace blink
