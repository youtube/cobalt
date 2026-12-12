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
#include <string_view>

#include "base/metrics/histogram_functions.h"
#include "media/base/starboard/sbmedia_histograms.h"
#include "media/base/starboard/sbmedia_interface.h"
#include "media/base/video_codecs.h"
#include "media/starboard/starboard_utils.h"
#include "ui/gfx/geometry/size.h"

namespace media {
namespace {

constexpr int kBytesPerMiB = 1024 * 1024;
constexpr int k1080pWidth = 1920;
constexpr int k1080pHeight = 1080;
constexpr int k4kWidth = 3840;
constexpr int k4kHeight = 2160;
constexpr int kMaxSdrBitsPerPixel = 8;

// Resolution tiers mirror the non-area-based tiers in
// starboard/android/shared/media_get_video_buffer_budget.cc and
// media/base/starboard/demuxer_memory_limit_starboard.cc.
std::string_view GetVideoBufferBudgetHistogramName(const gfx::Size& resolution,
                                                   int bits_per_pixel) {
  if ((resolution.width() <= k1080pWidth &&
       resolution.height() <= k1080pHeight) ||
      resolution.width() <= 0 || resolution.height() <= 0) {
    return kVideoBufferBudget1080pHistogram;
  }
  if (resolution.width() <= k4kWidth && resolution.height() <= k4kHeight) {
    return bits_per_pixel <= kMaxSdrBitsPerPixel
               ? kVideoBufferBudget4kSdrHistogram
               : kVideoBufferBudget4kHdrHistogram;
  }
  return kVideoBufferBudgetAbove4kHistogram;
}

}  // namespace

int GetAudioDecoderBufferLimitBytes() {
  return GetSbMediaInterface()->GetAudioBufferBudget();
}

int GetVideoDecoderBufferLimitBytes(VideoCodec codec,
                                    const gfx::Size& resolution,
                                    int bits_per_pixel) {
  const int budget_bytes = GetSbMediaInterface()->GetVideoBufferBudget(
      MediaVideoCodecToSbMediaVideoCodec(codec), resolution.width(),
      resolution.height(), bits_per_pixel);
  const int budget_mib =
      budget_bytes > 0 ? std::max(1, budget_bytes / kBytesPerMiB) : 0;
  base::UmaHistogramMemoryMB(
      GetVideoBufferBudgetHistogramName(resolution, bits_per_pixel),
      budget_mib);
  return budget_bytes;
}

}  // namespace media
