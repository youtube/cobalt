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

#ifndef THIRD_PARTY_BLINK_RENDERER_MODULES_COBALT_MEDIASOURCE_VIDEO_PLAYBACK_QUALITY_EXTENSIONS_H_
#define THIRD_PARTY_BLINK_RENDERER_MODULES_COBALT_MEDIASOURCE_VIDEO_PLAYBACK_QUALITY_EXTENSIONS_H_

#include <cstdint>
#include <optional>

#include "build/build_config.h"
#include "third_party/blink/renderer/modules/mediasource/video_playback_quality.h"
#include "third_party/blink/renderer/platform/wtf/allocator/allocator.h"
#include "third_party/blink/renderer/platform/wtf/text/wtf_string.h"

#if !BUILDFLAG(USE_STARBOARD_MEDIA)
#error "This file only works with Starboard media"
#endif  // !BUILDFLAG(USE_STARBOARD_MEDIA)

namespace blink {

class VideoPlaybackQualityExtensions {
  STATIC_ONLY(VideoPlaybackQualityExtensions);

 public:
  static std::optional<uint64_t> decodedVideoFrames(
      const VideoPlaybackQuality& quality) {
    return quality.DecodedVideoFrames();
  }

  static std::optional<uint64_t> presentedVideoFrames(
      const VideoPlaybackQuality& quality) {
    return quality.PresentedVideoFrames();
  }

  static String presentedVideoFramesAccuracy(
      const VideoPlaybackQuality& quality) {
    return quality.PresentedVideoFramesAccuracy();
  }
};

}  // namespace blink

#endif  // THIRD_PARTY_BLINK_RENDERER_MODULES_COBALT_MEDIASOURCE_VIDEO_PLAYBACK_QUALITY_EXTENSIONS_H_
