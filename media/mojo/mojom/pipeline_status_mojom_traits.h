// Copyright 2016 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef MEDIA_MOJO_MOJOM_PIPELINE_STATUS_MOJOM_TRAITS_H_
#define MEDIA_MOJO_MOJOM_PIPELINE_STATUS_MOJOM_TRAITS_H_

#include "base/notreached.h"
#include "build/build_config.h"
#include "media/base/pipeline_status.h"
#include "media/mojo/mojom/media_types.mojom.h"

namespace mojo {

#if BUILDFLAG(USE_STARBOARD_MEDIA)
template <>
struct EnumTraits<media::mojom::StarboardPresentedFramesAccuracy,
                  media::StarboardPresentedFramesAccuracy> {
  static media::mojom::StarboardPresentedFramesAccuracy ToMojom(
      media::StarboardPresentedFramesAccuracy input) {
    switch (input) {
      case media::StarboardPresentedFramesAccuracy::kUnknown:
        return media::mojom::StarboardPresentedFramesAccuracy::kUnknown;
      case media::StarboardPresentedFramesAccuracy::kExact:
        return media::mojom::StarboardPresentedFramesAccuracy::kExact;
      case media::StarboardPresentedFramesAccuracy::kLowerBound:
        return media::mojom::StarboardPresentedFramesAccuracy::kLowerBound;
    }
    NOTREACHED();
  }

  static bool FromMojom(media::mojom::StarboardPresentedFramesAccuracy input,
                        media::StarboardPresentedFramesAccuracy* output) {
    switch (input) {
      case media::mojom::StarboardPresentedFramesAccuracy::kUnknown:
        *output = media::StarboardPresentedFramesAccuracy::kUnknown;
        return true;
      case media::mojom::StarboardPresentedFramesAccuracy::kExact:
        *output = media::StarboardPresentedFramesAccuracy::kExact;
        return true;
      case media::mojom::StarboardPresentedFramesAccuracy::kLowerBound:
        *output = media::StarboardPresentedFramesAccuracy::kLowerBound;
        return true;
    }
    return false;
  }
};
#endif  // BUILDFLAG(USE_STARBOARD_MEDIA)

template <>
struct StructTraits<media::mojom::PipelineStatisticsDataView,
                    media::PipelineStatistics> {
  static uint64_t audio_bytes_decoded(const media::PipelineStatistics& input) {
    return input.audio_bytes_decoded;
  }
  static uint64_t video_bytes_decoded(const media::PipelineStatistics& input) {
    return input.video_bytes_decoded;
  }
  static uint32_t video_frames_decoded(const media::PipelineStatistics& input) {
    return input.video_frames_decoded;
  }
  static uint32_t video_frames_dropped(const media::PipelineStatistics& input) {
    return input.video_frames_dropped;
  }
  static int64_t audio_memory_usage(const media::PipelineStatistics& input) {
    return input.audio_memory_usage;
  }
  static int64_t video_memory_usage(const media::PipelineStatistics& input) {
    return input.video_memory_usage;
  }
#if BUILDFLAG(USE_STARBOARD_MEDIA)
  static uint64_t starboard_decoded_video_frames(
      const media::PipelineStatistics& input) {
    return input.starboard_decoded_video_frames;
  }
  static bool has_starboard_decoded_video_frames(
      const media::PipelineStatistics& input) {
    return input.has_starboard_decoded_video_frames;
  }
  static uint64_t starboard_presented_video_frames(
      const media::PipelineStatistics& input) {
    return input.starboard_presented_video_frames;
  }
  static bool has_starboard_presented_video_frames(
      const media::PipelineStatistics& input) {
    return input.has_starboard_presented_video_frames;
  }
  static media::StarboardPresentedFramesAccuracy
  starboard_presented_video_frames_accuracy(
      const media::PipelineStatistics& input) {
    return input.starboard_presented_video_frames_accuracy;
  }
#endif  // BUILDFLAG(USE_STARBOARD_MEDIA)

  static bool Read(media::mojom::PipelineStatisticsDataView data,
                   media::PipelineStatistics* output) {
    output->audio_bytes_decoded = data.audio_bytes_decoded();
    output->video_bytes_decoded = data.video_bytes_decoded();
    output->video_frames_decoded = data.video_frames_decoded();
    output->video_frames_dropped = data.video_frames_dropped();
    output->audio_memory_usage = data.audio_memory_usage();
    output->video_memory_usage = data.video_memory_usage();
#if BUILDFLAG(USE_STARBOARD_MEDIA)
    output->starboard_decoded_video_frames =
        data.starboard_decoded_video_frames();
    output->has_starboard_decoded_video_frames =
        data.has_starboard_decoded_video_frames();
    output->starboard_presented_video_frames =
        data.starboard_presented_video_frames();
    output->has_starboard_presented_video_frames =
        data.has_starboard_presented_video_frames();
    if (!data.ReadStarboardPresentedVideoFramesAccuracy(
            &output->starboard_presented_video_frames_accuracy)) {
      return false;
    }
#endif  // BUILDFLAG(USE_STARBOARD_MEDIA)
    return true;
  }
};

template <>
struct StructTraits<media::mojom::AudioPipelineInfoDataView,
                    media::AudioPipelineInfo> {
  static media::AudioDecoderType decoder_type(
      const media::AudioPipelineInfo& input) {
    return input.decoder_type;
  }

  static bool is_platform_decoder(const media::AudioPipelineInfo& input) {
    return input.is_platform_decoder;
  }

  static bool has_decrypting_demuxer_stream(
      const media::AudioPipelineInfo& input) {
    return input.has_decrypting_demuxer_stream;
  }

  static media::EncryptionType encryption_type(
      const media::AudioPipelineInfo& input) {
    return input.encryption_type;
  }

  static bool Read(media::mojom::AudioPipelineInfoDataView data,
                   media::AudioPipelineInfo* output) {
    output->is_platform_decoder = data.is_platform_decoder();
    output->has_decrypting_demuxer_stream =
        data.has_decrypting_demuxer_stream();
    return data.ReadEncryptionType(&output->encryption_type) &&
           data.ReadDecoderType(&output->decoder_type);
  }
};

template <>
struct StructTraits<media::mojom::VideoPipelineInfoDataView,
                    media::VideoPipelineInfo> {
  static media::VideoDecoderType decoder_type(
      const media::VideoPipelineInfo& input) {
    return input.decoder_type;
  }

  static bool is_platform_decoder(const media::VideoPipelineInfo& input) {
    return input.is_platform_decoder;
  }

  static bool has_decrypting_demuxer_stream(
      const media::VideoPipelineInfo& input) {
    return input.has_decrypting_demuxer_stream;
  }

  static media::EncryptionType encryption_type(
      const media::VideoPipelineInfo& input) {
    return input.encryption_type;
  }

  static bool Read(media::mojom::VideoPipelineInfoDataView data,
                   media::VideoPipelineInfo* output) {
    output->is_platform_decoder = data.is_platform_decoder();
    output->has_decrypting_demuxer_stream =
        data.has_decrypting_demuxer_stream();
    return data.ReadEncryptionType(&output->encryption_type) &&
           data.ReadDecoderType(&output->decoder_type);
  }
};

}  // namespace mojo

#endif  // MEDIA_MOJO_MOJOM_PIPELINE_STATUS_MOJOM_TRAITS_H_
