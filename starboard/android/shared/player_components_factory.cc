// Copyright 2017 The Cobalt Authors. All Rights Reserved.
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

#include <android/api-level.h>
#include <jni.h>

#include <algorithm>
#include <atomic>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "build/build_config.h"
#include "build/buildflag.h"
#include "starboard/android/shared/audio_output_manager.h"
#include "starboard/android/shared/audio_renderer_passthrough.h"
#include "starboard/android/shared/audio_renderer_sink_android.h"
#include "starboard/android/shared/audio_track.h"
#include "starboard/android/shared/drm_system.h"
#include "starboard/android/shared/media_capabilities_cache.h"
#include "starboard/android/shared/media_codec_audio_decoder.h"
#include "starboard/android/shared/media_codec_video_decoder.h"
#include "starboard/android/shared/media_codec_video_decoder_helpers.h"
#include "starboard/android/shared/media_common.h"
#include "starboard/android/shared/mime_param.h"
#include "starboard/common/check_op.h"
#include "starboard/common/log.h"
#include "starboard/common/media.h"
#include "starboard/common/pointer_arithmetic.h"
#include "starboard/common/ref_counted.h"
#include "starboard/drm.h"
#include "starboard/media.h"
#include "starboard/shared/opus/opus_audio_decoder.h"
#include "starboard/shared/starboard/experimental_features.h"
#include "starboard/shared/starboard/features.h"
#include "starboard/shared/starboard/media/media_util.h"
#include "starboard/shared/starboard/media/mime_type.h"
#include "starboard/shared/starboard/player/buffer_internal.h"
#include "starboard/shared/starboard/player/filter/adaptive_audio_decoder_internal.h"
#include "starboard/shared/starboard/player/filter/audio_decoder_internal.h"
#include "starboard/shared/starboard/player/filter/audio_renderer_sink.h"
#include "starboard/shared/starboard/player/filter/audio_renderer_sink_impl.h"
#include "starboard/shared/starboard/player/filter/player_components.h"
#include "starboard/shared/starboard/player/filter/video_decoder_internal.h"
#include "starboard/shared/starboard/player/filter/video_render_algorithm.h"
#include "starboard/shared/starboard/player/filter/video_render_algorithm_impl.h"
#include "starboard/shared/starboard/player/filter/video_renderer_impl_internal.h"
#include "starboard/shared/starboard/player/filter/video_renderer_sink.h"
#include "third_party/jni_zero/jni_zero.h"

