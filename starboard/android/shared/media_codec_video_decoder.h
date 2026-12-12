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

#ifndef STARBOARD_ANDROID_SHARED_MEDIA_CODEC_VIDEO_DECODER_H_
#define STARBOARD_ANDROID_SHARED_MEDIA_CODEC_VIDEO_DECODER_H_

#include <jni.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "starboard/android/shared/decode_target.h"
#include "starboard/android/shared/drm_system.h"
#include "starboard/android/shared/max_media_codec_output_buffers_lookup_table.h"
#include "starboard/android/shared/media_codec.h"
#include "starboard/android/shared/media_codec_decoder.h"
#include "starboard/android/shared/video_frame_tracker.h"
#include "starboard/android/shared/video_surface_texture_bridge.h"
#include "starboard/android/shared/video_window.h"
#include "starboard/common/pass_key.h"
#include "starboard/common/ref_counted.h"
#include "starboard/common/result.h"
#include "starboard/common/size.h"
#include "starboard/decode_target.h"
#include "starboard/media.h"
#include "starboard/player.h"
#include "starboard/shared/internal_only.h"
#include "starboard/shared/starboard/experimental_features.h"
#include "starboard/shared/starboard/media/media_util.h"
#include "starboard/shared/starboard/player/filter/video_decoder_internal.h"
#include "starboard/shared/starboard/player/filter/video_render_algorithm.h"
#include "starboard/shared/starboard/player/filter/video_renderer_sink.h"
#include "starboard/shared/starboard/player/input_buffer_internal.h"
#include "starboard/shared/starboard/player/job_queue.h"
#include "third_party/jni_zero/jni_zero.h"

