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

#include "third_party/blink/renderer/modules/mediasource/html_video_element_media_source.h"

#include "build/build_config.h"
#include "third_party/blink/renderer/core/html/media/html_video_element.h"
#include "third_party/blink/renderer/modules/mediasource/video_playback_quality.h"

namespace blink {

VideoPlaybackQuality* HTMLVideoElementMediaSource::getVideoPlaybackQuality(
    HTMLVideoElement& video_element) {
#if BUILDFLAG(USE_STARBOARD_MEDIA)
  WebMediaPlayer::VideoPlaybackQualityMetrics metrics;
  if (WebMediaPlayer* web_media_player = video_element.GetWebMediaPlayer()) {
    metrics = web_media_player->GetVideoPlaybackQualityMetrics();
  }

  return MakeGarbageCollected<VideoPlaybackQuality>(
      video_element.GetDocument(), metrics.total_video_frames,
      metrics.dropped_video_frames, metrics.corrupted_video_frames,
      metrics.starboard_decoded_video_frames,
      metrics.starboard_presented_video_frames,
      metrics.starboard_presented_video_frames_accuracy);
#else
  unsigned total_video_frames = 0;
  unsigned dropped_video_frames = 0;
  unsigned corrupted_video_frames = 0;
  if (WebMediaPlayer* web_media_player = video_element.GetWebMediaPlayer()) {
    total_video_frames = web_media_player->DecodedFrameCount();
    dropped_video_frames = web_media_player->DroppedFrameCount();
    corrupted_video_frames = web_media_player->CorruptedFrameCount();
  }

  return MakeGarbageCollected<VideoPlaybackQuality>(
      video_element.GetDocument(), total_video_frames, dropped_video_frames,
      corrupted_video_frames);
#endif  // BUILDFLAG(USE_STARBOARD_MEDIA)
}

}  // namespace blink