namespace starboard {
namespace {

using features::FeatureList;
using jni_zero::AttachCurrentThread;

constexpr int kAndroidApiLevelU = 34;

#if !BUILDFLAG(IS_STARBOARD)
bool IsFeatureEnabledOrDefaultOnAndroidU(
    const SbFeature& feature,
    const ExperimentalFeatures& experimental_features,
    const ExperimentalFeatureKey<bool>& experimental_feature_key) {
  return android_get_device_api_level() >= kAndroidApiLevelU ||
         FeatureList::IsEnabled(feature) ||
         experimental_features.GetBool(experimental_feature_key);
}
#endif

bool ShouldEnableFlushDuringSeek(
    const ExperimentalFeatures& experimental_features,
    SbDrmSystem drm_system) {
  // A secure codec can keep its surface connected while it releases, so a
  // codec recreated right away on the same surface fails to configure.
  if (SbDrmSystemIsValid(drm_system) &&
      static_cast<DrmSystem*>(drm_system)->require_secured_decoder()) {
    return true;
  }
#if !BUILDFLAG(IS_STARBOARD)
  return IsFeatureEnabledOrDefaultOnAndroidU(
      features::kForceFlushDecoderDuringReset, experimental_features,
      kMediaEnableFlushDuringSeek);
#else
  return android_get_device_api_level() >= kAndroidApiLevelU ||
         experimental_features.GetBool(kMediaEnableFlushDuringSeek);
#endif
}

bool ShouldEnableResetAudioDecoder(
    const ExperimentalFeatures& experimental_features) {
#if !BUILDFLAG(IS_STARBOARD)
  return IsFeatureEnabledOrDefaultOnAndroidU(features::kForceResetAudioDecoder,
                                             experimental_features,
                                             kMediaEnableResetAudioDecoder);
#else
  return android_get_device_api_level() >= kAndroidApiLevelU ||
         experimental_features.GetBool(kMediaEnableResetAudioDecoder);
#endif
}

NdkAudioMode GetNdkAudioMode(
    const ExperimentalFeatures& experimental_features) {
  return static_cast<NdkAudioMode>(
      experimental_features.Get(kMediaNdkAudioMode)
          .value_or(static_cast<int>(NdkAudioMode::kDisabled)));
}

AudioRendererSinkAndroid::NdkAudioPullSinkMode ToNdkAudioPullSinkMode(
    NdkAudioMode mode) {
  switch (mode) {
    case NdkAudioMode::kPullSink:
      return AudioRendererSinkAndroid::NdkAudioPullSinkMode::kLowLatency;
    case NdkAudioMode::kPullSinkPerformanceModeNone:
      return AudioRendererSinkAndroid::NdkAudioPullSinkMode::
          kPerformanceModeNone;
    case NdkAudioMode::kDisabled:
    case NdkAudioMode::kAudioTrack:
      // Intentionally fall through to return kDisabled.
      break;
  }
  return AudioRendererSinkAndroid::NdkAudioPullSinkMode::kDisabled;
}

// On some platforms tunnel mode is only supported in the secure pipeline.  Set
// the following variable to true to force creating a secure pipeline in tunnel
// mode, even for clear content.
// TODO: Allow this to be configured per playback at run time from the web app.
constexpr bool kForceSecurePipelineInTunnelModeWhenRequired = true;

bool UseLibopusDecoder(SbMediaAudioCodec codec,
                       SbDrmSystem drm_system,
                       bool force_platform_opus_decoder) {
  return codec == kSbMediaAudioCodecOpus && !SbDrmSystemIsValid(drm_system) &&
         !force_platform_opus_decoder;
}

bool ShouldUseDualThreads(SbMediaAudioCodec audio_codec,
                          SbDrmSystem drm_system,
                          const ExperimentalFeatures& features,
                          bool force_platform_opus_decoder) {
  // If there is no audio codec, default to using dual threads.
  if (audio_codec == kSbMediaAudioCodecNone) {
    return true;
  }

  // The experimental feature flag overrides all other conditions.
  if (features.GetBool(kMediaForceDualThreads)) {
    return true;
  }

  // `use_dual_threads` should be disabled if the libopus audio
  // decoder isn't used, as we want to limit the initial behavior to
  // playbacks with software based audio where their threading behavior is
  // more straightforward.
  //
  // TODO(b/329686979): Make this work better with AdaptiveAudioDecoder,
  // where technically the stream can start with aac then transit into opus.
  return UseLibopusDecoder(audio_codec, drm_system,
                           force_platform_opus_decoder);
}

bool IsTunnelModeVideoDecoderSupported(const std::string& mime,
                                       bool is_encrypted) {
  return MediaCapabilitiesCache::GetInstance()->HasVideoDecoderFor(
      mime, is_encrypted, /*must_support_hdr=*/false,
      /*must_support_tunnel_mode=*/true);
}

// Returns a callback that adjusts the output format of AdaptiveAudioDecoder
// to the format returned by |sink| for |audio_stream_info|, or nullptr if no
// adjustment is needed.
// The audio renderer configures itself and the sink with the number of
// channels and the sampling rate returned by the sink, so adjust the decoder
// output to match them.  As AdaptiveAudioDecoder resamples the audio when it
// adjusts the output format, setting the sampling rate here as well avoids
// resampling the audio again in the renderer.
// TODO(b/568452069): Ideally |resampler_| and |channel_mixer_| should be moved
// out of AdaptiveAudioDecoder and into the audio renderer, so the renderer can
// convert the audio to the format required by the sink in one place.
// Adjusting the decoder output here is a shortcut for now.
AdaptiveAudioDecoder::OutputFormatAdjustmentCallback
CreateOutputFormatAdjustmentCallback(const AudioStreamInfo& audio_stream_info,
                                     const AudioRendererSink& sink) {
  const int source_channels = audio_stream_info.number_of_channels;
  const int source_samples_per_second =
      static_cast<int>(audio_stream_info.samples_per_second);
  const int output_channels = sink.GetOutputNumberOfChannels(source_channels);
  const int output_samples_per_second =
      sink.GetNearestSupportedSampleFrequency(source_samples_per_second);
  if (output_channels == source_channels &&
      output_samples_per_second == source_samples_per_second) {
    return nullptr;
  }

  SB_LOG(INFO) << "Audio decoder output is adjusted from " << source_channels
               << " channel(s) at " << source_samples_per_second << "Hz to "
               << output_channels << " channel(s) at "
               << output_samples_per_second << "Hz.";
  return [output_channels, output_samples_per_second](SbMediaAudioSampleType*,
                                                      int* samples_per_second,
                                                      int* number_of_channels) {
    SB_CHECK(samples_per_second);
    SB_CHECK(number_of_channels);
    *samples_per_second = output_samples_per_second;
    *number_of_channels = output_channels;
  };
}

class PlayerComponentsPassthrough : public PlayerComponents {
 public:
  PlayerComponentsPassthrough(
      std::unique_ptr<AudioRendererPassthrough> audio_renderer,
      std::unique_ptr<VideoRenderer> video_renderer)
      : audio_renderer_(std::move(audio_renderer)),
        video_renderer_(std::move(video_renderer)) {}

