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

#include "starboard/android/shared/media_codec_video_decoder.h"

#include <jni.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <functional>
#include <limits>
#include <list>
#include <utility>

#include "build/build_config.h"
#include "build/buildflag.h"
#include "starboard/android/shared/media_capabilities_cache.h"
#include "starboard/android/shared/media_codec_video_decoder_helpers.h"
#include "starboard/android/shared/media_common.h"
#include "starboard/android/shared/video_render_algorithm_android.h"
#include "starboard/android/shared/video_surface_texture_bridge.h"
#include "starboard/common/check_op.h"
#include "starboard/common/log.h"
#include "starboard/common/media.h"
#include "starboard/common/no_destructor.h"
#include "starboard/common/player.h"
#include "starboard/common/size.h"
#include "starboard/common/string.h"
#include "starboard/common/time.h"
#include "starboard/configuration.h"
#include "starboard/decode_target.h"
#include "starboard/drm.h"
#include "starboard/shared/starboard/experimental_features.h"
#include "starboard/shared/starboard/features.h"
#include "starboard/shared/starboard/media/media_tracing.h"
#include "starboard/shared/starboard/media/mime_type.h"
#include "starboard/shared/starboard/player/filter/video_frame_internal.h"
#include "starboard/shared/starboard/player/job_thread.h"
#include "third_party/jni_zero/jni_zero.h"

namespace starboard {
namespace {

using jni_zero::AttachCurrentThread;
using jni_zero::JavaRef;
using std::placeholders::_1;
using std::placeholders::_2;

class VideoFrameImpl final : public VideoFrame {
 public:
  // Called with |rendered| set to true right before the frame is released to
  // the surface for rendering, or with false when it's released without
  // rendering.
  typedef std::function<void(bool rendered)> VideoFrameReleaseCallback;

  VideoFrameImpl(const DequeueOutputResult& dequeue_output_result,
                 MediaCodec* media_codec_bridge,
                 const VideoFrameReleaseCallback& release_callback)
      : VideoFrame(dequeue_output_result.flags &
                           MediaCodec::kBufferFlagEndOfStream
                       ? kMediaTimeEndOfStream
                       : dequeue_output_result.presentation_time_microseconds),
        dequeue_output_result_(dequeue_output_result),
        media_codec_bridge_(media_codec_bridge),
        released_(false),
        release_callback_(release_callback) {
    SB_DCHECK(media_codec_bridge_);
    SB_DCHECK(release_callback_);
  }

  ~VideoFrameImpl() {
    if (!released_) {
      media_codec_bridge_->ReleaseOutputBuffer(dequeue_output_result_.index,
                                               false);
      if (!is_end_of_stream()) {
        release_callback_(/*rendered=*/false);
      }
    }
  }

  void Draw(int64_t release_time_in_nanoseconds) {
    SB_DCHECK(!released_);
    SB_DCHECK(!is_end_of_stream());
    released_ = true;
    // Called before the buffer is queued to the surface, so that a change
    // attached to the next frame of the surface by the callback is displayed
    // together with this frame.
    release_callback_(/*rendered=*/true);
    media_codec_bridge_->ReleaseOutputBufferAtTimestamp(
        dequeue_output_result_.index, release_time_in_nanoseconds);
  }

 private:
  DequeueOutputResult dequeue_output_result_;
  MediaCodec* media_codec_bridge_;
  volatile bool released_;
  const VideoFrameReleaseCallback release_callback_;
};

const int64_t kInitialPrerollTimeout = 250'000;                  // 250ms
const int64_t kNeedMoreInputCheckIntervalInTunnelMode = 50'000;  // 50ms

const int kInitialPrerollFrameCount = 8;
const int kNonInitialPrerollFrameCount = 1;
// According to b/487397946#comment3, after the first non-DECODE_ONLY frame is
// rendered, the rest of the playback should play without frame drops. So,
// tunnel mode prerolling only needs 1 frame.
const int kTunnelModePrerollFrameCount = 1;
// The maximum number of pending inputs allowed in the decoder queue.
// This value should be large enough to provide a buffer safety cushion that
// helps survive V8 JavaScript main-thread congestion without video starvation,
// while not so large that it holds excessive buffers in memory. 512 was
// determined through experimentation (see b/539672039#comment13).
constexpr int kMaxPendingInputsSize = 512;

// VideoFrameTracker tracks frames in the entire media pipeline (decoder queue,
// codec, and renderer). We set its capacity to accommodate the maximum input
// queue size (`kMaxPendingInputsSize`) plus a margin of 100 frames for frames
// in the codec and renderer.
constexpr int kVideoFrameTrackerCapacity = kMaxPendingInputsSize + 100;

const int kFpsGuesstimateRequiredInputBufferCount = 3;

void StubDrmSessionUpdateRequestFunc(SbDrmSystem drm_system,
                                     void* context,
                                     int ticket,
                                     SbDrmStatus status,
                                     SbDrmSessionRequestType type,
                                     const char* error_message,
                                     const void* session_id,
                                     int session_id_size,
                                     const void* content,
                                     int content_size,
                                     const char* url) {}

void StubDrmSessionUpdatedFunc(SbDrmSystem drm_system,
                               void* context,
                               int ticket,
                               SbDrmStatus status,
                               const char* error_message,
                               const void* session_id,
                               int session_id_size) {}

void StubDrmSessionKeyStatusesChangedFunc(SbDrmSystem drm_system,
                                          void* context,
                                          const void* session_id,
                                          int session_id_size,
                                          int number_of_keys,
                                          const SbDrmKeyId* key_ids,
                                          const SbDrmKeyStatus* key_statuses) {}

const DrmSystem::Callbacks kStubDrmSystemCallbacks = {
    StubDrmSessionUpdateRequestFunc, StubDrmSessionUpdatedFunc,
    StubDrmSessionKeyStatusesChangedFunc};

bool IsFrameSizeExceedingCapabilities(const Size& frame_size,
                                      const Size& max_video_size) {
  return frame_size.width > max_video_size.width ||
         frame_size.height > max_video_size.height;
}

// Guesstimates the video fps from the timestamps of the first (up to three)
// |input_buffers|.
int GuesstimateVideoFps(
    const std::vector<scoped_refptr<InputBuffer>>& input_buffers) {
  SB_DCHECK_GT(input_buffers.size(), 0u);

  if (input_buffers.size() == 1) {
    return 30;
  }
  int64_t first_timestamp = input_buffers[0]->timestamp();
  int64_t second_timestamp = input_buffers[1]->timestamp();
  if (input_buffers.size() > 2) {
    second_timestamp =
        std::min(second_timestamp, input_buffers[2]->timestamp());
  }
  int64_t frame_duration = second_timestamp - first_timestamp;
  if (frame_duration <= 0) {
    return 30;
  }
  // To avoid problems caused by deviation of fps calculation, we use the
  // nearest multiple of 5 to check codec capability. So, the fps like 61, 62
  // will be capped to 60, and 24 will be increased to 25.
  const double kFpsMinDifference = 5;
  return std::round(1'000'000LL / frame_duration / kFpsMinDifference) *
         kFpsMinDifference;
}

bool ShouldApplyTransactionToFrameOnSurfaceCleanup() {
#if !BUILDFLAG(IS_STARBOARD)
  // ExoPlayer renders to the same video surface, but doesn't show it again
  // after a decoder hid it on teardown.
  return android_get_device_api_level() >= 34 &&
         features::FeatureList::IsEnabled(
             features::kApplyTransactionToFrameOnSurfaceCleanup) &&
         !features::FeatureList::IsEnabled(features::kEnableExoPlayer);
#else
  return false;
#endif
}

// How long the decoder thread waits for the helper thread to release the
// codecs whose creation was cancelled, before it uses the output surface in a
// way that requires them to be disconnected from it.
constexpr int64_t kOrphanedCodecReleaseTimeoutUs = 5'000'000;  // 5s
// Same as above when the surface is being destroyed. The thread destroying it
// waits no longer than this for the decoder, see OnSurfaceDestroyed().
constexpr int64_t kOrphanedCodecReleaseOnSurfaceDestroyedTimeoutUs = 1'000'000;

// Runs the slow part of the video codec creations of all decoders, see
// |kMediaAsyncVideoCodecCreation|, and releases the codecs whose creation was
// cancelled ("orphaned" codecs), on one helper thread. As its jobs run one
// after the other, a codec is only created once the codecs orphaned before
// have been released, i.e. disconnected from the output surface that the new
// codec may be configured with.
//
// The instance and its thread, which is started on first use, are never
// destroyed. All functions can be called on any thread.
class AsyncCodecCreationRunner {
 public:
  AsyncCodecCreationRunner() = default;

  static AsyncCodecCreationRunner* GetInstance() {
    static NoDestructor<AsyncCodecCreationRunner> instance;
    return instance.get();
  }

  void Schedule(JobQueue::Job job) {
    std::lock_guard lock(mutex_);
    if (!job_thread_) {
      job_thread_ =
          JobThread::Create("vid_codec_creat",
                            ThreadOptions().SetPriority(ThreadPriority::kHigh));
    }
    job_thread_->Schedule(std::move(job));
  }

  // An orphaned codec is one that is, or is about to be, created and
  // configured with an output surface, but is no longer wanted, until this
  // thread has released it.
  void AddOrphanedCodec() {
    std::lock_guard lock(mutex_);
    ++orphaned_codecs_;
  }

  void RemoveOrphanedCodec() {
    {
      std::lock_guard lock(mutex_);
      SB_CHECK_GT(orphaned_codecs_, 0);
      --orphaned_codecs_;
    }
    orphaned_codecs_condition_.notify_all();
  }

  bool HasOrphanedCodecs() {
    std::lock_guard lock(mutex_);
    return orphaned_codecs_ > 0;
  }

  // Blocks until all jobs queued before this call have finished running on the
  // helper thread.
  void FlushForTesting() {
    JobThread* job_thread = nullptr;
    {
      std::lock_guard lock(mutex_);
      job_thread = job_thread_.get();
    }
    if (job_thread) {
      job_thread->ScheduleAndWait([] {});
    }
  }

  // Waits until all orphaned codecs have been released. Returns false if
  // |timeout_us| has elapsed first.
  bool WaitForOrphanedCodecs(int64_t timeout_us) {
    std::unique_lock lock(mutex_);
    if (orphaned_codecs_ == 0) {
      return true;
    }
    const int64_t start_us = CurrentMonotonicTime();
    const bool released = orphaned_codecs_condition_.wait_for(
        lock, std::chrono::microseconds(timeout_us),
        [this] { return orphaned_codecs_ == 0; });
    SB_LOG(INFO) << "Waited " << (CurrentMonotonicTime() - start_us) / 1'000
                 << "ms for orphaned video codecs to be released: released="
                 << ToString(released);
    return released;
  }

