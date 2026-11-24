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

#include "media/starboard/decoder_buffer_memory_info.h"

#include "base/numerics/safe_conversions.h"
#include "media/base/starboard/sbmedia_interface.h"
#include "media/base/video_codecs.h"
#include "media/starboard/starboard_utils.h"
#include "ui/gfx/geometry/size.h"

namespace media {

base::ByteSize GetAudioDecoderBufferLimitBytes() {
  return base::ByteSize(base::checked_cast<uint64_t>(
      GetSbMediaInterface()->GetAudioBufferBudget()));
}

base::ByteSize GetVideoDecoderBufferLimitBytes(VideoCodec codec,
                                               const gfx::Size& resolution,
                                               int bits_per_pixel) {
  return base::ByteSize(
      base::checked_cast<uint64_t>(GetSbMediaInterface()->GetVideoBufferBudget(
          MediaVideoCodecToSbMediaVideoCodec(codec), resolution.width(),
          resolution.height(), bits_per_pixel)));
}

}  // namespace media