 private:
  // PlayerComponents methods
  MediaTimeProvider* GetMediaTimeProvider() override {
    return audio_renderer_.get();
  }
  AudioRenderer* GetAudioRenderer() override { return audio_renderer_.get(); }
  VideoRenderer* GetVideoRenderer() override { return video_renderer_.get(); }

  std::unique_ptr<AudioRendererPassthrough> audio_renderer_;
  std::unique_ptr<VideoRenderer> video_renderer_;
};

class PlayerComponentsFactory : public PlayerComponents::Factory {
 public:
  PlayerComponentsFactory()
#if !BUILDFLAG(IS_STARBOARD)
      : force_platform_opus_decoder_(features::FeatureList::IsEnabled(
            features::kForcePlatformOpusDecoder)) {
    SB_LOG_IF(INFO, force_platform_opus_decoder_)
        << "kForcePlatformOpusDecoder is set to true, force using platform opus"
        << " codec instead of libopus.";
#else
      : force_platform_opus_decoder_(false) {
#endif
  }

  NonNullResult<std::unique_ptr<PlayerComponents>> CreateComponents(
      const CreationParameters& creation_parameters) override {
    const auto& experimental_features =
        creation_parameters.experimental_features();

    if (experimental_features.GetBool(kMediaEnableAv1StartupOptimization)) {
      MediaCapabilitiesCache::GetInstance()->SetAv1OptEnabled(true);
      SB_LOG(INFO) << "`enable_av1_startup_optimization` is set to true.";
    }
    const NdkAudioMode ndk_audio_mode = GetNdkAudioMode(experimental_features);
    AudioTrack::SetNdkAudioTrackEnabled(ndk_audio_mode ==
                                        NdkAudioMode::kAudioTrack);
    SB_LOG(INFO) << "`ndk_audio_mode` is set to " << ToString(ndk_audio_mode);
    if (creation_parameters.audio_codec() != kSbMediaAudioCodecAc3 &&
        creation_parameters.audio_codec() != kSbMediaAudioCodecEac3) {
      SB_LOG(INFO) << "Creating non-passthrough components.";
      return PlayerComponents::Factory::CreateComponents(creation_parameters);
    }

    auto playback_config_result =
        ResolvePlaybackConfig(creation_parameters, /*is_passthrough=*/true);
    if (!playback_config_result) {
      return Failure(playback_config_result.error());
    }
    const ResolvedPlaybackConfig& playback_config =
        playback_config_result.value();

    auto audio_renderer = AudioRendererPassthrough::Create(
        creation_parameters.job_queue(),
        creation_parameters.audio_stream_info(),
        creation_parameters.drm_system(),
        playback_config.enable_flush_during_seek,
        playback_config.tunnel_mode_audio_session_id);
    if (!audio_renderer) {
      return Failure("Failed to create audio renderer.");
    }

    // Set max_video_input_size with a positive value to overwrite
    // MediaFormat.KEY_MAX_INPUT_SIZE. Use 0 as default value.
    int max_video_input_size = creation_parameters.max_video_input_size();
    SB_LOG_IF(INFO, max_video_input_size > 0)
        << "The maximum size in bytes of a buffer of data is "
        << max_video_input_size;

    std::unique_ptr<VideoRenderer> video_renderer;
    if (creation_parameters.video_codec() != kSbMediaVideoCodecNone) {
      auto video_decoder = CreateVideoDecoder(
          creation_parameters, playback_config.tunnel_mode_config,
          max_video_input_size, playback_config.enable_flush_during_seek);
      if (video_decoder) {
        auto video_decoder_impl = std::move(video_decoder.value());
        auto video_render_algorithm = video_decoder_impl->GetRenderAlgorithm();
        auto video_renderer_sink = video_decoder_impl->GetSink();
        auto media_time_provider = audio_renderer.value().get();

        VideoRendererImpl::Options video_renderer_options;
        video_renderer_options.min_input_buffers =
            experimental_features.Get(kMediaVideoRendererMinInputBuffers);
        video_renderer_options.min_decoded_frames =
            experimental_features.Get(kMediaVideoRendererMinDecodedFrames);
        video_renderer_options.enable_video_renderer_vsp_adjustment =
            experimental_features.GetBool(
                kMediaEnableVideoRendererVspAdjustment);
        video_renderer_options.enable_trivial_optimizations =
            experimental_features.GetBool(kMediaEnableTrivialOptimizations);

        video_renderer = std::make_unique<VideoRendererImpl>(
            creation_parameters.job_queue(), std::move(video_decoder_impl),
            media_time_provider, std::move(video_render_algorithm),
            video_renderer_sink, video_renderer_options);
      } else {
        return Failure("Failed to create video decoder: " +
                       video_decoder.error());
      }
    }
    return std::make_unique<PlayerComponentsPassthrough>(
        std::move(audio_renderer.value()), std::move(video_renderer));
  }

  Result<MediaComponents> CreateSubComponents(
      const CreationParameters& creation_parameters) override {
    const std::string audio_mime =
        creation_parameters.audio_codec() != kSbMediaAudioCodecNone
            ? creation_parameters.audio_mime()
            : "";
    if (!audio_mime.empty() && !MimeType::Create(audio_mime)) {
      return Failure("Invalid audio MIME: '" + audio_mime + "'");
    }

    auto playback_config_result =
        ResolvePlaybackConfig(creation_parameters, /*is_passthrough=*/false);
    if (!playback_config_result) {
      return Failure(playback_config_result.error());
    }
    const ResolvedPlaybackConfig& playback_config =
        playback_config_result.value();
    const VideoMimeParams& video_mime_params =
        playback_config.video_mime_params;
    const auto& tunnel_mode_config = playback_config.tunnel_mode_config;
    const auto& tunnel_mode_audio_session_id =
        playback_config.tunnel_mode_audio_session_id;
    const bool enable_flush_during_seek =
        playback_config.enable_flush_during_seek;

    const auto& experimental_features =
        creation_parameters.experimental_features();
    bool enable_reset_audio_decoder =
        ShouldEnableResetAudioDecoder(experimental_features) ||
        video_mime_params.enable_reset_audio_decoder;
    SB_LOG_IF(INFO, enable_reset_audio_decoder)
        << "`enable_reset_audio_decoder` is set to true, force resetting"
        << " audio decoder during Reset().";

#if !BUILDFLAG(IS_STARBOARD)
    bool allow_flush_audio_track_during_seek =
        FeatureList::IsEnabled(features::kForceFlushAudioTrackDuringReset) ||
        experimental_features.GetBool(kMediaFlushAudioTrackDuringSeek);
    const bool restart_on_audio_threshold_growth = FeatureList::IsEnabled(
        features::kRestartPlaybackOnAudioThresholdGrowth);
#else
    bool allow_flush_audio_track_during_seek =
        experimental_features.GetBool(kMediaFlushAudioTrackDuringSeek);
    const bool restart_on_audio_threshold_growth = false;
#endif
    SB_LOG_IF(INFO, allow_flush_audio_track_during_seek)
        << "`kForceFlushAudioTrackDuringReset` is set to true, force flushing"
        << " audio track during Reset().";

    MediaComponents components;
    JobQueue* job_queue = creation_parameters.job_queue();

    if (creation_parameters.audio_codec() != kSbMediaAudioCodecNone) {
      // TODO: b/500811542 - Connect to H5VCC.
      const bool allow_audio_writing_on_pause =
          experimental_features.GetBool(kMediaAllowAudioWritingOnPause);
      SB_LOG_IF(INFO, allow_audio_writing_on_pause)
          << "allow_audio_writing_on_pause is set to true.";

      const bool enable_video_renderer_vsp_adjustment =
          experimental_features.GetBool(kMediaEnableVideoRendererVspAdjustment);
      SB_LOG_IF(INFO, enable_video_renderer_vsp_adjustment)
          << "enable_video_renderer_vsp_adjustment is set to true.";

      const bool pause_using_audio_track_state =
          experimental_features.GetBool(kMediaPauseUsingAudioTrackState);
      SB_LOG_IF(INFO, pause_using_audio_track_state)
          << "pause_using_audio_track_state is set to true.";

      const bool force_platform_opus_decoder = force_platform_opus_decoder_;
      auto decoder_creator =
          [enable_flush_during_seek, force_platform_opus_decoder, job_queue](
              const AudioStreamInfo& audio_stream_info,
              SbDrmSystem drm_system) -> std::unique_ptr<AudioDecoder> {
        if (UseLibopusDecoder(audio_stream_info.codec, drm_system,
                              force_platform_opus_decoder)) {
          return OpusAudioDecoder::Create(job_queue, audio_stream_info);
        } else if (audio_stream_info.codec == kSbMediaAudioCodecAac ||
                   audio_stream_info.codec == kSbMediaAudioCodecOpus) {
          auto audio_decoder_impl = MediaCodecAudioDecoder::Create(
              job_queue, audio_stream_info, drm_system,
              enable_flush_during_seek);
          if (audio_decoder_impl) {
            return std::move(audio_decoder_impl.value());
          }
        } else {
          SB_LOG(ERROR) << "Unsupported audio codec "
                        << audio_stream_info.codec;
        }
        return nullptr;
      };

      AudioRendererSinkAndroid::Options sink_options;
      sink_options.tunnel_mode_audio_session_id = tunnel_mode_audio_session_id;
      sink_options.enable_video_renderer_vsp_adjustment =
          enable_video_renderer_vsp_adjustment;
      sink_options.allow_flush_during_seek =
          allow_flush_audio_track_during_seek;
      sink_options.ndk_audio_pull_sink_mode =
          ToNdkAudioPullSinkMode(GetNdkAudioMode(experimental_features));
      sink_options.audio_track_options.allow_audio_writing_on_pause =
          allow_audio_writing_on_pause;
      sink_options.audio_track_options.pause_using_audio_track_state =
          pause_using_audio_track_state;
      sink_options.audio_track_options.restart_on_audio_threshold_growth =
          restart_on_audio_threshold_growth;

      auto renderer_sink = std::make_unique<AudioRendererSinkAndroid>(
          creation_parameters.audio_stream_info(), sink_options);

      components.audio.decoder = std::make_unique<AdaptiveAudioDecoder>(
          job_queue, creation_parameters.audio_stream_info(),
          creation_parameters.drm_system(), decoder_creator,
          enable_reset_audio_decoder,
          CreateOutputFormatAdjustmentCallback(
              creation_parameters.audio_stream_info(), *renderer_sink));
      components.audio.renderer_sink = std::move(renderer_sink);
    }

    if (creation_parameters.video_codec() != kSbMediaVideoCodecNone) {
      // Set max_video_input_size with a positive value to overwrite
      // MediaFormat.KEY_MAX_INPUT_SIZE. Use 0 as default value.
      int max_video_input_size = creation_parameters.max_video_input_size();
      SB_LOG_IF(INFO, max_video_input_size > 0)
          << "The maximum size in bytes of a buffer of data is "
          << max_video_input_size;

      if (experimental_features.GetBool(
              kMediaEnableVideoRendererVspAdjustment) &&
          !experimental_features.GetBool(kMediaAllowAudioWritingOnPause)) {
        return Failure(
            "Video renderer vsp adjustment needs to be enabled with audio "
            "writing on pause.");
      }

      auto video_decoder_result =
          CreateVideoDecoder(creation_parameters, tunnel_mode_config,
                             max_video_input_size, enable_flush_during_seek);
      if (video_decoder_result) {
        auto video_decoder_impl = std::move(video_decoder_result.value());
        components.video.render_algorithm =
            video_decoder_impl->GetRenderAlgorithm();
        components.video.renderer_sink = video_decoder_impl->GetSink();
        components.video.decoder = std::move(video_decoder_impl);
      } else {
        return Failure("Failed to create video decoder: " +
                       video_decoder_result.error());
      }
    }

    return components;
  }

  struct TunnelModeConfig {
    int audio_session_id = -1;
    bool force_secure_pipeline = false;
  };

  struct ResolvedPlaybackConfig {
    VideoMimeParams video_mime_params;
    bool enable_flush_during_seek = false;
    std::optional<TunnelModeConfig> tunnel_mode_config;
    std::optional<int> tunnel_mode_audio_session_id;
  };

  Result<ResolvedPlaybackConfig> ResolvePlaybackConfig(
      const CreationParameters& creation_parameters,
      bool is_passthrough) {
    auto video_mime_params_result = ParseVideoMimeParams(creation_parameters);
    if (!video_mime_params_result) {
      return Failure(video_mime_params_result.error());
    }

    ResolvedPlaybackConfig config;
    config.video_mime_params = video_mime_params_result.value();

    const auto& experimental_features =
        creation_parameters.experimental_features();
    config.enable_flush_during_seek =
        ShouldEnableFlushDuringSeek(experimental_features,
                                    creation_parameters.drm_system()) ||
        config.video_mime_params.enable_flush_during_seek;
    SB_LOG_IF(INFO, config.enable_flush_during_seek)
        << "`enable_flush_during_seek` is set to true, force flushing audio"
        << (is_passthrough ? " passthrough" : "") << " decoder during Reset().";

    bool enable_tunnel_mode = false;
    if (creation_parameters.audio_codec() != kSbMediaAudioCodecNone &&
        creation_parameters.video_codec() != kSbMediaVideoCodecNone) {
#if !BUILDFLAG(IS_STARBOARD)
      const bool force_tunnel_mode =
          FeatureList::IsEnabled(features::kForceTunnelMode);
#else
      const bool force_tunnel_mode = false;
#endif
      enable_tunnel_mode =
          force_tunnel_mode || config.video_mime_params.tunnel_mode;
      SB_LOG(INFO) << "Tunnel mode is "
                   << (enable_tunnel_mode ? "enabled." : "disabled.");
    } else {
      SB_LOG(INFO) << "Tunnel mode requires both an audio and video stream. "
                   << "Audio codec: "
                   << GetMediaAudioCodecName(creation_parameters.audio_codec())
                   << ", Video codec: "
                   << GetMediaVideoCodecName(creation_parameters.video_codec())
                   << ". Tunnel mode is disabled.";
    }

    if (enable_tunnel_mode) {
      config.tunnel_mode_config = CreateTunnelModeConfig(creation_parameters);
      if (!config.tunnel_mode_config) {
        return Failure("Tunnel mode is enabled but not supported.");
      }
      config.tunnel_mode_audio_session_id =
          config.tunnel_mode_config->audio_session_id;
      SB_LOG(INFO) << (is_passthrough
                           ? "Creating passthrough components in tunnel mode "
                             "with audio session id "
                           : "Create tunnel mode pipeline with audio session "
                             "id ")
                   << *config.tunnel_mode_audio_session_id << '.';
    } else {
      SB_LOG(INFO) << (is_passthrough
                           ? "Creating passthrough components in non-tunnel "
                             "mode."
                           : "Create non-tunnel mode pipeline.");
    }

    return config;
  }

  MediaCodecVideoDecoder::Options BuildVideoDecoderOptions(
      const ExperimentalFeatures& experimental_features,
      const std::string& max_video_capabilities) const {
    MediaCodecVideoDecoder::Options options;
    options.require_software_codec = IsSoftwareDecoderRequired(
        experimental_features, max_video_capabilities);
    options.skip_flush_on_decoder_teardown =
        experimental_features.GetBool(kMediaSkipFlushOnDecoderTeardown);
    options.skip_video_frames_over_60_fps =
        experimental_features.GetBool(kMediaSkipVideoFramesOver60Fps);
    options.ignore_stale_rendered_frames_after_seek =
        experimental_features.GetBool(kMediaIgnoreStaleRenderedFramesAfterSeek);
    options.initialize_video_codec_with_color_metadata =
        experimental_features.GetBool(
            kMediaInitializeVideoCodecWithColorMetadata);
    options.start_preroll_deadline_at_codec_creation =
        experimental_features.GetBool(
            kMediaStartPrerollDeadlineAtCodecCreation);
    options.enable_trivial_optimizations =
        experimental_features.GetBool(kMediaEnableTrivialOptimizations);
    options.enable_codec_thread_improvements =
        experimental_features.GetBool(kMediaEnableCodecThreadImprovements);
    options.enable_ndk_video = experimental_features.GetBool(kMediaNdkVideo);
    options.decoder_improvements_flags =
        GetAndroidVideoDecoderImprovementsFlags(experimental_features);
    options.initial_number_of_preroll_frames =
        experimental_features.Get(kMediaVideoDecoderInitialPrerollCount)
            .value_or(MediaCodecVideoDecoder::Options::
                          kDefaultInitialPrerollFrameCount);
    options.max_codec_creation_retries = std::max(
        0, experimental_features.Get(kMediaVideoCodecCreationRetryCount)
               .value_or(0));
    options.codec_creation_retry_base_delay_us =
        std::max(0,
                 experimental_features.Get(kMediaVideoCodecCreationRetryDelayMs)
                     .value_or(0)) *
        1'000LL;
    return options;
  }

  NonNullResult<std::unique_ptr<MediaCodecVideoDecoder>> CreateVideoDecoder(
      const CreationParameters& creation_parameters,
      std::optional<TunnelModeConfig> tunnel_mode_config,
      int max_video_input_size,
      bool enable_flush_during_seek) {
    auto experimental_features = creation_parameters.experimental_features();

#if !BUILDFLAG(IS_STARBOARD)
    const bool apply_pre_android_u_delays =
        android_get_device_api_level() < kAndroidApiLevelU;
    int64_t flush_delay_usec =
        apply_pre_android_u_delays ? features::kFlushDelayUsec.Get() : 0;
    int64_t reset_delay_usec =
        apply_pre_android_u_delays ? features::kResetDelayUsec.Get() : 0;
#else
    int64_t flush_delay_usec = 0;
    int64_t reset_delay_usec = 0;
#endif

    SB_LOG_IF(INFO, enable_flush_during_seek)
        << "`enable_flush_during_seek` is set to true, force flushing video"
        << " decoder during Reset().";
    SB_LOG_IF(INFO, flush_delay_usec > 0)
        << "`kFlushDelayUsec` is set to > 0, force a delay of "
        << flush_delay_usec << "us during Flush().";
    SB_LOG_IF(INFO, reset_delay_usec > 0)
        << "`kResetDelayUsec` is set to > 0, force a delay of "
        << reset_delay_usec << "us during Reset().";

    bool use_dual_threads = ShouldUseDualThreads(
        creation_parameters.audio_codec(), creation_parameters.drm_system(),
        experimental_features, force_platform_opus_decoder_);

    MediaCodecVideoDecoder::TunnelModeConfig decoder_tunnel_mode_config;
    if (tunnel_mode_config) {
      decoder_tunnel_mode_config.audio_session_id =
          tunnel_mode_config->audio_session_id;
      decoder_tunnel_mode_config.force_secure_pipeline =
          tunnel_mode_config->force_secure_pipeline;
    }

    return MediaCodecVideoDecoder::Create(
        creation_parameters.job_queue(),
        {creation_parameters.video_stream_info(),
         creation_parameters.drm_system(), creation_parameters.output_mode(),
         creation_parameters.decode_target_graphics_context_provider(),
         creation_parameters.surface_view(),
         creation_parameters.max_video_capabilities(),
         creation_parameters.max_video_resolution()},
        decoder_tunnel_mode_config,
        {max_video_input_size, enable_flush_during_seek, use_dual_threads,
         BuildVideoDecoderOptions(
             experimental_features,
             creation_parameters.max_video_capabilities())},
        {reset_delay_usec, flush_delay_usec});
  }

  bool IsTunnelModeSupported(const CreationParameters& creation_parameters,
                             bool* force_secure_pipeline_under_tunnel_mode) {
    SB_CHECK(force_secure_pipeline_under_tunnel_mode);
    *force_secure_pipeline_under_tunnel_mode = false;

    const bool is_passthrough =
        creation_parameters.audio_codec() == kSbMediaAudioCodecAc3 ||
        creation_parameters.audio_codec() == kSbMediaAudioCodecEac3;

    if (is_passthrough) {
      if (android_get_device_api_level() < kAndroidApiLevelU) {
        SB_LOG(INFO) << "Disable tunnel mode because passthrough under tunnel "
                        "mode requires Android API level "
                     << kAndroidApiLevelU << " or later, current API level is "
                     << android_get_device_api_level() << ".";
        return false;
      }
      // Passthrough writes the compressed bitstream to the AudioTrack directly,
      // so we need to verify that direct playback with hardware A/V sync is
      // supported for the stream's format.
      const int encoding = GetAudioFormatSampleType(
          creation_parameters.audio_codec() == kSbMediaAudioCodecAc3
              ? kSbMediaAudioCodingTypeAc3
              : kSbMediaAudioCodingTypeDolbyDigitalPlus);
      const int samples_per_second =
          creation_parameters.audio_stream_info().samples_per_second;
      const int number_of_channels =
          creation_parameters.audio_stream_info().number_of_channels;
      if (!MediaCapabilitiesCache::GetInstance()->IsTunneledAudioSupported(
              encoding, samples_per_second, number_of_channels)) {
        SB_LOG(INFO) << "Disable tunnel mode because tunneled passthrough is "
                        "not supported for codec "
                     << GetMediaAudioCodecName(
                            creation_parameters.audio_codec())
                     << ", sample rate " << samples_per_second << ", channels "
                     << number_of_channels << ".";
        return false;
      }
    } else if (!SbAudioSinkIsAudioSampleTypeSupported(
                   kSbMediaAudioSampleTypeInt16Deprecated)) {
      SB_LOG(INFO) << "Disable tunnel mode because int16 sample is required "
                      "but not supported.";
      return false;
    }

    if (creation_parameters.output_mode() != kSbPlayerOutputModePunchOut) {
      SB_LOG(INFO)
          << "Disable tunnel mode because output mode is not punchout.";
      return false;
    }

    if (creation_parameters.audio_codec() == kSbMediaAudioCodecNone) {
      SB_LOG(INFO) << "Disable tunnel mode because audio codec is none.";
      return false;
    }

    if (creation_parameters.video_codec() == kSbMediaVideoCodecNone) {
      SB_LOG(INFO) << "Disable tunnel mode because video codec is none.";
      return false;
    }

    const char* mime =
        SupportedVideoCodecToMimeType(creation_parameters.video_codec());
    if (!mime) {
      SB_LOG(INFO) << "Disable tunnel mode because "
                   << creation_parameters.video_codec() << " is not supported.";
      return false;
    }
    DrmSystem* drm_system_ptr =
        static_cast<DrmSystem*>(creation_parameters.drm_system());
    bool is_encrypted = drm_system_ptr && drm_system_ptr->GetMediaCrypto();
    if (IsTunnelModeVideoDecoderSupported(mime, is_encrypted)) {
      return true;
    }

    if (kForceSecurePipelineInTunnelModeWhenRequired && !is_encrypted) {
      auto support_tunnel_mode_under_secure_pipeline =
          IsTunnelModeVideoDecoderSupported(mime, /*is_encrypted=*/true);
      if (support_tunnel_mode_under_secure_pipeline) {
        *force_secure_pipeline_under_tunnel_mode = true;
        return true;
      }
    }

    SB_LOG(INFO) << "Disable tunnel mode because no tunneled decoder for "
                 << mime << '.';
    return false;
  }

 private:
  // Playback options that the web app can set as video MIME parameters.
  struct VideoMimeParams {
    bool tunnel_mode = false;
    bool enable_flush_during_seek = false;
    bool enable_reset_audio_decoder = false;
  };

  // Returns the default params when there is no video, and a failure when the
  // video MIME or any of the params is invalid.
  static Result<VideoMimeParams> ParseVideoMimeParams(
      const CreationParameters& creation_parameters) {
    if (creation_parameters.video_codec() == kSbMediaVideoCodecNone ||
        creation_parameters.video_mime().empty()) {
      return VideoMimeParams();
    }

    const std::string& video_mime = creation_parameters.video_mime();
    auto video_mime_type = MimeType::Create(video_mime);
    if (!video_mime_type ||
        !video_mime_type->ValidateBoolParameter(kMimeParamTunnelMode) ||
        !video_mime_type->ValidateBoolParameter(
            kMimeParamEnableFlushDuringSeek) ||
        !video_mime_type->ValidateBoolParameter(
            kMimeParamEnableResetAudioDecoder)) {
      return Failure("Invalid video MIME: '" + video_mime + "'");
    }

    return VideoMimeParams{
        /*tunnel_mode=*/
        video_mime_type->GetParamBoolValue(kMimeParamTunnelMode, false),
        /*enable_flush_during_seek=*/
        video_mime_type->GetParamBoolValue(kMimeParamEnableFlushDuringSeek,
                                           false),
        /*enable_reset_audio_decoder=*/
        video_mime_type->GetParamBoolValue(kMimeParamEnableResetAudioDecoder,
                                           false),
    };
  }

  // Returns the tunnel mode configuration, or std::nullopt when tunnel mode
  // isn't supported or the audio session id can't be generated.
  std::optional<TunnelModeConfig> CreateTunnelModeConfig(
      const CreationParameters& creation_parameters) {
    bool force_secure_pipeline = false;
    if (!IsTunnelModeSupported(creation_parameters, &force_secure_pipeline)) {
      return std::nullopt;  // IsTunnelModeSupported() logs the reason.
    }

    JNIEnv* env = AttachCurrentThread();
    std::optional<int> tunnel_mode_audio_session_id =
        AudioOutputManager::GetInstance()->GenerateTunnelModeAudioSessionId(
            env, creation_parameters.audio_stream_info().number_of_channels);

    // AudioManager.generateAudioSessionId() return ERROR (-1) to indicate a
    // failure, please see the following url for more details:
    // https://developer.android.com/reference/android/media/AudioManager#generateAudioSessionId()
    if (!tunnel_mode_audio_session_id) {
      SB_LOG(WARNING) << "Failed to generate audio session id for tunnel mode.";
      return std::nullopt;
    }

    return TunnelModeConfig{
        /*audio_session_id=*/*tunnel_mode_audio_session_id,
        /*force_secure_pipeline=*/force_secure_pipeline,
    };
  }

  const bool force_platform_opus_decoder_;
};

}  // namespace
// static
std::unique_ptr<PlayerComponents::Factory> PlayerComponents::Factory::Create() {
  return std::make_unique<PlayerComponentsFactory>();
}

// static
bool PlayerComponents::Factory::OutputModeSupported(
    SbPlayerOutputMode output_mode,
    SbMediaVideoCodec codec,
    SbDrmSystem drm_system) {
  if (output_mode == kSbPlayerOutputModePunchOut) {
    return true;
  }

  if (output_mode == kSbPlayerOutputModeDecodeToTexture) {
    if (!SbDrmSystemIsValid(drm_system)) {
      return true;
    }
    DrmSystem* android_drm_system = static_cast<DrmSystem*>(drm_system);
    bool require_secure_decoder = android_drm_system->require_secured_decoder();
    SB_LOG_IF(INFO, require_secure_decoder)
        << "Output mode under decode-to-texture is not supported due to secure "
           "decoder is required.";
    return !require_secure_decoder;
  }

  return false;
}

}  // namespace starboard