 private:
  std::mutex mutex_;
  std::condition_variable orphaned_codecs_condition_;
  std::unique_ptr<JobThread> job_thread_;  // Guarded by |mutex_|.
  int orphaned_codecs_ = 0;                // Guarded by |mutex_|.
};

}  // namespace

// The state is guarded by |mutex_|. The decoder thread creates the object,
// may Cancel() it, and takes its result in
// MediaCodecVideoDecoder::OnAsyncCodecCreationDone(). The helper thread calls
// Run(), and only uses |decoder_| with |mutex_| held and before Cancel().
class MediaCodecVideoDecoder::AsyncCodecCreation {
 public:
  using PreparedCodecResult =
      NonNullResult<std::unique_ptr<MediaCodec::PreparedVideoCodec>>;

  AsyncCodecCreation(MediaCodecVideoDecoder* decoder,
                     std::shared_ptr<MediaCodec::Factory> media_codec_factory,
                     const VideoStreamInfo& video_stream_info,
                     int fps,
                     const std::optional<Size>& max_frame_size,
                     const JavaRef<jobject>& j_output_surface,
                     const std::optional<SbMediaColorMetadata>& color_metadata,
                     const MediaCodec::VideoPlatformOptions& platform_options)
      : media_codec_factory_(std::move(media_codec_factory)),
        video_stream_info_(video_stream_info),
        fps_(fps),
        max_frame_size_(max_frame_size),
        j_output_surface_(AttachCurrentThread(), j_output_surface.obj()),
        color_metadata_(color_metadata),
        platform_options_(platform_options),
        started_at_us_(CurrentMonotonicTime()),
        decoder_(decoder) {
    SB_CHECK(media_codec_factory_);
    SB_CHECK(decoder_);
  }

  static void Start(const std::shared_ptr<AsyncCodecCreation>& creation) {
    AsyncCodecCreationRunner::GetInstance()->Schedule(
        [creation] { creation->Run(creation); });
  }

  // Called on the decoder thread. After it returns, the helper thread no
  // longer uses the decoder, and the MediaCodec of this creation is released
  // on the helper thread as soon as it exists.
  void Cancel() {
    auto* runner = AsyncCodecCreationRunner::GetInstance();
    std::optional<PreparedCodecResult> result;
    {
      std::lock_guard lock(mutex_);
      if (!decoder_) {
        return;
      }
      decoder_ = nullptr;
      if (!result_) {
        // Run() hasn't finished, and releases the codec when it has.
        runner->AddOrphanedCodec();
        return;
      }
      result = std::move(result_);
      result_.reset();
    }
    if (!result->has_value()) {
      return;
    }
    // The codec is waiting to be taken over. Release it on the helper thread,
    // as it takes long.
    runner->AddOrphanedCodec();
    runner->Schedule([codec = std::move(result->value())]() mutable {
      codec.reset();
      AsyncCodecCreationRunner::GetInstance()->RemoveOrphanedCodec();
    });
  }

  // Called on the decoder thread once the creation is done, and at most once.
  PreparedCodecResult TakeResult(int64_t* finished_at_us) {
    std::lock_guard lock(mutex_);
    SB_CHECK(decoder_);
    SB_CHECK(result_);
    *finished_at_us = finished_at_us_;
    PreparedCodecResult result = std::move(*result_);
    result_.reset();
    return result;
  }

  const VideoStreamInfo& video_stream_info() const {
    return video_stream_info_;
  }
  const JavaRef<jobject>& j_output_surface() const { return j_output_surface_; }
  int64_t started_at_us() const { return started_at_us_; }

 private:
  // Runs on the helper thread.
  void Run(const std::shared_ptr<AsyncCodecCreation>& self) {
    auto* runner = AsyncCodecCreationRunner::GetInstance();
    {
      std::lock_guard lock(mutex_);
      if (!decoder_) {
        // Cancelled before it started, there is no codec to create.
        runner->RemoveOrphanedCodec();
        return;
      }
    }
    {
      PreparedCodecResult result = media_codec_factory_->PrepareVideoMediaCodec(
          video_stream_info_.codec, video_stream_info_.frame_size, fps_,
          max_frame_size_, j_output_surface_,
          color_metadata_ ? &*color_metadata_ : nullptr, platform_options_);
      std::lock_guard lock(mutex_);
      finished_at_us_ = CurrentMonotonicTime();
      if (decoder_) {
        result_.emplace(std::move(result));
        // Scheduled with |mutex_| held, so that the decoder exists: its
        // destructor calls Cancel() first, which waits for |mutex_|. The job is
        // dropped if the decoder is destroyed, or resets, before it runs.
        MediaCodecVideoDecoder* decoder = decoder_;
        decoder_->Schedule(
            [decoder, self] { decoder->OnAsyncCodecCreationDone(self); });
        return;
      }
      // Cancelled while the codec was being created. |result| releases the
      // codec, if any, at the end of this block, after |mutex_| is unlocked.
    }
    runner->RemoveOrphanedCodec();
  }

  const std::shared_ptr<MediaCodec::Factory> media_codec_factory_;
  const VideoStreamInfo video_stream_info_;
  const int fps_;
  const std::optional<Size> max_frame_size_;
  const jni_zero::ScopedJavaGlobalRef<jobject> j_output_surface_;
  const std::optional<SbMediaColorMetadata> color_metadata_;
  const MediaCodec::VideoPlatformOptions platform_options_;
  const int64_t started_at_us_;

  std::mutex mutex_;
  // Null once cancelled. Guarded by |mutex_|.
  MediaCodecVideoDecoder* decoder_;
  // Set once Run() has finished, unless cancelled. Guarded by |mutex_|.
  std::optional<PreparedCodecResult> result_;
  int64_t finished_at_us_ = 0;  // Guarded by |mutex_|.
};

// TODO: Merge this with VideoFrameTracker, maybe?
class VideoRenderAlgorithmTunneled : public VideoRenderAlgorithm {
 public:
  explicit VideoRenderAlgorithmTunneled(VideoFrameTracker* frame_tracker)
      : frame_tracker_(frame_tracker) {
    SB_DCHECK(frame_tracker_);
  }

  void Render(MediaTimeProvider* media_time_provider,
              std::list<scoped_refptr<VideoFrame>>* frames,
              VideoRendererSink::DrawFrameCB draw_frame_cb) override {
    // Clear output frames.
    while (!frames->empty() && !frames->front()->is_end_of_stream()) {
      frames->pop_front();
    }
  }
  void Seek(int64_t seek_to_time) override {
    frame_tracker_->Seek(seek_to_time);
  }
  int GetDroppedFrames() override {
    return frame_tracker_->UpdateAndGetDroppedFrames();
  }

 private:
  VideoFrameTracker* frame_tracker_;
};

class MediaCodecVideoDecoder::Sink : public VideoRendererSink {
 public:
  typedef std::function<void(double playback_rate)> PlaybackRateChangedCB;

  Sink(PlaybackRateChangedCB playback_rate_changed_cb)
      : playback_rate_changed_cb_(playback_rate_changed_cb) {}

  bool Render() {
    SB_CHECK(render_cb_);

    rendered_ = false;
    render_cb_(std::bind(&Sink::DrawFrame, this, _1, _2));

    return rendered_;
  }

 private:
  void SetPlaybackRate(double playback_rate) override {
    SB_CHECK(playback_rate_changed_cb_);
    playback_rate_changed_cb_(playback_rate);
  }

  void SetRenderCB(RenderCB render_cb) override {
    SB_DCHECK(!render_cb_);
    SB_DCHECK(render_cb);

    render_cb_ = render_cb;
  }

  void SetBounds(int z_index, const Rect& rect) override {}

  DrawFrameStatus DrawFrame(const scoped_refptr<VideoFrame>& frame,
                            int64_t release_time_in_nanoseconds) {
    rendered_ = true;
    static_cast<VideoFrameImpl*>(frame.get())
        ->Draw(release_time_in_nanoseconds);

    return kReleased;
  }

  PlaybackRateChangedCB playback_rate_changed_cb_;
  RenderCB render_cb_;
  bool rendered_;
};

class MediaCodecVideoDecoder::VideoSurfaceHolderAdapter : public VideoSurface {
 public:
  explicit VideoSurfaceHolderAdapter(MediaCodecVideoDecoder* decoder)
      : decoder_(decoder) {
    SB_DCHECK(decoder_);
  }

  jni_zero::ScopedJavaLocalRef<jobject> Acquire() override {
    return decoder_->AcquireVideoSurface();
  }
  void Release() override { decoder_->ReleaseVideoSurface(); }
  bool IsHeldByAnotherHolder() const override {
    return decoder_->IsVideoSurfaceHeldByAnotherHolder();
  }
  void CleanUp(SbDecodeTargetGraphicsContextProvider* gpu_provider) override {
    decoder_->CleanUpVideoSurface(gpu_provider);
  }
  void Reset() override { decoder_->ResetVideoSurface(); }
  void SetVisible(bool visible) override {
    decoder_->SetVideoSurfaceVisible(visible);
  }
  void ShowWithNextFrame() override {
    decoder_->ShowVideoSurfaceWithNextFrame();
  }

