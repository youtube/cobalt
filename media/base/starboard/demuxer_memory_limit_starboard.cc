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

#include "base/feature_list.h"
#include "base/logging.h"
#include "base/metrics/field_trial_params.h"
#include "build/build_config.h"
#include "media/base/media_switches.h"
#include "media/base/video_codecs.h"
#include "media/starboard/decoder_buffer_memory_info.h"
#include "ui/gfx/geometry/size.h"

#if !BUILDFLAG(USE_STARBOARD_MEDIA)
#error "This file only works with Starboard media."
#endif  // !BUILDFLAG(USE_STARBOARD_MEDIA)

namespace media {
namespace {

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

    if (color_space.primaries() >= VideoColorSpace::PrimaryID::BT2020 ||
        color_space.transfer() >= VideoColorSpace::TransferID::BT2020_10) {
      is_hdr = true;
    }
  }

  int bits = is_hdr ? 10 : 8;

  LOG(INFO) << "Assume " << bits << " bits for "
            << video_config.AsHumanReadableString();

  return bits;
}

std::optional<base::ByteCount> GetTierBudgetBytes(
    const base::Feature& feature,
    const base::FeatureParam<int>& budget_mb) {
  if (!base::FeatureList::IsEnabled(feature)) {
    return std::nullopt;
  }

  const int mb = budget_mb.Get();
  CHECK_GT(mb, 0);
  CHECK_LT(mb, 512);
  return base::MiB(mb);
}

// Resolution tiers mirror the non-area-based tiers in
// starboard/android/shared/media_get_video_buffer_budget.cc.
std::optional<base::ByteCount> GetVideoBufferBudgetOverride(
    const VideoDecoderConfig* video_config,
    int bits_per_pixel) {
  const gfx::Size resolution = video_config
                                   ? video_config->visible_rect().size()
                                   : gfx::Size(1920, 1080);
  if ((resolution.width() <= 1920 && resolution.height() <= 1080) ||
      resolution.width() == 0 || resolution.height() == 0) {
    return GetTierBudgetBytes(kCobaltVideoBufferBudget1080p,
                              kCobaltVideoBufferBudget1080pMB);
  }
  if (resolution.width() <= 3840 && resolution.height() <= 2160) {
    return bits_per_pixel <= 8
               ? GetTierBudgetBytes(kCobaltVideoBufferBudget4kSdr,
                                    kCobaltVideoBufferBudget4kSdrMB)
               : GetTierBudgetBytes(kCobaltVideoBufferBudget4kHdr,
                                    kCobaltVideoBufferBudget4kHdrMB);
  }
  return GetTierBudgetBytes(kCobaltVideoBufferBudgetAbove4k,
                            kCobaltVideoBufferBudgetAbove4kMB);
}

}  // namespace

void SetVideoBufferSizeReductionPercent(int reduction_pct) {
  CHECK_GT(reduction_pct, 0);
  CHECK_LT(reduction_pct, 100);
  g_video_buffer_size_reduction_percent = reduction_pct;
}

base::ByteSize GetDemuxerStreamAudioMemoryLimit(
    const AudioDecoderConfig* /*audio_config*/) {
  return base::ByteSize(GetAudioDecoderBufferLimitBytes().InBytesUnsigned());
}

base::ByteSize GetDemuxerStreamVideoMemoryLimit(
    DemuxerType /*demuxer_type*/,
    const VideoDecoderConfig* video_config) {
  base::ByteCount limit;
  int bits_per_pixel = 8;
  if (!video_config) {
    limit = GetVideoDecoderBufferLimitBytes(
        VideoCodec::kH264, /*resolution=*/{1920, 1080}, bits_per_pixel);
  } else {
    bits_per_pixel = GetBitsPerPixel(*video_config);
    limit = GetVideoDecoderBufferLimitBytes(video_config->codec(),
                                            video_config->visible_rect().size(),
                                            bits_per_pixel);
  }

  if (const std::optional<base::ByteCount> override_bytes =
          GetVideoBufferBudgetOverride(video_config, bits_per_pixel)) {
    const base::ByteCount new_limit = std::min(limit, *override_bytes);
    LOG(INFO) << "Finch video buffer budget override of "
              << override_bytes->InBytes() << " bytes is active; budget "
              << limit.InBytes() << " -> " << new_limit.InBytes() << " bytes"
              << (g_video_buffer_size_reduction_percent.load().has_value()
                      ? "; H5vcc reduction percent ignored."
                      : ".");
    return base::ByteSize(new_limit.InBytesUnsigned());
  }

  std::optional<int> reduction_pct =
      g_video_buffer_size_reduction_percent.load();
  if (!reduction_pct.has_value()) {
    return base::ByteSize(limit.InBytesUnsigned());
  }

  // Multiplying limit by uint64_t remaining_pct preserves full precision and
  // automatically promotes the calculation to 64-bit to prevent 32-bit
  // overflow.
  const uint64_t remaining_pct = 100 - reduction_pct.value();

  return base::ByteSize((limit.InBytesUnsigned() * remaining_pct) / 100);
}

base::ByteSize GetDemuxerMemoryLimit(DemuxerType demuxer_type) {
  return GetDemuxerStreamAudioMemoryLimit(nullptr) +
         GetDemuxerStreamVideoMemoryLimit(demuxer_type, nullptr);
}

}  // namespace media