namespace starboard {

// Bitfield flags for `kMediaAndroidVideoDecoderImprovements`
// ("Media.AndroidVideoDecoderImprovements"). Non-positive values (<= 0) are
// treated as disabled/placebo. Follow-up changes will add additional
// improvement bits.
namespace android_video_decoder_improvements {

// Note: Only bits 0 to 30 are supported. Bit 31 (the sign bit) must not be
// used as a flag because negative values are treated as disabled/placebo.

// Guards video surface reset and cleanup in `~MediaCodecVideoDecoder()` by
// video surface ownership.
inline constexpr uint32_t kGuardSurfaceResetAndCleanupByOwnership = 1u << 0;

}  // namespace android_video_decoder_improvements

inline uint32_t GetAndroidVideoDecoderImprovementsFlags(
    const ExperimentalFeatures& experimental_features) {
  const int flags =
      experimental_features.Get(kMediaAndroidVideoDecoderImprovements)
          .value_or(0);
  return flags > 0 ? static_cast<uint32_t>(flags) : 0u;
}

inline bool IsAndroidVideoDecoderImprovementEnabled(
    uint32_t decoder_improvements_flags,
    uint32_t improvement_flag) {
  return (decoder_improvements_flags & improvement_flag) != 0;
}

class MediaCodecVideoDecoder : public VideoDecoder,
                               public MediaCodecDecoder::Host,
                               public VideoSurfaceTextureBridge::Host,
                               private JobQueue::JobOwner,
                               private VideoSurfaceHolder {
 public:
  struct StreamConfig {
    VideoStreamInfo video_stream_info;
    SbDrmSystem drm_system = kSbDrmSystemInvalid;
    SbPlayerOutputMode output_mode = kSbPlayerOutputModeInvalid;
    SbDecodeTargetGraphicsContextProvider*
        decode_target_graphics_context_provider = nullptr;
    void* surface_view = nullptr;
    std::string max_video_capabilities;
    std::string max_video_resolution;
  };

  struct TunnelModeConfig {
    std::optional<int> audio_session_id;
    bool force_secure_pipeline = false;
  };

  struct PipelineConfig {
    int max_input_size = 0;
    bool enable_flush_during_seek = false;
    bool use_dual_threads = true;
    ExperimentalFeatures experimental_features;
  };

  struct PlatformOptions {
    int64_t reset_delay_usec = 0;
    int64_t flush_delay_usec = 0;
  };

  // Operations on the video surface of VideoSurfaceView, which punch-out
  // decoders render to unless |StreamConfig::surface_view| is set. They are
  // forwarded to the corresponding VideoSurfaceHolder functions, e.g. Acquire()
  // to AcquireVideoSurface(), unless replaced via CreateForTesting().
  class VideoSurface {
   public:
    virtual ~VideoSurface() = default;

    virtual jni_zero::ScopedJavaLocalRef<jobject> Acquire() = 0;
    virtual void Release() = 0;
    virtual bool IsHeldByAnotherHolder() const = 0;
    virtual void CleanUp(
        SbDecodeTargetGraphicsContextProvider* gpu_provider) = 0;
    virtual void Reset() = 0;
    virtual void SetVisible(bool visible) = 0;
    virtual void ShowWithNextFrame() = 0;
  };

  class Sink;

  static NonNullResult<std::unique_ptr<MediaCodecVideoDecoder>> Create(
      JobQueue* job_queue,
      const StreamConfig& stream_config,
      const TunnelModeConfig& tunnel_mode_config,
      const PipelineConfig& pipeline_config,
      const PlatformOptions& platform_options);

  // |video_surface| replaces the operations on the video surface of
  // VideoSurfaceView if not null, and must outlive the decoder.
  // |media_codec_factory| may outlive the decoder: a codec creation that is in
  // flight on the helper thread when the decoder is destroyed keeps using it,
  // see |kMediaAsyncVideoCodecCreation|.
  static NonNullResult<std::unique_ptr<MediaCodecVideoDecoder>>
  CreateForTesting(std::shared_ptr<MediaCodec::Factory> media_codec_factory,
                   VideoSurface* video_surface,
                   JobQueue* job_queue,
                   const StreamConfig& stream_config,
                   const TunnelModeConfig& tunnel_mode_config,
                   const PipelineConfig& pipeline_config,
                   const PlatformOptions& platform_options);

  // Blocks until all jobs currently queued on the async codec creation helper
  // thread have finished.
  static void FlushAsyncCodecCreationRunnerForTesting();
  // Returns whether any cancelled async codec creations are still pending
  // release on the helper thread.
  static bool HasOrphanedCodecsForTesting();

  MediaCodecVideoDecoder(
      PassKey<MediaCodecVideoDecoder>,
      std::shared_ptr<MediaCodec::Factory> media_codec_factory,
      VideoSurface* video_surface,
      JobQueue* job_queue,
      const StreamConfig& stream_config,
      const TunnelModeConfig& tunnel_mode_config,
      const PipelineConfig& pipeline_config,
      const PlatformOptions& platform_options,
      std::string* error_message);

  ~MediaCodecVideoDecoder() override;

  scoped_refptr<VideoRendererSink> GetSink();
  std::unique_ptr<VideoRenderAlgorithm> GetRenderAlgorithm();

  void Initialize(const DecoderStatusCB& decoder_status_cb,
                  const ErrorCB& error_cb) override;
  size_t GetPrerollFrameCount() const override;
  int64_t GetPrerollTimeout() const override;
  // As we hold output buffers received from MediaCodec, the max number of
  // cached frames depends on the max number of output buffers in MediaCodec,
  // which is device dependent. The media decoder may stall if we hold all
  // output buffers. But it would continue working once we release output
  // buffer.
  size_t GetMaxNumberOfCachedFrames() const override { return 12; }

  void WriteInputBuffers(const InputBuffers& input_buffers) override;
  void WriteEndOfStream() override;
  void Reset() override;
  void ResetForTeardown() override;
  SbDecodeTarget GetCurrentDecodeTarget() override;

  void UpdateDecodeTargetSizeAndContentRegion_Locked();
  void SetPlaybackRate(double playback_rate);

  void OnFrameAvailable() override;
  void OnSurfaceDestroyed() override;

 private:
  // Outcome of a successful InitializeCodec() call. With kPending, the codec
  // doesn't exist yet: either a retry of its creation is scheduled, or its
  // creation is in flight on the helper thread, see
  // IsCodecCreationPending().
  enum class CodecInitStatus { kCreated, kPending };

  // The creation of a MediaCodec on the helper thread, shared between the
  // decoder and that thread. See |kMediaAsyncVideoCodecCreation|.
  class AsyncCodecCreation;

  // Attempt to initialize the codec: estimates the fps if needed, prepares the
  // output surface and creates the media decoder. A failure to create the
  // MediaCodec itself is retried later while retry budget remains, keeping the
  // prepared surface, and kPending is returned. With
  // |enable_async_codec_creation_|, the MediaCodec is created on the helper
  // thread instead, and kPending is returned as well. On failure, the caller
  // tears the codec down with TeardownCodec().
  Result<CodecInitStatus> InitializeCodec(
      const VideoStreamInfo& video_stream_info);
  // True from InitializeCodec() returning kPending until the codec is created,
  // its creation has failed for good, or it is cancelled. Meanwhile, the
  // decoder holds its output surface, buffers the inputs in
  // |pending_input_buffers_|, and defers the end of stream.
  bool IsCodecCreationPending() const {
    return codec_creation_retry_job_ || async_codec_creation_;
  }
  // Sets up the surface the codec renders to: the Android video surface in
  // punch-out mode, or a decode target in decode-to-texture mode. Reuses the
  // surface prepared by an earlier attempt that hasn't been torn down.
  Result<jni_zero::ScopedJavaLocalRef<jobject>> PrepareOutputSurface();
  // Creates the media decoder for |video_stream_info| rendering to
  // |j_output_surface|. If |prepared_codec| is not null, it is the MediaCodec
  // to use, created for the same arguments on the helper thread.
  Result<void> CreateMediaDecoder(
      const VideoStreamInfo& video_stream_info,
      const jni_zero::JavaRef<jobject>& j_output_surface,
      std::unique_ptr<MediaCodec::PreparedVideoCodec> prepared_codec);
  // Raises |max_video_size_| to the frame size of |video_stream_info| if
  // needed.
  void UpdateMaxVideoSize(const VideoStreamInfo& video_stream_info);
  // Handles the |result| of creating the media decoder rendering to
  // |j_output_surface|: schedules a retry on failure while retry budget
  // remains.
  Result<CodecInitStatus> OnMediaDecoderCreated(
      Result<void> result,
      const jni_zero::JavaRef<jobject>& j_output_surface);
  void RetryCodecCreation();
  // Starts creating the MediaCodec for |video_stream_info| rendering to
  // |j_output_surface| on the helper thread.
  void StartAsyncCodecCreation(
      const VideoStreamInfo& video_stream_info,
      const jni_zero::JavaRef<jobject>& j_output_surface);
  // Runs on the decoder thread once the helper thread has finished
  // |creation|, to start and take over its MediaCodec. Does nothing if
  // |creation| has been cancelled since.
  void OnAsyncCodecCreationDone(
      const std::shared_ptr<AsyncCodecCreation>& creation);
  // Abandons the codec creation in flight on the helper thread, if any. The
  // helper thread releases its MediaCodec, and no longer uses this object.
  void CancelAsyncCodecCreation();
  // Reports that a pending codec creation has failed for good with |error|,
  // and tears the codec down.
  void FailPendingCodecCreation(const std::string& error);
  // Cancels a pending codec creation, if any, releasing the buffered inputs
  // and the output surface kept for it.
  void CancelPendingCodecCreation();
  // Signals kNeedMoreInput while |pending_input_buffers_| has capacity during a
  // pending codec creation.
  void NotifyNeedMoreInputForPendingCreation();
  void TeardownCodec();

  void WriteInputBuffersInternal(const InputBuffers& input_buffers);
  void ProcessOutputBuffer(MediaCodec* media_codec_bridge,
                           const DequeueOutputResult& output,
                           int number_of_pending_inputs) override;
  void OnEndOfStreamWritten(MediaCodec* media_codec_bridge) override;
  void RefreshOutputFormat(MediaCodec* media_codec_bridge) override;
  bool Tick(MediaCodec* media_codec_bridge) override;
  void OnFlushing() override;
  bool IsBufferDecodeOnly(
      const scoped_refptr<InputBuffer>& input_buffer) override;

  void TryToSignalPrerollForTunnelMode();
  void OnFrameRendered(int64_t frame_timestamp);
  void OnFirstTunnelFrameReady();
  void OnTunnelModeCheckForNeedMoreInput();

  // Called with |rendered| set to true right before a frame is released to the
  // surface for rendering, or with false when it's released without rendering.
  void OnVideoFrameRelease(bool rendered);
  void MaybeHideVideoSurfaceOnTeardown();

  void ReportError(SbPlayerError error, const std::string& error_message);

  void ResetInternal(bool skip_flush);
  bool NeedsCodecTransition(
      const scoped_refptr<InputBuffer>& input_buffer) const;

  // These variables will be initialized inside ctor or Initialize() and will
  // not be changed during the life time of this class.
  const SbMediaVideoCodec video_codec_;
  DecoderStatusCB decoder_status_cb_;
  ErrorCB error_cb_;
  DrmSystem* drm_system_;
  const SbPlayerOutputMode output_mode_;
  SbDecodeTargetGraphicsContextProvider* const
      decode_target_graphics_context_provider_;
  std::optional<Size> max_video_size_;

  // Android doesn't officially support multi concurrent codecs. But the device
  // usually has at least one hardware decoder and Google's software decoders.
  // Google's software decoders can work concurrently. So, we use HW decoder for
  // the main player and SW decoder for sub players.
  const bool require_software_codec_;

  const std::optional<int> tunnel_mode_audio_session_id_;

  // Set the maximum size in bytes of an input buffer for video.
  const int max_video_input_size_;

  // Enable the use of dual-threading for video decoders. This separates the
  // single threaded decoder thread into separate input and output processing
  // threads when enabled.
  const bool use_dual_threads_;

  // SurfaceView from AndroidOverlay passed from StarboardRenderer to SbPlayer.
  jni_zero::ScopedJavaGlobalRef<jobject> surface_view_;

  const bool enable_flush_during_seek_;
  const int64_t reset_delay_usec_;
  const int64_t flush_delay_usec_;
  const bool skip_flush_on_decoder_teardown_;

  // Codec initialization will be delayed until the decoder receives enough
  // inputs to estimate video fps when |needs_fps_to_initialize_codec_| is true.
  const bool needs_fps_to_initialize_codec_;
  // Workaround for b/506257255, which skips some video frames to make the
  // effective frame rate no more than 60 fps. This is only used for tunnel
  // mode.
  const bool skip_video_frames_over_60_fps_;

  const bool ignore_stale_rendered_frames_after_seek_;
  const bool enable_trivial_optimizations_;
  const bool enable_codec_thread_improvements_;
  const bool enable_ndk_video_;
  // True if the MediaCodec is created on the helper thread, i.e. if
  // |kMediaAsyncVideoCodecCreation| is set and this decoder supports it. It
  // doesn't for encrypted, tunnel mode, decode-to-texture (software codec) and
  // NDK video playbacks, whose MediaCodec is created on the decoder thread as
  // usual.
  const bool enable_async_codec_creation_;
  const uint32_t decoder_improvements_flags_;
  // True if the video surface of VideoSurfaceView is hidden on teardown, and
  // shown together with the first frame of the next playback, instead of being
  // cleared via EGL. It's false when rendering to an AndroidOverlay surface,
  // i.e. |surface_view_|. See |kApplyTransactionToFrameOnSurfaceCleanup|.
  const bool apply_transaction_to_frame_on_surface_cleanup_;

  // On some platforms tunnel mode is only supported in the secure pipeline.  So
  // we create a dummy drm system to force the video playing in secure pipeline
  // to enable tunnel mode.
  std::unique_ptr<DrmSystem> drm_system_to_enforce_tunnel_mode_;

  const bool is_video_frame_tracker_enabled_;
  std::unique_ptr<VideoFrameTracker> video_frame_tracker_;

  // Preroll in tunnel mode is handled in this class instead of in the renderer.
  std::atomic_bool tunnel_mode_prerolling_{true};
  std::atomic_bool tunnel_mode_first_frame_rendered_{false};
  std::atomic_int tunnel_mode_prerolled_frames_{0};

  // Since GetCurrentDecodeTarget() needs to be called from an arbitrary thread
  // to obtain the current decode target (which ultimately ends up being a
  // copy of |decode_target_|), we need to safe-guard access to |decode_target_|
  // and we do so through this mutex.
  std::mutex decode_target_mutex_;

  // If decode-to-texture is enabled, then we store the decode target texture
  // inside of this |decode_target_| member.
  DecodeTarget* decode_target_ = nullptr;

  // The size infos of the frames in use, i.e. the frames being displayed, and
  // the frames recently decoded frames and pending display.
  // They are the same at most of the time, but they can be different when there
  // is a format change. For example, when the newly decoded frames are at
  // 1080p, and the frames being played are still at 480p.
  std::vector<FrameSize> frame_sizes_;

  double playback_rate_ = 1.0;

  // The last enqueued |SbMediaColorMetadata|.
  std::optional<SbMediaColorMetadata> color_metadata_;

  // media_codec_factory_ cannot be null. Shared with the codec creations in
  // flight on the helper thread, which may outlive this object.
  const std::shared_ptr<MediaCodec::Factory> media_codec_factory_;

  // Forwards to the VideoSurfaceHolder base. Null if replaced in tests.
  class VideoSurfaceHolderAdapter;
  const std::unique_ptr<VideoSurface> video_surface_holder_adapter_;
  // Not null. Points to |video_surface_holder_adapter_|, unless replaced in
  // tests.
  VideoSurface* const video_surface_;

  std::unique_ptr<MediaCodecDecoder> media_decoder_;

  std::atomic<int32_t> number_of_frames_being_decoded_{0};
  scoped_refptr<Sink> sink_;

  bool is_flushed_ = false;

  int input_buffer_written_ = 0;
  bool first_texture_received_ = false;
  bool end_of_stream_written_ = false;
  volatile int64_t first_buffer_timestamp_;  // microseconds
  std::atomic_bool has_new_texture_available_{false};
  // Set when the first frame is drawn, or when the surface is hidden on
  // teardown, so that the surface is shown at most once per decoder.
  std::atomic_bool has_drawn_first_frame_{false};

  // Accessed only on the decoder thread. |owns_video_surface_| tracks active
  // surface ownership, while |needs_surface_reset_or_cleanup_| remains true
  // across codec resets/teardowns unless the surface itself is destroyed.
  bool owns_video_surface_ = false;
  bool needs_surface_reset_or_cleanup_ = false;
  // Only used on the decoder thread.
  bool has_hidden_video_surface_on_teardown_ = false;
  // True once this decoder has had a MediaCodec, which may have rendered to
  // the output surface. Only used on the decoder thread.
  bool has_created_codec_ = false;
  // The acquired global video surface, kept only while a codec creation retry
  // is pending so that the retry can reuse it. Reset once a codec is created
  // and in TeardownCodec().
  jni_zero::ScopedJavaGlobalRef<jobject> j_acquired_video_surface_;
  std::mutex surface_destroy_mutex_;
  std::condition_variable surface_condition_variable_;
  bool surface_destroyed_ = false;  // Guarded by |surface_destroy_mutex_|.

  std::vector<scoped_refptr<InputBuffer>> pending_input_buffers_;
  // Stream info that the codec is created for: that of the constructor, then
  // of the first input after each codec teardown/reset.
  VideoStreamInfo stream_info_;
  int video_fps_ = 0;

  // The variables below are used to calculate platform max supported MediaCodec
  // output buffers.
  int decoded_output_frames_ = 0;
  int buffered_output_frames_ = 0;
  int max_buffered_output_frames_ = 0;
  bool first_output_format_changed_ = false;
  std::optional<VideoOutputFormat> output_format_;
  const size_t initial_number_of_preroll_frames_;
  size_t number_of_preroll_frames_;

  // Codec creation retries, from kMediaVideoCodecCreationRetryCount. 0 when
  // retries are disabled.
  const int max_codec_creation_retries_;
  // From kMediaVideoCodecCreationRetryDelayMs. Attempt n waits
  // n * |codec_creation_retry_base_delay_us_|.
  const int64_t codec_creation_retry_base_delay_us_;
  // Retries scheduled in the current codec initialization episode; reset on
  // successful codec creation, cancellation, teardown, and Reset().
  int codec_creation_retry_attempts_ = 0;
  // The scheduled codec creation retry job, if any.
  JobQueue::JobToken codec_creation_retry_job_ =
      JobQueue::JobToken::kUnscheduled;
  // The codec creation in flight on the helper thread, or waiting to be taken
  // over by OnAsyncCodecCreationDone(), if any. Only used on the decoder
  // thread. Never set together with |codec_creation_retry_job_|.
  std::shared_ptr<AsyncCodecCreation> async_codec_creation_;
  // The failure of a codec creation that finished before Initialize() set
  // |error_cb_|, reported by Initialize().
  std::optional<std::string> error_before_initialize_;

  static NonNullResult<std::unique_ptr<MediaCodecVideoDecoder>> CreateInternal(
      std::shared_ptr<MediaCodec::Factory> media_codec_factory,
      VideoSurface* video_surface,
      JobQueue* job_queue,
      const StreamConfig& stream_config,
      const TunnelModeConfig& tunnel_mode_config,
      const PipelineConfig& pipeline_config,
      const PlatformOptions& platform_options);

  const std::unique_ptr<VideoSurfaceTextureBridge> surface_texture_bridge_;
};

}  // namespace starboard

#endif  // STARBOARD_ANDROID_SHARED_MEDIA_CODEC_VIDEO_DECODER_H_