 private:
  MediaCodecVideoDecoder* const decoder_;
};

NonNullResult<std::unique_ptr<MediaCodecVideoDecoder>>
MediaCodecVideoDecoder::Create(JobQueue* job_queue,
                               const StreamConfig& stream_config,
                               const TunnelModeConfig& tunnel_mode_config,
                               const PipelineConfig& pipeline_config,
                               const PlatformOptions& platform_options) {
  auto default_factory = std::make_shared<DefaultMediaCodecFactory>();
  return CreateInternal(std::move(default_factory), /*video_surface=*/nullptr,
                        job_queue, stream_config, tunnel_mode_config,
                        pipeline_config, platform_options);
}

// static
NonNullResult<std::unique_ptr<MediaCodecVideoDecoder>>
MediaCodecVideoDecoder::CreateForTesting(
    std::shared_ptr<MediaCodec::Factory> media_codec_factory,
    VideoSurface* video_surface,
    JobQueue* job_queue,
    const StreamConfig& stream_config,
    const TunnelModeConfig& tunnel_mode_config,
    const PipelineConfig& pipeline_config,
    const PlatformOptions& platform_options) {
  SB_CHECK(media_codec_factory);
  return CreateInternal(std::move(media_codec_factory), video_surface,
                        job_queue, stream_config, tunnel_mode_config,
                        pipeline_config, platform_options);
}

// static
void MediaCodecVideoDecoder::FlushAsyncCodecCreationRunnerForTesting() {
  AsyncCodecCreationRunner::GetInstance()->FlushForTesting();
}

// static
bool MediaCodecVideoDecoder::HasOrphanedCodecsForTesting() {
  return AsyncCodecCreationRunner::GetInstance()->HasOrphanedCodecs();
}

// static
NonNullResult<std::unique_ptr<MediaCodecVideoDecoder>>
MediaCodecVideoDecoder::CreateInternal(
    std::shared_ptr<MediaCodec::Factory> media_codec_factory,
    VideoSurface* video_surface,
    JobQueue* job_queue,
    const StreamConfig& stream_config,
    const TunnelModeConfig& tunnel_mode_config,
    const PipelineConfig& pipeline_config,
    const PlatformOptions& platform_options) {
  std::string error_message;
  auto video_decoder = std::make_unique<MediaCodecVideoDecoder>(
      PassKey<MediaCodecVideoDecoder>(), std::move(media_codec_factory),
      video_surface, job_queue, stream_config, tunnel_mode_config,
      pipeline_config, platform_options, &error_message);

  if (!error_message.empty()) {
    return Failure(error_message);
  }
  if (stream_config.video_stream_info.codec != kSbMediaVideoCodecAv1 &&
      !video_decoder->media_decoder_ &&
      !video_decoder->IsCodecCreationPending()) {
    return Failure(
        "Video decoder was not created, but no error message was provided.");
  }
  return video_decoder;
}
MediaCodecVideoDecoder::MediaCodecVideoDecoder(
    PassKey<MediaCodecVideoDecoder>,
    std::shared_ptr<MediaCodec::Factory> media_codec_factory,
    VideoSurface* video_surface,
    JobQueue* job_queue,
    const StreamConfig& stream_config,
    const TunnelModeConfig& tunnel_mode_config,
    const PipelineConfig& pipeline_config,
    const PlatformOptions& platform_options,
    std::string* error_message)
    : JobOwner(job_queue),
      video_codec_(stream_config.video_stream_info.codec),
      drm_system_(static_cast<DrmSystem*>(stream_config.drm_system)),
      output_mode_(stream_config.output_mode),
      decode_target_graphics_context_provider_(
          stream_config.decode_target_graphics_context_provider),
      max_video_size_(GetLowestResolution(
          ParseMaxResolution(stream_config.max_video_capabilities,
                             "max_video_capabilities",
                             stream_config.video_stream_info.frame_size),
          ParseMaxResolution(stream_config.max_video_resolution,
                             "max_video_resolution",
                             stream_config.video_stream_info.frame_size))),
      require_software_codec_(
          IsSoftwareDecoderRequired(pipeline_config.experimental_features,
                                    stream_config.max_video_capabilities)),
      tunnel_mode_audio_session_id_(tunnel_mode_config.audio_session_id),
      max_video_input_size_(pipeline_config.max_input_size),
      use_dual_threads_(pipeline_config.use_dual_threads),
      surface_view_(stream_config.surface_view
                        ? jni_zero::ScopedJavaGlobalRef<jobject>(
                              jni_zero::AttachCurrentThread(),
                              static_cast<jobject>(stream_config.surface_view))
                        : nullptr),
      enable_flush_during_seek_(pipeline_config.enable_flush_during_seek),
      reset_delay_usec_(android_get_device_api_level() < 34
                            ? platform_options.reset_delay_usec
                            : 0),
      flush_delay_usec_(android_get_device_api_level() < 34
                            ? platform_options.flush_delay_usec
                            : 0),
      skip_flush_on_decoder_teardown_(
          pipeline_config.experimental_features.GetBool(
              kMediaSkipFlushOnDecoderTeardown)),
      needs_fps_to_initialize_codec_(
          video_codec_ == kSbMediaVideoCodecAv1 &&
          MediaCapabilitiesCache::GetInstance()->IsAv18kCappedAt30()),
      skip_video_frames_over_60_fps_(
          pipeline_config.experimental_features.GetBool(
              kMediaSkipVideoFramesOver60Fps)),
      ignore_stale_rendered_frames_after_seek_(
          pipeline_config.experimental_features.GetBool(
              kMediaIgnoreStaleRenderedFramesAfterSeek)),
      enable_trivial_optimizations_(
          pipeline_config.experimental_features.GetBool(
              kMediaEnableTrivialOptimizations)),
      enable_codec_thread_improvements_(
          pipeline_config.experimental_features.GetBool(
              kMediaEnableCodecThreadImprovements)),
      enable_ndk_video_(
          pipeline_config.experimental_features.GetBool(kMediaNdkVideo)),
      enable_async_codec_creation_(
          pipeline_config.experimental_features.GetBool(
              kMediaAsyncVideoCodecCreation) &&
          output_mode_ == kSbPlayerOutputModePunchOut && !drm_system_ &&
          !tunnel_mode_audio_session_id_ && !require_software_codec_ &&
          !enable_ndk_video_),
      decoder_improvements_flags_(GetAndroidVideoDecoderImprovementsFlags(
          pipeline_config.experimental_features)),
      apply_transaction_to_frame_on_surface_cleanup_(
          output_mode_ == kSbPlayerOutputModePunchOut && !surface_view_ &&
          ShouldApplyTransactionToFrameOnSurfaceCleanup()),
      is_video_frame_tracker_enabled_(android_get_device_api_level() >= 34 ||
                                      tunnel_mode_audio_session_id_),
      media_codec_factory_(std::move(media_codec_factory)),
      video_surface_holder_adapter_(
          video_surface ? nullptr
                        : std::make_unique<VideoSurfaceHolderAdapter>(this)),
      video_surface_(video_surface ? video_surface
                                   : video_surface_holder_adapter_.get()),
      has_new_texture_available_(false),
      stream_info_(stream_config.video_stream_info),
      initial_number_of_preroll_frames_(
          pipeline_config.experimental_features
              .Get(kMediaVideoDecoderInitialPrerollCount)
              .value_or(kInitialPrerollFrameCount)),
      number_of_preroll_frames_(initial_number_of_preroll_frames_),
      max_codec_creation_retries_(
          std::max(0,
                   pipeline_config.experimental_features
                       .Get(kMediaVideoCodecCreationRetryCount)
                       .value_or(0))),
      codec_creation_retry_base_delay_us_(
          std::max(0,
                   pipeline_config.experimental_features
                       .Get(kMediaVideoCodecCreationRetryDelayMs)
                       .value_or(0)) *
          1'000LL),
      surface_texture_bridge_(
          output_mode_ == kSbPlayerOutputModeDecodeToTexture
              ? std::make_unique<VideoSurfaceTextureBridge>(this)
              : nullptr) {
  SB_CHECK(error_message);
  SB_CHECK(media_codec_factory_);
  SB_CHECK(video_surface_);

  if (tunnel_mode_config.force_secure_pipeline) {
    SB_DCHECK(tunnel_mode_audio_session_id_);
    SB_DCHECK(!drm_system_);
    // To create secure pipeline for tunnel mode, we need use
    // L1("com.widevine.alpha").

    auto tunnel_mode_drm_system = DrmSystem::Create(
        "com.widevine.alpha", /*context=*/nullptr, kStubDrmSystemCallbacks);
    if (!tunnel_mode_drm_system) {
      *error_message =
          "Failed to create DrmSystem for tunnel mode enforcement.";
      return;
    }

    drm_system_to_enforce_tunnel_mode_ = std::move(tunnel_mode_drm_system);
    drm_system_ = drm_system_to_enforce_tunnel_mode_.get();
  }

  if (is_video_frame_tracker_enabled_) {
    video_frame_tracker_ = std::make_unique<VideoFrameTracker>(
        kVideoFrameTrackerCapacity, ignore_stale_rendered_frames_after_seek_);
  }

  if (require_software_codec_) {
    SB_DCHECK_EQ(output_mode_, kSbPlayerOutputModeDecodeToTexture);
  }

  if (!enable_async_codec_creation_ &&
      pipeline_config.experimental_features.GetBool(
          kMediaAsyncVideoCodecCreation)) {
    SB_LOG(INFO) << "Media.AsyncVideoCodecCreation is set, but this decoder"
                 << " creates its MediaCodec synchronously: output mode="
                 << GetPlayerOutputModeName(output_mode_)
                 << ", encrypted=" << ToString(drm_system_ != nullptr)
                 << ", tunnel mode="
                 << ToString(tunnel_mode_audio_session_id_.has_value())
                 << ", software codec=" << ToString(require_software_codec_)
                 << ", ndk video=" << ToString(enable_ndk_video_);
  }

  if (!needs_fps_to_initialize_codec_) {
    auto result = InitializeCodec(stream_config.video_stream_info);
    if (!result) {
      *error_message =
          "Failed to initialize video decoder with error: " + result.error();
      SB_LOG(ERROR) << *error_message;
      TeardownCodec();
    }
  }

  SB_LOG(INFO) << "Created VideoDecoder for codec="
               << GetMediaVideoCodecName(video_codec_)
               << ", with output mode=" << GetPlayerOutputModeName(output_mode_)
               << ", preroll count=" << number_of_preroll_frames_
               << ", max pending input size=" << kMaxPendingInputsSize
               << ", max video capabilities=\""
               << stream_config.max_video_capabilities
               << "\", tunnel mode audio session id="
               << ToString(tunnel_mode_audio_session_id_)
               << ", is_video_frame_tracker_enabled="
               << ToString(is_video_frame_tracker_enabled_)
               << ", ignore_stale_rendered_frames_after_seek="
               << ToString(ignore_stale_rendered_frames_after_seek_)
               << ", decoder_improvements_flags=" << decoder_improvements_flags_
               << ", apply_transaction_to_frame_on_surface_cleanup="
               << ToString(apply_transaction_to_frame_on_surface_cleanup_)
               << ", codec_creation_retries=" << max_codec_creation_retries_
               << ", codec_creation_retry_base_delay_ms="
               << codec_creation_retry_base_delay_us_ / 1'000
               << ", async_codec_creation="
               << ToString(enable_async_codec_creation_);
}

MediaCodecVideoDecoder::~MediaCodecVideoDecoder() {
  MaybeHideVideoSurfaceOnTeardown();
  TeardownCodec();

  const bool guard_surface_reset_and_cleanup =
      IsAndroidVideoDecoderImprovementEnabled(
          decoder_improvements_flags_,
          android_video_decoder_improvements::
              kGuardSurfaceResetAndCleanupByOwnership);
  const bool should_reset_or_clean_up_surface =
      !guard_surface_reset_and_cleanup ||
      (needs_surface_reset_or_cleanup_ &&
       (surface_view_ || IsVideoSurfaceAvailable()));
  if (should_reset_or_clean_up_surface) {
    // The video surface must be reset after tunnel mode playbacks. This
    // prevents video distortion on some platforms. For details, see
    // http://b/182610842.
    if (tunnel_mode_audio_session_id_.has_value()) {
      video_surface_->Reset();
    } else if (output_mode_ == kSbPlayerOutputModePunchOut &&
               !apply_transaction_to_frame_on_surface_cleanup_) {
      // The clean-up draws to the surface via EGL, which can't connect to it
      // while a codec is connected. A codec whose creation was cancelled, e.g.
      // by TeardownCodec() above, stays connected until the helper thread has
      // released it. Wait for that if this decoder may have rendered to the
      // surface. Otherwise the surface is as the previous decoder left it,
      // and the clean-up is skipped rather than blocking this thread.
      auto* runner = AsyncCodecCreationRunner::GetInstance();
      const bool can_clean_up =
          !runner->HasOrphanedCodecs() ||
          (has_created_codec_ &&
           runner->WaitForOrphanedCodecs(kOrphanedCodecReleaseTimeoutUs));
      if (can_clean_up) {
        video_surface_->CleanUp(decode_target_graphics_context_provider_);
      } else {
        SB_LOG(INFO) << "Skipped the clean-up of the video surface, as a"
                     << " cancelled MediaCodec creation is in flight.";
      }
    }
  }
}

scoped_refptr<VideoRendererSink> MediaCodecVideoDecoder::GetSink() {
  if (sink_ == nullptr) {
    sink_ = make_scoped_refptr<Sink>(
        std::bind(&MediaCodecVideoDecoder::SetPlaybackRate, this, _1));
  }
  return sink_;
}

std::unique_ptr<VideoRenderAlgorithm>
MediaCodecVideoDecoder::GetRenderAlgorithm() {
  if (!tunnel_mode_audio_session_id_) {
    return std::make_unique<VideoRenderAlgorithmAndroid>(
        this, video_frame_tracker_.get());
  }
  return std::make_unique<VideoRenderAlgorithmTunneled>(
      video_frame_tracker_.get());
}

void MediaCodecVideoDecoder::Initialize(
    const DecoderStatusCB& decoder_status_cb,
    const ErrorCB& error_cb) {
  SB_CHECK(BelongsToCurrentThread());
  SB_DCHECK(decoder_status_cb);
  SB_DCHECK(!decoder_status_cb_);
  SB_DCHECK(error_cb);
  SB_DCHECK(!error_cb_);

  decoder_status_cb_ = decoder_status_cb;
  error_cb_ = error_cb;

  if (error_before_initialize_) {
    Schedule(std::bind(&MediaCodecVideoDecoder::ReportError, this,
                       kSbPlayerErrorDecode, *error_before_initialize_));
    error_before_initialize_.reset();
  }

  // There's a race condition when suspending the app. If surface view is
  // destroyed before this function is called, |media_decoder_| could be null
  // here.
  if (!media_decoder_) {
    SB_LOG(INFO) << "Trying to call Initialize() when media_decoder_ is null.";
    return;
  }
  media_decoder_->Initialize(
      std::bind(&MediaCodecVideoDecoder::ReportError, this, _1, _2));
}

size_t MediaCodecVideoDecoder::GetPrerollFrameCount() const {
  // Tunnel mode uses its own preroll logic.
  if (tunnel_mode_audio_session_id_) {
    return 0;
  }
  if (input_buffer_written_ > 0 && first_buffer_timestamp_ != 0) {
    return kNonInitialPrerollFrameCount;
  }
  return number_of_preroll_frames_;
}

int64_t MediaCodecVideoDecoder::GetPrerollTimeout() const {
  // Tunnel mode uses its own preroll logic.
  if (tunnel_mode_audio_session_id_) {
    return std::numeric_limits<int64_t>::max();
  }
  if (input_buffer_written_ > 0 && first_buffer_timestamp_ != 0) {
    return std::numeric_limits<int64_t>::max();
  }
  return kInitialPrerollTimeout;
}

void MediaCodecVideoDecoder::WriteInputBuffers(
    const InputBuffers& input_buffers) {
  SB_CHECK(BelongsToCurrentThread());
  SB_DCHECK(!input_buffers.empty());
  SB_DCHECK_EQ(input_buffers.front()->sample_type(), kSbMediaTypeVideo);
  SB_DCHECK(decoder_status_cb_);

  MEDIA_TRACE_EVENT("starboard", "VideoDecoder::WriteInputBuffers", "timestamp",
                    input_buffers.front()->timestamp(), "size",
                    input_buffers.size());

  if (max_video_size_.has_value()) {
    for (const auto& input_buffer : input_buffers) {
      if (input_buffer->video_sample_info().is_key_frame) {
        const Size& frame_size = input_buffer->video_stream_info().frame_size;
        if (IsFrameSizeExceedingCapabilities(frame_size,
                                             max_video_size_.value())) {
          SB_LOG(ERROR) << "Video frame size " << frame_size
                        << " exceeds max resolution " << max_video_size_.value()
                        << ". Raising kSbPlayerErrorCapabilityChanged.";
          // The player is replaced after this error, so release the pending
          // codec creation and its surface for the replacement.
          CancelPendingCodecCreation();
          ReportError(kSbPlayerErrorCapabilityChanged,
                      "Video frame size exceeds max resolution.");
          return;
        }
      }
    }
  }

  // A flushed codec keeps its configuration across a seek, so check the first
  // input after the flush in case the codec needs to be rebuilt.
  if (is_flushed_) {
    if (NeedsCodecTransition(input_buffers.front())) {
      SB_LOG(INFO) << "Codec configuration changed at "
                   << input_buffers.front()->timestamp()
                   << " after a reset; rebuilding the codec.";
      TeardownCodec();
      if (reset_delay_usec_ > 0) {
        usleep(reset_delay_usec_);
      }
      input_buffer_written_ = 0;
      video_fps_ = 0;
    }
    is_flushed_ = false;
  }

  if (input_buffer_written_ == 0) {
    SB_DCHECK_EQ(video_fps_, 0);
    first_buffer_timestamp_ = input_buffers.front()->timestamp();
    stream_info_ = input_buffers.front()->video_stream_info();

    // If color metadata is present and is not an identity mapping, then
    // teardown the codec so it can be reinitalized with the new metadata.
    const auto& color_metadata =
        input_buffers.front()->video_stream_info().color_metadata;
    if (!IsIdentity(color_metadata)) {
      SB_DCHECK(!color_metadata_) << "Unexpected residual color metadata.";
      SB_LOG(INFO) << "Reinitializing codec with HDR color metadata.";
      // While a codec creation retry is pending there is no codec to rebuild;
      // keep the prepared surface for the retry, which picks up
      // |color_metadata_|. A codec creation in flight on the helper thread is
      // torn down like a codec: it is configured without the metadata.
      if (!codec_creation_retry_job_) {
        TeardownCodec();
      }
      color_metadata_ = color_metadata;
    }

    // Re-initialize the codec now if it was torn down either in |Reset| or
    // because we need to change the color metadata. Skip this when a codec
    // creation is already pending; it will create the codec.
    if (!needs_fps_to_initialize_codec_ && media_decoder_ == nullptr &&
        !IsCodecCreationPending()) {
      auto result = InitializeCodec(input_buffers.front()->video_stream_info());
      if (!result) {
        std::string error_message =
            "Failed to reinitialize codec with error: " + result.error();
        SB_LOG(ERROR) << error_message;
        TeardownCodec();
        ReportError(kSbPlayerErrorDecode, error_message);
        return;
      }
    }
  }

  input_buffer_written_ += input_buffers.size();

  // A codec creation may already have been pending (e.g. from the
  // constructor) or just started by InitializeCodec() above. Buffer the inputs
  // until it succeeds.
  if (IsCodecCreationPending()) {
    pending_input_buffers_.insert(pending_input_buffers_.end(),
                                  input_buffers.begin(), input_buffers.end());
    NotifyNeedMoreInputForPendingCreation();
    return;
  }

  if (needs_fps_to_initialize_codec_ && video_fps_ == 0) {
    SB_DCHECK(!media_decoder_);

    pending_input_buffers_.insert(pending_input_buffers_.end(),
                                  input_buffers.begin(), input_buffers.end());
    if (pending_input_buffers_.size() <
        kFpsGuesstimateRequiredInputBufferCount) {
      decoder_status_cb_(kNeedMoreInput, NULL);
      return;
    }
    auto result =
        InitializeCodec(pending_input_buffers_.front()->video_stream_info());
    if (!result) {
      std::string error_message =
          "Failed to reinitialize codec with error: " + result.error();
      SB_LOG(ERROR) << error_message;
      TeardownCodec();
      ReportError(kSbPlayerErrorDecode, error_message);
      return;
    }
    if (*result == CodecInitStatus::kPending) {
      // Keep requesting inputs while the codec creation is pending, as is
      // done above for later inputs.
      NotifyNeedMoreInputForPendingCreation();
    }
    return;
  }

  WriteInputBuffersInternal(input_buffers);
}

void MediaCodecVideoDecoder::WriteEndOfStream() {
  SB_CHECK(BelongsToCurrentThread());
  SB_DCHECK(decoder_status_cb_);

  if (end_of_stream_written_) {
    SB_LOG(WARNING) << "WriteEndOfStream() is called more than once.";
    return;
  }
  end_of_stream_written_ = true;

  if (input_buffer_written_ == 0) {
    // In this case, |media_decoder_|'s decoder thread is not initialized,
    // return EOS frame directly. A codec is no longer needed for this stream,
    // so drop any pending creation.
    CancelPendingCodecCreation();
    first_buffer_timestamp_ = 0;
    decoder_status_cb_(kBufferFull, VideoFrame::CreateEOSFrame());
    // With no input written, the MediaCodec produces no output, so the output
    // loop that normally drives Tick()/sink_->Render() never runs.
    // VideoRendererImpl only fires its ended callback from within Render(), so
    // tick the sink once here, otherwise the player never reaches
    // kSbPlayerStateEndOfStream for a stream that receives EOS before any
    // input.
    if (sink_) {
      sink_->Render();
    }
    return;
  }

  if (IsCodecCreationPending()) {
    // RetryCodecCreation() or OnAsyncCodecCreationDone() forwards the end of
    // stream once it creates the codec.
    return;
  }

  if (needs_fps_to_initialize_codec_ && video_fps_ == 0) {
    SB_DCHECK(!media_decoder_);
    SB_DCHECK_EQ(pending_input_buffers_.size(),
                 static_cast<size_t>(input_buffer_written_));

    auto result =
        InitializeCodec(pending_input_buffers_.front()->video_stream_info());
    if (!result) {
      std::string error_message =
          "Failed to reinitialize codec with error: " + result.error();
      SB_LOG(ERROR) << error_message;
      TeardownCodec();
      ReportError(kSbPlayerErrorDecode, error_message);
      return;
    }
    if (*result == CodecInitStatus::kPending) {
      // RetryCodecCreation() or OnAsyncCodecCreationDone() forwards the end of
      // stream once it creates the codec.
      return;
    }
  }

  // There's a race condition when suspending the app. If surface view is
  // destroyed before video decoder stopped, |media_decoder_| could be null
  // here. And error_cb_() could be handled asynchronously. It's possible
  // that WriteEndOfStream() is called immediately after the first
  // WriteInputBuffer() fails, in such case |media_decoder_| will be null.
  if (!media_decoder_) {
    SB_LOG(INFO)
        << "Trying to write end of stream when media_decoder_ is null.";
    return;
  }

  media_decoder_->WriteEndOfStream();
}

void MediaCodecVideoDecoder::Reset() {
  ResetInternal(/*skip_flush=*/false);
}

void MediaCodecVideoDecoder::ResetForTeardown() {
  MaybeHideVideoSurfaceOnTeardown();
  ResetInternal(skip_flush_on_decoder_teardown_);
}

// When in decode-to-texture mode, this returns the current decoded video frame.
SbDecodeTarget MediaCodecVideoDecoder::GetCurrentDecodeTarget() {
  SB_DCHECK_EQ(output_mode_, kSbPlayerOutputModeDecodeToTexture);
  // We must take a lock here since this function can be called from a separate
  // thread.
  std::lock_guard lock(decode_target_mutex_);
  if (decode_target_ != nullptr) {
    bool has_new_texture = has_new_texture_available_.exchange(false);
    if (has_new_texture) {
      VideoSurfaceTextureBridge::UpdateTexImage(
          AttachCurrentThread(), decode_target_->surface_texture());
      UpdateDecodeTargetSizeAndContentRegion_Locked();

      if (!first_texture_received_) {
        first_texture_received_ = true;
      }
    }

    if (first_texture_received_) {
      decode_target_->AddRef();
      return decode_target_;
    }
  }
  return kSbDecodeTargetInvalid;
}

void MediaCodecVideoDecoder::UpdateDecodeTargetSizeAndContentRegion_Locked() {
  SB_DCHECK(!frame_sizes_.empty());

  JNIEnv* env = AttachCurrentThread();

  while (!frame_sizes_.empty()) {
    const auto& frame_size = frame_sizes_.front();
    if (frame_size.has_crop_values) {
      auto matrix4x4 = VideoSurfaceTextureBridge::GetTransformMatrix(
          env, decode_target_->surface_texture());
      auto [content_region, coded_size] =
          GetDecodeTargetGeometryFromMatrix(matrix4x4, frame_size.display_size);

      decode_target_->set_dimension(coded_size);
      decode_target_->set_content_region(content_region);

      // Now we have two crop rectangles, one from the MediaFormat, one from the
      // transform of the surface texture.  Their sizes should match.
      // Note that we cannot compare individual corners directly, as the values
      // retrieving from the surface texture can be flipped.
      int content_region_width =
          std::abs(content_region.left - content_region.right);
      int content_region_height =
          std::abs(content_region.bottom - content_region.top);
      // Using 2 as epsilon, as the texture may get clipped by one pixel from
      // each side.
      const auto display_size = frame_size.display_size;
      bool are_crop_values_matching =
          std::abs(content_region_width - display_size.width) <= 2 &&
          std::abs(content_region_height - display_size.height) <= 2;
      if (are_crop_values_matching) {
        return;
      }

#if !BUILDFLAG(COBALT_IS_RELEASE_BUILD)
      // If we failed to find any matching clip regions, the crop values
      // returned from the platform may be inconsistent.
      // Crash in non-gold mode, and fallback to the old logic in gold mode to
      // avoid terminating the app in production.
      SB_LOG_IF(WARNING, frame_sizes_.size() <= 1)
          << frame_size << " - (" << content_region.left << ", "
          << content_region.top << ", " << content_region.right << ", "
          << content_region.bottom << ")";
#endif  // !BUILDFLAG(COBALT_IS_RELEASE_BUILD)
    } else {
      SB_LOG(WARNING) << "Crop values not set.";
    }

    if (frame_sizes_.size() == 1) {
      SB_LOG(WARNING) << "Setting content region frame width/height failed,"
                      << " fallback to the legacy logic.";
      break;
    }

    frame_sizes_.erase(frame_sizes_.begin());
  }

  SB_DCHECK(!frame_sizes_.empty());
  if (frame_sizes_.empty()) {
    // This should never happen.  Appending a default value so it aligns to the
    // legacy behavior, where a single value (instead of an std::vector<>) is
    // used.
    frame_sizes_.resize(1);
  }

  // The legacy logic works when the crop rectangle has the same aspect ratio as
  // the video texture, which is true for most of the playbacks.
  // Leaving the legacy logic in place in case the new logic above doesn't work
  // on some devices, so at least the majority of playbacks still work.
  auto matrix4x4 = VideoSurfaceTextureBridge::GetTransformMatrix(
      env, decode_target_->surface_texture());
  auto [content_region, coded_size] = GetDecodeTargetGeometryFromMatrix(
      matrix4x4, frame_sizes_.back().display_size);
  decode_target_->set_dimension(coded_size);
  decode_target_->set_content_region(content_region);
}

void MediaCodecVideoDecoder::SetPlaybackRate(double playback_rate) {
  if (playback_rate_ == playback_rate) {
    return;
  }

  playback_rate_ = playback_rate;
  if (media_decoder_) {
    media_decoder_->SetPlaybackRate(playback_rate);
  }
}

void MediaCodecVideoDecoder::OnFrameAvailable() {
  has_new_texture_available_.store(true);
}

Result<MediaCodecVideoDecoder::CodecInitStatus>
MediaCodecVideoDecoder::InitializeCodec(
    const VideoStreamInfo& video_stream_info) {
  SB_CHECK(BelongsToCurrentThread());
  SB_CHECK(!IsCodecCreationPending());

  if (needs_fps_to_initialize_codec_) {
    video_fps_ = GuesstimateVideoFps(pending_input_buffers_);
    SB_DCHECK_GT(video_fps_, 0);
  }

  auto j_output_surface = PrepareOutputSurface();
  if (!j_output_surface) {
    // A missing surface or decode target isn't retried.
    // TODO(b/545652710): Retry when the surface is missing too.
    return Unexpected(std::move(j_output_surface).error());
  }
  if (enable_async_codec_creation_) {
    StartAsyncCodecCreation(video_stream_info, *j_output_surface);
    return CodecInitStatus::kPending;
  }
  if (output_mode_ == kSbPlayerOutputModePunchOut) {
    // A codec whose creation was cancelled, by this or by another decoder,
    // may still be connected to the surface, which makes configuring another
    // codec with it fail. Only happens with |kMediaAsyncVideoCodecCreation|.
    AsyncCodecCreationRunner::GetInstance()->WaitForOrphanedCodecs(
        kOrphanedCodecReleaseTimeoutUs);
  }
  return OnMediaDecoderCreated(
      CreateMediaDecoder(video_stream_info, *j_output_surface,
                         /*prepared_codec=*/nullptr),
      *j_output_surface);
}

Result<MediaCodecVideoDecoder::CodecInitStatus>
MediaCodecVideoDecoder::OnMediaDecoderCreated(
    Result<void> result,
    const jni_zero::JavaRef<jobject>& j_output_surface) {
  if (result) {
    codec_creation_retry_attempts_ = 0;
    // The codec now holds the surface; drop the reference kept for a retry.
    j_acquired_video_surface_.Reset();
    return CodecInitStatus::kCreated;
  }
  if (codec_creation_retry_attempts_ >= max_codec_creation_retries_) {
    return Unexpected(std::move(result).error());
  }

  // Retry the MediaCodec creation later. Keep the prepared surface for the
  // retry: this decoder stays the holder of the global video surface, so
  // another player can't take it in the meantime and OnSurfaceDestroyed()
  // still cancels the retry on suspend.
  if (output_mode_ == kSbPlayerOutputModePunchOut && !surface_view_ &&
      !j_acquired_video_surface_) {
    j_acquired_video_surface_.Reset(j_output_surface);
  }
  ++codec_creation_retry_attempts_;
  const int64_t delay_us =
      codec_creation_retry_attempts_ * codec_creation_retry_base_delay_us_;
  SB_LOG(WARNING) << "MediaCodec creation failed (" << result.error()
                  << "), retrying in " << delay_us / 1'000 << "ms, "
                  << (max_codec_creation_retries_ -
                      codec_creation_retry_attempts_)
                  << " retries left.";
  codec_creation_retry_job_ =
      Schedule([this] { RetryCodecCreation(); }, delay_us);
  if (!codec_creation_retry_job_) {
    // Schedule() returns kUnscheduled if the job queue has stopped; propagate
    // the creation failure instead of leaving no codec and no retry.
    return Unexpected(std::move(result).error());
  }
  return CodecInitStatus::kPending;
}

Result<jni_zero::ScopedJavaLocalRef<jobject>>
MediaCodecVideoDecoder::PrepareOutputSurface() {
  // Setup the output surface object.  If we are in punch-out mode, target
  // the passed in Android video surface.  If we are in decode-to-texture
  // mode, create a surface from a new texture target and use that as the
  // output surface. On a codec creation retry, reuse the surface prepared by
  // the failed attempt.
  JNIEnv* env = AttachCurrentThread();
  jni_zero::ScopedJavaLocalRef<jobject> j_output_surface;
  switch (output_mode_) {
    case kSbPlayerOutputModePunchOut: {
      if (surface_view_) {
        j_output_surface = surface_view_.AsLocalRef(env);
      } else if (j_acquired_video_surface_) {
        j_output_surface = j_acquired_video_surface_.AsLocalRef(env);
      } else {
        j_output_surface = video_surface_->Acquire();
        if (j_output_surface) {
          // The acquired surface is alive, even if a previous one was
          // destroyed. Note that |surface_destroy_mutex_| must not be held
          // while acquiring the video surface mutex, see
          // JNI_VideoSurfaceView_OnVideoSurfaceChanged().
          std::lock_guard lock(surface_destroy_mutex_);
          surface_destroyed_ = false;
        }
      }
      if (j_output_surface) {
        owns_video_surface_ = true;
        needs_surface_reset_or_cleanup_ = true;
      }
    } break;
    case kSbPlayerOutputModeDecodeToTexture: {
      // A decode target kept from a failed attempt only exists with codec
      // creation retries enabled.
      if (max_codec_creation_retries_ > 0) {
        std::lock_guard lock(decode_target_mutex_);
        if (decode_target_) {
          j_output_surface = jni_zero::ScopedJavaLocalRef<jobject>(
              env, decode_target_->surface());
          break;
        }
      }
      // A width and height of (0, 0) is provided here because Android doesn't
      // actually allocate any memory into the texture at this time.  That is
      // done behind the scenes, the acquired texture is not actually backed
      // by texture data until UpdateTexImage() is called on it.
      if (!decode_target_graphics_context_provider_) {
        return Failure("Invalid decode target graphics context provider.");
      }
      scoped_refptr<DecodeTarget> decode_target =
          DecodeTarget::Create(decode_target_graphics_context_provider_);
      if (!SbDecodeTargetIsValid(decode_target.get())) {
        // Either the provider is unusable or the GLES context runner could
        // not run the creation closure (b/565889635). Fail the codec
        // initialization; the player reports a decode error and the web app
        // can retry.
        return Failure("Could not acquire a decode target from provider.");
      }
      j_output_surface =
          jni_zero::ScopedJavaLocalRef<jobject>(env, decode_target->surface());

      surface_texture_bridge_->SetOnFrameAvailableListener(
          env, decode_target->surface_texture());

      std::lock_guard lock(decode_target_mutex_);
      SB_CHECK(!decode_target_);
      // Transfer the reference into the raw `decode_target_` pointer. Starboard
      // keeps this initial ownership so that handing out references to
      // Chromium (GetCurrentDecodeTarget()) cannot delete the texture
      // prematurely during TeardownCodec().
      decode_target.swap(&decode_target_);
    } break;
    case kSbPlayerOutputModeInvalid: {
      SB_NOTREACHED();
    } break;
  }
  if (!j_output_surface) {
    return Failure("Video surface does not exist.");
  }
  return j_output_surface;
}

void MediaCodecVideoDecoder::UpdateMaxVideoSize(
    const VideoStreamInfo& video_stream_info) {
  // If initial stream resolution exceeds max_video_capabilities, update
  // max_video_size_ to requested stream resolution so MediaCodec is initialized
  // with adequate buffer allocation instead of returning an error.
  if (max_video_size_.has_value() &&
      IsFrameSizeExceedingCapabilities(video_stream_info.frame_size,
                                       max_video_size_.value())) {
    SB_LOG(WARNING) << "Video stream frame size "
                    << video_stream_info.frame_size
                    << " exceeds max_video_size " << max_video_size_.value()
                    << ". Updating max_video_size to requested stream size.";
    max_video_size_ = video_stream_info.frame_size;
  }
}

Result<void> MediaCodecVideoDecoder::CreateMediaDecoder(
    const VideoStreamInfo& video_stream_info,
    const jni_zero::JavaRef<jobject>& j_output_surface,
    std::unique_ptr<MediaCodec::PreparedVideoCodec> prepared_codec) {
  if (needs_fps_to_initialize_codec_) {
    SB_DCHECK_GT(video_fps_, 0);
  } else {
    SB_DCHECK_EQ(video_fps_, 0);
  }

  UpdateMaxVideoSize(video_stream_info);

  // TODO(b/281431214): Evaluate if we should also parse the fps from
  //                    `max_video_capabilities_` and pass to MediaCodecDecoder
  //                    ctor.
  auto result = MediaCodecDecoder::CreateForVideo(
      *media_codec_factory_, job_queue(), /*host=*/this,
      video_stream_info.codec, video_stream_info.frame_size, max_video_size_,
      video_fps_, j_output_surface, drm_system_,
      color_metadata_ ? &*color_metadata_ : nullptr, require_software_codec_,
      video_stream_info.color_metadata.bits_per_channel > 8,
      std::bind(&MediaCodecVideoDecoder::OnFrameRendered, this, _1),
      std::bind(&MediaCodecVideoDecoder::OnFirstTunnelFrameReady, this),
      tunnel_mode_audio_session_id_, is_video_frame_tracker_enabled_,
      max_video_input_size_, flush_delay_usec_, use_dual_threads_,
      MediaCodecDecoder::VideoExperimentalOptions{
          /*skip_video_frames_over_60_fps=*/skip_video_frames_over_60_fps_,
          /*enable_ndk_video=*/enable_ndk_video_,
          /*enable_trivial_optimizations=*/enable_trivial_optimizations_,
          /*enable_codec_thread_improvements=*/
          enable_codec_thread_improvements_},
      std::move(prepared_codec));
  if (result) {
    media_decoder_ = std::move(result.value());
    has_created_codec_ = true;
    if (error_cb_) {
      media_decoder_->Initialize(
          std::bind(&MediaCodecVideoDecoder::ReportError, this, _1, _2));
    }
    media_decoder_->SetPlaybackRate(playback_rate_);

    // Inputs may be pending either because codec initialization is gated on
    // the fps estimate (|needs_fps_to_initialize_codec_|), or because they
    // arrived while a codec creation was pending.
    if (needs_fps_to_initialize_codec_) {
      SB_DCHECK(!pending_input_buffers_.empty());
    } else if (max_codec_creation_retries_ == 0 &&
               !enable_async_codec_creation_) {
      SB_DCHECK(pending_input_buffers_.empty());
    }
    if (!pending_input_buffers_.empty()) {
      WriteInputBuffersInternal(pending_input_buffers_);
      pending_input_buffers_.clear();
    }
    return Success();
  }
  media_decoder_.reset();
  return Failure("Media Decoder is not valid: " + result.error());
}

void MediaCodecVideoDecoder::RetryCodecCreation() {
  SB_CHECK(BelongsToCurrentThread());
  SB_CHECK(codec_creation_retry_job_);
  SB_CHECK(!media_decoder_);

  // This job is running, so the job queue has already removed it; only the
  // token needs to be cleared.
  codec_creation_retry_job_ = JobQueue::JobToken::kUnscheduled;

  auto result = InitializeCodec(stream_info_);
  if (!result) {
    FailPendingCodecCreation(result.error());
    return;
  }
  if (*result == CodecInitStatus::kPending) {
    // Another retry is scheduled, or the codec is being created on the helper
    // thread, which is followed by OnAsyncCodecCreationDone().
    return;
  }
  SB_LOG(INFO) << "MediaCodec created successfully after retry.";
  // The end of stream may have been written while the retry was pending.
  if (end_of_stream_written_) {
    media_decoder_->WriteEndOfStream();
  }
}

void MediaCodecVideoDecoder::StartAsyncCodecCreation(
    const VideoStreamInfo& video_stream_info,
    const jni_zero::JavaRef<jobject>& j_output_surface) {
  SB_CHECK(enable_async_codec_creation_);
  SB_CHECK(!media_decoder_);
  SB_CHECK(!async_codec_creation_);

  UpdateMaxVideoSize(video_stream_info);

  // The same options as MediaCodecDecoder passes to
  // MediaCodec::Factory::CreateVideoMediaCodec() for a clear, non-tunneled,
  // hardware decoded stream. See |enable_async_codec_creation_|.
  MediaCodec::VideoPlatformOptions platform_options;
  platform_options.max_input_size = max_video_input_size_;
  platform_options.skip_video_frames_over_60_fps =
      skip_video_frames_over_60_fps_;
  platform_options.enable_frame_renderer_listener =
      is_video_frame_tracker_enabled_;
  platform_options.is_high_bit_depth =
      video_stream_info.color_metadata.bits_per_channel > 8;

  // From here on IsCodecCreationPending() is true. The decoder keeps holding
  // the output surface that the codec is being configured with, until the
  // codec is created or TeardownCodec() cancels the creation.
  async_codec_creation_ = std::make_shared<AsyncCodecCreation>(
      this, media_codec_factory_, video_stream_info, video_fps_,
      max_video_size_, j_output_surface, color_metadata_, platform_options);
  AsyncCodecCreation::Start(async_codec_creation_);
}

void MediaCodecVideoDecoder::OnAsyncCodecCreationDone(
    const std::shared_ptr<AsyncCodecCreation>& creation) {
  SB_CHECK(BelongsToCurrentThread());
  if (creation != async_codec_creation_) {
    // Cancelled after this job was scheduled.
    return;
  }
  SB_CHECK(!media_decoder_);
  SB_CHECK(!codec_creation_retry_job_);
  async_codec_creation_.reset();

  int64_t creation_finished_at_us = 0;
  auto prepared_codec = creation->TakeResult(&creation_finished_at_us);
  const int64_t attach_started_at_us = CurrentMonotonicTime();
  const size_t pending_inputs = pending_input_buffers_.size();
  // On failure, a retry is scheduled while retry budget remains, as for a
  // codec created on this thread.
  auto result = OnMediaDecoderCreated(
      prepared_codec
          ? CreateMediaDecoder(creation->video_stream_info(),
                               creation->j_output_surface(),
                               std::move(prepared_codec.value()))
          : Result<void>(Unexpected("Failed to prepare MediaCodec: " +
                                    prepared_codec.error())),
      creation->j_output_surface());
  const int64_t now_us = CurrentMonotonicTime();
  SB_LOG(INFO) << "Asynchronous MediaCodec creation done: created="
               << ToString(media_decoder_ != nullptr) << ", prepare(msec)="
               << (creation_finished_at_us - creation->started_at_us()) / 1'000
               << ", waited_for_decoder_thread(msec)="
               << (attach_started_at_us - creation_finished_at_us) / 1'000
               << ", attach_and_start(msec)="
               << (now_us - attach_started_at_us) / 1'000
               << ", pending_inputs=" << pending_inputs
               << ", end_of_stream_written="
               << ToString(end_of_stream_written_);
  if (!result) {
    FailPendingCodecCreation(result.error());
    return;
  }
  if (*result == CodecInitStatus::kPending) {
    return;
  }
  // The end of stream may have been written while the creation was pending.
  if (end_of_stream_written_) {
    media_decoder_->WriteEndOfStream();
  }
}

void MediaCodecVideoDecoder::CancelAsyncCodecCreation() {
  SB_CHECK(BelongsToCurrentThread());
  if (!async_codec_creation_) {
    return;
  }
  SB_LOG(INFO) << "Cancelling the asynchronous MediaCodec creation.";
  async_codec_creation_->Cancel();
  async_codec_creation_.reset();
}

void MediaCodecVideoDecoder::FailPendingCodecCreation(
    const std::string& error) {
  std::string error_message = "Failed to create MediaCodec";
  if (codec_creation_retry_attempts_ > 0) {
    error_message +=
        " after " + std::to_string(codec_creation_retry_attempts_) +
        (codec_creation_retry_attempts_ == 1 ? " retry" : " retries");
  }
  error_message += ": " + error;
  SB_LOG(ERROR) << error_message;
  TeardownCodec();
  pending_input_buffers_.clear();
  if (!error_cb_ && enable_async_codec_creation_) {
    // The creation started in the constructor and failed before Initialize()
    // was called, which reports the error. Without
    // |enable_async_codec_creation_|, the constructor fails instead.
    error_before_initialize_ = error_message;
    return;
  }
  ReportError(kSbPlayerErrorDecode, error_message);
}

void MediaCodecVideoDecoder::CancelPendingCodecCreation() {
  SB_CHECK(BelongsToCurrentThread());
  if (!IsCodecCreationPending()) {
    return;
  }
  if (codec_creation_retry_job_) {
    SB_LOG(INFO) << "Cancelling pending MediaCodec creation retry.";
    RemoveJobByToken(&codec_creation_retry_job_);
  }
  pending_input_buffers_.clear();
  // Cancel the codec creation in flight, if any, reset the retry budget, and
  // release the output surface kept for the pending creation, so that it's
  // available to other players.
  TeardownCodec();
}

void MediaCodecVideoDecoder::NotifyNeedMoreInputForPendingCreation() {
  // Apply the same back-pressure as MediaCodecDecoder's input queue.
  if (pending_input_buffers_.size() <
      static_cast<size_t>(kMaxPendingInputsSize)) {
    decoder_status_cb_(kNeedMoreInput, /*frame=*/nullptr);
  }
}

void MediaCodecVideoDecoder::TeardownCodec() {
  SB_CHECK(BelongsToCurrentThread());
  // Cancelled before the surface is released below: a codec creation that
  // another decoder starts after acquiring the surface then runs on the helper
  // thread after the codec of this one has been released.
  CancelAsyncCodecCreation();
  codec_creation_retry_attempts_ = 0;
  if (owns_video_surface_) {
    video_surface_->Release();
    owns_video_surface_ = false;
  }
  // Reset even when the surface is no longer owned, e.g. after
  // OnSurfaceDestroyed().
  j_acquired_video_surface_.Reset();
  media_decoder_.reset();
  color_metadata_ = std::nullopt;

  SbDecodeTarget decode_target_to_release = kSbDecodeTargetInvalid;
  {
    std::lock_guard lock(decode_target_mutex_);
    if (decode_target_ != nullptr) {
      // Remove OnFrameAvailableListener to make sure the callback
      // would not be called.
      JNIEnv* env = AttachCurrentThread();
      surface_texture_bridge_->RemoveOnFrameAvailableListener(
          env, decode_target_->surface_texture());

      decode_target_to_release = decode_target_;
      decode_target_ = nullptr;
      first_texture_received_ = false;
      has_new_texture_available_.store(false);
    } else {
      // If |decode_target_| is not created, |first_texture_received_| and
      // |has_new_texture_available_| should always be false.
      SB_DCHECK(!first_texture_received_);
      SB_DCHECK(!has_new_texture_available_.load());
    }
  }
  // Release SbDecodeTarget on renderer thread. As |decode_target_mutex_| may
  // be required in renderer thread, SbDecodeTargetReleaseInGlesContext() must
  // be called when |decode_target_mutex_| is not locked, or we may get
  // deadlock.
  if (SbDecodeTargetIsValid(decode_target_to_release)) {
    SbDecodeTargetReleaseInGlesContext(decode_target_graphics_context_provider_,
                                       decode_target_to_release);
  }
}

void MediaCodecVideoDecoder::WriteInputBuffersInternal(
    const InputBuffers& input_buffers) {
  SB_DCHECK(!input_buffers.empty());

  // There's a race condition when suspending the app. If surface view is
  // destroyed before video decoder stopped, |media_decoder_| could be null
  // here. And error_cb_() could be handled asynchronously. It's possible
  // that WriteInputBuffer() is called again when the first WriteInputBuffer()
  // fails, in such case |media_decoder_| will be null.
  if (!media_decoder_) {
    SB_LOG(INFO) << "Trying to write input buffer when media_decoder_ is null.";
    return;
  }

  if (is_video_frame_tracker_enabled_) {
    SB_DCHECK(video_frame_tracker_);
    for (const auto& input_buffer : input_buffers) {
      video_frame_tracker_->OnInputBuffer(input_buffer->timestamp());
    }
  }

  media_decoder_->WriteInputBuffers(input_buffers);
  if (media_decoder_->GetNumberOfPendingInputs() <
      static_cast<size_t>(kMaxPendingInputsSize)) {
    decoder_status_cb_(kNeedMoreInput, NULL);
  } else if (tunnel_mode_audio_session_id_) {
    // In tunnel mode playback when need data is not signaled above, it is
    // possible that the VideoDecoder won't get a chance to send kNeedMoreInput
    // to the renderer again.  Schedule a task to check back.
    Schedule(
        std::bind(&MediaCodecVideoDecoder::OnTunnelModeCheckForNeedMoreInput,
                  this),
        kNeedMoreInputCheckIntervalInTunnelMode);
  }

  if (tunnel_mode_audio_session_id_ && tunnel_mode_prerolling_.load()) {
    for (const auto& input_buffer : input_buffers) {
      if (input_buffer->timestamp() >= video_frame_tracker_->seek_to_time()) {
        tunnel_mode_prerolled_frames_++;
      }
    }
    if (tunnel_mode_prerolled_frames_ >= kTunnelModePrerollFrameCount) {
      TryToSignalPrerollForTunnelMode();
    }
  }
}

void MediaCodecVideoDecoder::ProcessOutputBuffer(
    MediaCodec* media_codec_bridge,
    const DequeueOutputResult& dequeue_output_result,
    int number_of_pending_inputs) {
  SB_CHECK(decoder_status_cb_);
  SB_DCHECK_GE(dequeue_output_result.index, 0);

  bool is_end_of_stream =
      dequeue_output_result.flags & MediaCodec::kBufferFlagEndOfStream;
  if (!is_end_of_stream) {
    ++decoded_output_frames_;
    if (output_format_) {
      ++buffered_output_frames_;
      // We have to wait until we feed enough inputs to the decoder and receive
      // enough outputs before update |max_buffered_output_frames_|. Otherwise,
      // |max_buffered_output_frames_| may be updated to a very small number
      // when we receive the first few outputs.
      if (decoded_output_frames_ > kInitialPrerollFrameCount &&
          buffered_output_frames_ > max_buffered_output_frames_) {
        max_buffered_output_frames_ = buffered_output_frames_;
        MaxMediaCodecOutputBuffersLookupTable::GetInstance()
            ->UpdateMaxOutputBuffers(output_format_.value(),
                                     max_buffered_output_frames_);
      }
    }
  }

  bool need_more_input =
      !is_end_of_stream && number_of_pending_inputs < kMaxPendingInputsSize;
  decoder_status_cb_(
      need_more_input ? kNeedMoreInput : kBufferFull,
      make_scoped_refptr<VideoFrameImpl>(
          dequeue_output_result, media_codec_bridge,
          std::bind(&MediaCodecVideoDecoder::OnVideoFrameRelease, this, _1)));
}

void MediaCodecVideoDecoder::OnEndOfStreamWritten(
    MediaCodec* media_codec_bridge) {
  if (!tunnel_mode_audio_session_id_) {
    return;
  }

  SB_CHECK(decoder_status_cb_);

  // TODO: Refactor the VideoDecoder and the VideoRendererImpl to improve the
  //       handling of preroll and EOS for pure punchout decoders.
  decoder_status_cb_(kBufferFull, VideoFrame::CreateEOSFrame());
  sink_->Render();
}

void MediaCodecVideoDecoder::RefreshOutputFormat(
    MediaCodec* media_codec_bridge) {
  SB_CHECK(media_codec_bridge);
  SB_DLOG(INFO) << "Output format changed, trying to dequeue again.";

  std::lock_guard lock(decode_target_mutex_);
  std::optional<FrameSize> output_size = media_codec_bridge->GetOutputSize();
  if (!output_size) {
    SB_LOG(WARNING)
        << "GetOutputSize() returned null. Defaulting to an empty FrameSize.";
    // We default to an empty FrameSize instead of propagating a failure to
    // ensure system robustness. The calling code historically does not expect
    // this call to fail and is not equipped to handle a null optional.
    output_size = FrameSize();
  }

  // Record the latest dimensions of the decoded input.
  frame_sizes_.push_back(*output_size);

  if (tunnel_mode_audio_session_id_) {
    return;
  }
  if (first_output_format_changed_) {
    // After resolution changes, the output buffers may have frames of different
    // resolutions. In that case, it's hard to determine the max supported
    // output buffers. So, we reset |output_format_| to null here to skip max
    // output buffers check.
    output_format_ = std::nullopt;
    return;
  }
  output_format_ =
      VideoOutputFormat(video_codec_, frame_sizes_.back().display_size,
                        color_metadata_.has_value());
  first_output_format_changed_ = true;
  auto max_output_buffers =
      MaxMediaCodecOutputBuffersLookupTable::GetInstance()
          ->GetMaxOutputVideoBuffers(output_format_.value());
  if (max_output_buffers > 0 &&
      max_output_buffers <
          static_cast<int>(initial_number_of_preroll_frames_)) {
    number_of_preroll_frames_ = max_output_buffers;
  }
}

bool MediaCodecVideoDecoder::Tick(MediaCodec* media_codec_bridge) {
  // Tunnel mode renders frames in MediaCodec automatically and shouldn't reach
  // here.
  SB_DCHECK(!tunnel_mode_audio_session_id_);
  return sink_->Render();
}

void MediaCodecVideoDecoder::OnFlushing() {
  SB_CHECK(BelongsToCurrentThread());

  if (decoder_status_cb_) {
    decoder_status_cb_(kReleaseAllFrames, NULL);
  }
}

bool MediaCodecVideoDecoder::IsBufferDecodeOnly(
    const scoped_refptr<InputBuffer>& input_buffer) {
  if (!is_video_frame_tracker_enabled_) {
    return false;
  }

  SB_CHECK(video_frame_tracker_);
  return input_buffer->timestamp() < video_frame_tracker_->seek_to_time();
}

void MediaCodecVideoDecoder::TryToSignalPrerollForTunnelMode() {
  if (!tunnel_mode_first_frame_rendered_ ||
      tunnel_mode_prerolled_frames_ < kTunnelModePrerollFrameCount) {
    return;
  }

  if (tunnel_mode_prerolling_.exchange(false)) {
    SB_LOG(INFO) << "Tunnel mode preroll finished.";
    // TODO: Currently the decoder sends a dummy frame to the renderer to signal
    //       preroll finish.  We should investigate a better way for prerolling
    //       when the video is rendered directly by the decoder, maybe by always
    //       sending placeholder frames.
    decoder_status_cb_(kNeedMoreInput,
                       new VideoFrame(video_frame_tracker_->seek_to_time()));
  }
}

void MediaCodecVideoDecoder::OnFrameRendered(int64_t frame_timestamp) {
  SB_DCHECK(is_video_frame_tracker_enabled_);
  SB_CHECK(video_frame_tracker_);

  video_frame_tracker_->OnFrameRendered(frame_timestamp);
}

void MediaCodecVideoDecoder::OnFirstTunnelFrameReady() {
  SB_DCHECK(tunnel_mode_audio_session_id_);
  if (apply_transaction_to_frame_on_surface_cleanup_) {
    // A previous non-tunnel playback may have hidden the surface. The codec
    // renders tunnel mode frames itself, so show the surface right away.
    video_surface_->SetVisible(true);
  }

  tunnel_mode_first_frame_rendered_.store(true);
  TryToSignalPrerollForTunnelMode();
}

void MediaCodecVideoDecoder::OnTunnelModeCheckForNeedMoreInput() {
  SB_CHECK(BelongsToCurrentThread());
  SB_DCHECK(tunnel_mode_audio_session_id_);

  // There's a race condition when suspending the app. If surface view is
  // destroyed before this function is called, |media_decoder_| could be null
  // here, in such case |media_decoder_| will be null.
  if (!media_decoder_) {
    SB_LOG(INFO) << "Trying to call OnTunnelModeCheckForNeedMoreInput() when"
                 << " media_decoder_ is null.";
    return;
  }

  if (media_decoder_->GetNumberOfPendingInputs() <
      static_cast<size_t>(kMaxPendingInputsSize)) {
    decoder_status_cb_(kNeedMoreInput, NULL);
    return;
  }

  Schedule(std::bind(&MediaCodecVideoDecoder::OnTunnelModeCheckForNeedMoreInput,
                     this),
           kNeedMoreInputCheckIntervalInTunnelMode);
}

void MediaCodecVideoDecoder::OnVideoFrameRelease(bool rendered) {
  // Check the const flag first to avoid an atomic exchange on every frame when
  // the feature is disabled. This is called before the first frame is queued
  // to the surface, so the surface is shown together with it.
  if (rendered && apply_transaction_to_frame_on_surface_cleanup_ &&
      !has_drawn_first_frame_.exchange(true)) {
    video_surface_->ShowWithNextFrame();
  }
  if (output_format_) {
    --buffered_output_frames_;
    SB_DCHECK_GE(buffered_output_frames_, 0);
  }
}

void MediaCodecVideoDecoder::MaybeHideVideoSurfaceOnTeardown() {
  SB_CHECK(BelongsToCurrentThread());
  if (!apply_transaction_to_frame_on_surface_cleanup_ ||
      tunnel_mode_audio_session_id_.has_value() ||
      has_hidden_video_surface_on_teardown_) {
    return;
  }

  // |owns_video_surface_| is cleared in OnSurfaceDestroyed(), so the surface is
  // alive while it is set, even if it was acquired after a previous surface was
  // destroyed.
  bool should_hide_surface = owns_video_surface_;
  if (!should_hide_surface && has_drawn_first_frame_.load()) {
    // The decoder released the surface after rendering to it, e.g. on a seek
    // with |enable_flush_during_seek_| disabled, so its last frame may still be
    // displayed. Hide it, unless the surface has been destroyed since, or has
    // been acquired by another decoder that may be rendering to it already.
    // Note that |surface_destroy_mutex_| must not be held while acquiring the
    // video surface mutex, see JNI_VideoSurfaceView_OnVideoSurfaceChanged().
    {
      std::lock_guard lock(surface_destroy_mutex_);
      should_hide_surface = !surface_destroyed_;
    }
    should_hide_surface =
        should_hide_surface && !video_surface_->IsHeldByAnotherHolder();
  }
  if (!should_hide_surface) {
    return;
  }

  has_hidden_video_surface_on_teardown_ = true;
  // Don't show the surface again if a frame is drawn after this.
  has_drawn_first_frame_.store(true);
  // Note that if the first frame is being drawn on the output thread right
  // now, i.e. OnVideoFrameRelease() has just attached showing the surface to
  // it, the surface is shown again when that frame is displayed, as
  // SurfaceFlinger applies the change together with the frame, possibly after
  // the change below. The surface then keeps displaying that frame until the
  // next playback shows the surface together with its own first frame.
  video_surface_->SetVisible(false);
}

void MediaCodecVideoDecoder::OnSurfaceDestroyed() {
  if (!BelongsToCurrentThread()) {
    // Wait until codec is stopped.
    std::unique_lock lock(surface_destroy_mutex_);
    surface_destroyed_ = false;
    Schedule(std::bind(&MediaCodecVideoDecoder::OnSurfaceDestroyed, this));
    surface_condition_variable_.wait_for(lock,
                                         std::chrono::microseconds(1'000'000),
                                         [this] { return surface_destroyed_; });
    return;
  }
  // When this function is called, the decoder no longer owns the surface.
  owns_video_surface_ = false;
  needs_surface_reset_or_cleanup_ = false;
  // A pending codec creation would fail without a surface; cancel it silently
  // to keep the suspend behavior unchanged (no error is reported).
  // TeardownCodec() below handles the case without a pending creation.
  CancelPendingCodecCreation();
  TeardownCodec();
  // As with a codec, wait for a codec whose creation was cancelled to be
  // released from the surface before reporting that the codec is stopped.
  AsyncCodecCreationRunner::GetInstance()->WaitForOrphanedCodecs(
      kOrphanedCodecReleaseOnSurfaceDestroyedTimeoutUs);
  {
    std::lock_guard lock(surface_destroy_mutex_);
    surface_destroyed_ = true;
  }
  surface_condition_variable_.notify_one();
}

void MediaCodecVideoDecoder::ReportError(SbPlayerError error,
                                         const std::string& error_message) {
  SB_DCHECK(error_cb_);

  if (!error_cb_) {
    return;
  }

  error_cb_(error, error_message);
}

void MediaCodecVideoDecoder::ResetInternal(bool skip_flush) {
  SB_CHECK(BelongsToCurrentThread());

  // If fail to flush |media_decoder_| or |media_decoder_| is null, then
  // re-create |media_decoder_|. If |needs_fps_to_initialize_codec_| is true,
  // set video_fps_ to 0 will call InitializeCodec(),
  // which we do not need if flush the codec.
  if (!enable_flush_during_seek_ || skip_flush || !media_decoder_ ||
      !media_decoder_->Flush()) {
    TeardownCodec();
    if (reset_delay_usec_ > 0) {
      usleep(reset_delay_usec_);
    }

    // Note that |input_buffer_written_| may not be strictly accurate after
    // Flush() since it counts all buffers written since codec initialization.
    // This is acceptable because it is used to estimate pre-roll frames, and
    // retaining its accumulated value correctly signals that we are past the
    // initial pre-roll phase after a Flush().
    input_buffer_written_ = 0;
    video_fps_ = 0;
    is_flushed_ = false;
  } else {
    is_flushed_ = true;
  }
  CancelPendingJobs();

  // CancelPendingJobs() above dropped any scheduled codec creation retry. The
  // next WriteInputBuffers() starts a new initialization episode with a full
  // retry budget.
  codec_creation_retry_job_ = JobQueue::JobToken::kUnscheduled;
  codec_creation_retry_attempts_ = 0;

  // TODO(b/291959069): After flush |media_decoder_|, the output buffers
  // may have invalid frames. Reset |output_format_| to null here to skip max
  // output buffers check.
  decoded_output_frames_ = 0;
  output_format_ = std::nullopt;

  tunnel_mode_prerolling_.store(true);
  tunnel_mode_first_frame_rendered_.store(false);
  tunnel_mode_prerolled_frames_.store(0);
  end_of_stream_written_ = false;
  pending_input_buffers_.clear();

  // TODO: We rely on VideoRenderAlgorithmTunneled::Seek() to be called inside
  //       VideoRenderer::Seek() after calling MediaCodecVideoDecoder::Reset()
  //       to update the seek status of |video_frame_tracker_|.  This is
  //       slightly flaky as it depends on the behavior of the video renderer.
}

// Returns true if |input_buffer| uses a configuration the current codec can't
// decode, e.g. after a SourceBuffer.changeType() call.
// TODO (b/564788162): Support cross-codec transitions.
bool MediaCodecVideoDecoder::NeedsCodecTransition(
    const scoped_refptr<InputBuffer>& input_buffer) const {
  SB_DCHECK_EQ(input_buffer->video_stream_info().codec, video_codec_);
  if (!media_decoder_) {
    return false;
  }
  const SbMediaColorMetadata& stream_color =
      input_buffer->video_stream_info().color_metadata;
  const bool stream_is_hdr = !IsIdentity(stream_color);
  const bool codec_is_hdr = color_metadata_.has_value();
  if (stream_is_hdr != codec_is_hdr) {
    return true;
  }
  // Only compare the fields that reach MediaCodec: CreateVideoMediaCodec()
  // passes these to the Java ColorInfo, which sets the MediaFormat's color
  // standard/transfer/range and HDR static info. Others (e.g. matrix) are
  // unused by the codec.
  return stream_is_hdr &&
         (stream_color.primaries != color_metadata_->primaries ||
          stream_color.transfer != color_metadata_->transfer ||
          stream_color.range != color_metadata_->range ||
          stream_color.max_cll != color_metadata_->max_cll ||
          stream_color.max_fall != color_metadata_->max_fall ||
          !Equal(stream_color.mastering_metadata,
                 color_metadata_->mastering_metadata));
}

}  // namespace starboard
