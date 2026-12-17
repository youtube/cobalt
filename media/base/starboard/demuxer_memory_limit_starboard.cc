// Copyright 2022 The Cobalt Authors. All Rights Reserved.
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

// clang-format off
#include "media/base/demuxer_memory_limit.h"
// clang-format on

#include <algorithm>
#include <atomic>
#include <optional>
#include <string_view>

#include "base/feature_list.h"
#include "base/logging.h"
#include "base/metrics/field_trial_params.h"
#include "base/metrics/histogram_functions.h"
#include "build/build_config.h"
#include "media/base/media_switches.h"
#include "media/base/starboard/sbmedia_histograms.h"
#include "media/base/video_codecs.h"
#include "media/starboard/decoder_buffer_memory_info.h"
#include "ui/gfx/geometry/size.h"

#if !BUILDFLAG(USE_STARBOARD_MEDIA)
#error "This file only works with Starboard media."
#endif  // !BUILDFLAG(USE_STARBOARD_MEDIA)

namespace media {
namespace {

enum class VideoBufferBudgetTier {
  k1080p,
  k4kSdr,
  k4kHdr,
  kAbove4k,
};

// Resolution tiers mirror the non-area-based tiers in
// starboard/android/shared/media_get_video_buffer_budget.cc.
VideoBufferBudgetTier GetVideoBufferBudgetTier(const gfx::Size& resolution,
                                               int bits_per_pixel) {
  constexpr int k1080pWidth = 1920;
  constexpr int k1080pHeight = 1080;
  constexpr int k4kWidth = 3840;
  constexpr int k4kHeight = 2160;
  constexpr int kMaxSdrBitsPerPixel = 8;

  if ((resolution.width() <= k1080pWidth &&
       resolution.height() <= k1080pHeight) ||
      resolution.width() <= 0 || resolution.height() <= 0) {
    return VideoBufferBudgetTier::k1080p;
  }
  if (resolution.width() <= k4kWidth && resolution.height() <= k4kHeight) {
    return bits_per_pixel <= kMaxSdrBitsPerPixel
               ? VideoBufferBudgetTier::k4kSdr
               : VideoBufferBudgetTier::k4kHdr;
  }
  return VideoBufferBudgetTier::kAbove4k;
}

std::string_view GetVideoBufferBudgetHistogramName(VideoBufferBudgetTier tier) {
  switch (tier) {
    case VideoBufferBudgetTier::k1080p:
      return kVideoBufferBudget1080pHistogram;
    case VideoBufferBudgetTier::k4kSdr:
      return kVideoBufferBudget4kSdrHistogram;
    case VideoBufferBudgetTier::k4kHdr:
      return kVideoBufferBudget4kHdrHistogram;
    case VideoBufferBudgetTier::kAbove4k:
      return kVideoBufferBudgetAbove4kHistogram;
  }
}

// |g_video_buffer_size_reduction_percent| is process-wide, and is currently set
// by h5vcc flags.
std::atomic<std::optional<int>> g_video_buffer_size_reduction_percent{
    std::nullopt};

int GetBitsPerPixel(const VideoDecoderConfig& video_config) {
  bool is_hdr = false;

  if (video_config.codec() == VideoCodec::kVP9) {
    if (video_config.profile() == VP9PROFILE_PROFILE2 ||
        video_config.profile() == VP9PROFILE_PROFILE3) {
      is_hdr = true;
    }
  } else if (video_config.codec() == VideoCodec::kAV1) {
    const VideoColorSpace& color_space = video_config.color_space_info();

    if (color_space.primaries >= VideoColorSpace::PrimaryID::BT2020 ||
        color_space.transfer >= VideoColorSpace::TransferID::BT2020_10) {
      is_hdr = true;
    }
  }

  int bits = is_hdr ? 10 : 8;

  LOG(INFO) << "Assume " << bits << " bits for "
            << video_config.AsHumanReadableString();

  return bits;
}

std::optional<size_t> GetTierBudgetBytes(
    const base::Feature& feature,
    const base::FeatureParam<int>& budget_mb) {
  if (!base::FeatureList::IsEnabled(feature)) {
    return std::nullopt;
  }

  const int mb = budget_mb.Get();
  CHECK_GT(mb, 0);
  CHECK_LT(mb, 512);
  return static_cast<size_t>(mb) * 1024 * 1024;
}

std::optional<size_t> GetVideoBufferBudgetOverride(
    const VideoDecoderConfig* video_config,
    int bits_per_pixel) {
  const gfx::Size resolution = video_config
                                   ? video_config->visible_rect().size()
                                   : gfx::Size(1920, 1080);
  switch (GetVideoBufferBudgetTier(resolution, bits_per_pixel)) {
    case VideoBufferBudgetTier::k1080p:
      return GetTierBudgetBytes(kCobaltVideoBufferBudget1080p,
                                kCobaltVideoBufferBudget1080pMB);
    case VideoBufferBudgetTier::k4kSdr:
      return GetTierBudgetBytes(kCobaltVideoBufferBudget4kSdr,
                                kCobaltVideoBufferBudget4kSdrMB);
    case VideoBufferBudgetTier::k4kHdr:
      return GetTierBudgetBytes(kCobaltVideoBufferBudget4kHdr,
                                kCobaltVideoBufferBudget4kHdrMB);
    case VideoBufferBudgetTier::kAbove4k:
      return GetTierBudgetBytes(kCobaltVideoBufferBudgetAbove4k,
                                kCobaltVideoBufferBudgetAbove4kMB);
  }
}

}  // namespace

void SetVideoBufferSizeReductionPercent(int reduction_pct) {
  CHECK_GT(reduction_pct, 0);
  CHECK_LT(reduction_pct, 100);
  g_video_buffer_size_reduction_percent = reduction_pct;
}

size_t GetDemuxerStreamAudioMemoryLimit(
    const AudioDecoderConfig* audio_config) {
  const int budget_bytes = GetAudioDecoderBufferLimitBytes();
  if (audio_config) {
    base::UmaHistogramMemoryMB(kAudioBufferBudgetHistogram,
                               BytesToHistogramMiB(budget_bytes));
  }
  return budget_bytes;
}

size_t GetDemuxerStreamVideoMemoryLimit(
    DemuxerType /*demuxer_type*/,
    const VideoDecoderConfig* video_config) {
  size_t limit;
  int bits_per_pixel = 8;
  if (!video_config) {
    limit = GetVideoDecoderBufferLimitBytes(
        VideoCodec::kH264, /*resolution=*/{1920, 1080}, bits_per_pixel);
  } else {
    bits_per_pixel = GetBitsPerPixel(*video_config);
    const gfx::Size resolution = video_config->visible_rect().size();
    const int budget_bytes = GetVideoDecoderBufferLimitBytes(
        video_config->codec(), resolution, bits_per_pixel);
    base::UmaHistogramMemoryMB(
        GetVideoBufferBudgetHistogramName(
            GetVideoBufferBudgetTier(resolution, bits_per_pixel)),
        BytesToHistogramMiB(budget_bytes));
    limit = budget_bytes;
  }

  if (const std::optional<size_t> override_bytes =
          GetVideoBufferBudgetOverride(video_config, bits_per_pixel)) {
    const size_t new_limit = std::min(limit, *override_bytes);
    LOG(INFO) << "Finch video buffer budget override of " << *override_bytes
              << " bytes is active; budget " << limit << " -> " << new_limit
              << " bytes"
              << (g_video_buffer_size_reduction_percent.load().has_value()
                      ? "; H5vcc reduction percent ignored."
                      : ".");
    return new_limit;
  }

  std::optional<int> reduction_pct =
      g_video_buffer_size_reduction_percent.load();
  if (!reduction_pct.has_value()) {
    return limit;
  }

  // Multiplying limit by uint64_t remaining_pct preserves full precision and
  // automatically promotes the calculation to 64-bit to prevent 32-bit
  // overflow.
  const uint64_t remaining_pct = 100 - reduction_pct.value();

  return static_cast<size_t>((limit * remaining_pct) / 100);
}

size_t GetDemuxerMemoryLimit(DemuxerType demuxer_type) {
  return GetDemuxerStreamAudioMemoryLimit(nullptr) +
         GetDemuxerStreamVideoMemoryLimit(demuxer_type, nullptr);
}

}  // namespace media
