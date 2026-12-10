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

#include <algorithm>

#include "base/metrics/histogram_functions.h"
#include "media/base/starboard/sbmedia_histograms.h"
#include "media/base/starboard/sbmedia_interface.h"
#include "media/base/video_codecs.h"
#include "media/starboard/starboard_utils.h"
#include "ui/gfx/geometry/size.h"

namespace media {

namespace {

constexpr int kBytesPerMiB = 1024 * 1024;

}  // namespace

int GetAudioDecoderBufferLimitBytes() {
  const int budget_bytes = GetSbMediaInterface()->GetAudioBufferBudget();
  const int budget_mib =
      budget_bytes > 0 ? std::max(1, budget_bytes / kBytesPerMiB) : 0;
  base::UmaHistogramMemoryMB(kAudioBufferBudgetHistogram, budget_mib);
  return budget_bytes;
}

int GetVideoDecoderBufferLimitBytes(VideoCodec codec,
                                    const gfx::Size& resolution,
                                    int bits_per_pixel) {
  return GetSbMediaInterface()->GetVideoBufferBudget(
      MediaVideoCodecToSbMediaVideoCodec(codec), resolution.width(),
      resolution.height(), bits_per_pixel);
}

}  // namespace media
