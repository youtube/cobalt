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

#include "starboard/android/shared/media_codec_video_decoder.h"

#include <EGL/egl.h>
#include <android/api-level.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "base/android/jni_string.h"
#include "base/test/metrics/histogram_tester.h"
#include "starboard/android/shared/fake_media_codec.h"
#include "starboard/android/shared/media_capabilities_cache.h"
#include "starboard/android/shared/video_window.h"
#include "starboard/common/ref_counted.h"
#include "starboard/common/time.h"
#include "starboard/decode_target.h"
#include "starboard/extension/experimental/player_metrics.h"
#include "starboard/media.h"
#include "starboard/player.h"
#include "starboard/shared/starboard/experimental_features.h"
#include "starboard/shared/starboard/feature_list.h"
#include "starboard/shared/starboard/features.h"
#include "starboard/shared/starboard/player/input_buffer_internal.h"
#include "starboard/shared/starboard/player/job_queue.h"
#include "starboard/shared/starboard/player/player_metrics_state.h"
#include "starboard/testing/scoped_feature_list.h"
#include "testing/gmock/include/gmock/gmock.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "third_party/jni_zero/jni_zero.h"

namespace starboard {
namespace {

using ::jni_zero::AttachCurrentThread;
using ::testing::Optional;

const VideoStreamInfo kDefaultVideoStreamInfo = [] {
  VideoStreamInfo info;
  info.codec = kSbMediaVideoCodecH264;
  info.frame_size = {1920, 1080};
  info.color_metadata.primaries = kSbMediaPrimaryIdBt709;
  info.color_metadata.transfer = kSbMediaTransferIdBt709;
  info.color_metadata.matrix = kSbMediaMatrixIdBt709;
  info.color_metadata.range = kSbMediaRangeIdLimited;
  return info;
}();

const VideoStreamInfo kHdrVideoStreamInfo = [] {
  VideoStreamInfo info = kDefaultVideoStreamInfo;
  info.color_metadata.primaries = kSbMediaPrimaryIdBt2020;
  info.color_metadata.transfer = kSbMediaTransferIdSmpteSt2084;
  info.color_metadata.matrix = kSbMediaMatrixIdBt2020NonconstantLuminance;
  info.color_metadata.mastering_metadata.luminance_max = 1000;
  return info;
}();

const VideoStreamInfo kAv1VideoStreamInfo = [] {
  VideoStreamInfo info = kDefaultVideoStreamInfo;
  info.codec = kSbMediaVideoCodecAv1;
  return info;
}();

ExperimentalFeatures MakeVideoDecoderImprovementsFeatures(int64_t flags) {
  return ExperimentalFeatures(ExperimentalFeatures::Map{
      {std::string(kMediaAndroidVideoDecoderImprovements.key()), flags}});
}

ExperimentalFeatures MakeInitializeVideoCodecWithColorMetadataFeatures(
    bool enabled) {
  return ExperimentalFeatures(ExperimentalFeatures::Map{
      {std::string(kMediaInitializeVideoCodecWithColorMetadata.key()),
       int64_t{enabled ? 1 : 0}}});
}

// Forces `MediaCapabilitiesCache::IsAv18kCappedAt30()` to return true so AV1
// decoders deterministically delay `InitializeCodec()` until enough inputs
// arrive to estimate frame rate.
//
// Lifetime & Ownership: Stack-allocated per test and restores the prior cache
// state on destruction.
//
// Threading: Used on the main test thread.
class ScopedForceAv1FpsCheck {
 public:
  ScopedForceAv1FpsCheck()
      : was_enabled_(MediaCapabilitiesCache::GetInstance()->IsEnabled()) {
    MediaCapabilitiesCache::GetInstance()->SetCacheEnabled(false);
  }

  ScopedForceAv1FpsCheck(const ScopedForceAv1FpsCheck&) = delete;
  ScopedForceAv1FpsCheck& operator=(const ScopedForceAv1FpsCheck&) = delete;

  ~ScopedForceAv1FpsCheck() {
    MediaCapabilitiesCache::GetInstance()->SetCacheEnabled(was_enabled_);
  }

 private:
  const bool was_enabled_;
};

// Ensures a global punch-out video surface is registered in `video_window.cc`
// during a test (even on headless test runs) and restores the prior surface on
// destruction.
//
// Lifetime & Ownership: Stack-allocated per test and owns any temporary
// `SurfaceTexture` and `Surface` objects it creates.
//
// Threading: Used on the main test thread.
class ScopedGlobalVideoSurface {
 public:
  ScopedGlobalVideoSurface() {
    JNIEnv* env = AttachCurrentThread();
    video_surface_view_class_.Reset(
        jni_zero::GetClass(env, "dev/cobalt/media/VideoSurfaceView"));
    notify_method_ = env->GetStaticMethodID(video_surface_view_class_.obj(),
                                            "notifyVideoSurfaceChanged",
                                            "(Landroid/view/Surface;)V");
    jmethodID get_current_method =
        env->GetStaticMethodID(video_surface_view_class_.obj(),
                               "getCurrentSurface", "()Landroid/view/Surface;");
    jni_zero::ScopedJavaLocalRef<jobject> current_surface(
        env, env->CallStaticObjectMethod(video_surface_view_class_.obj(),
                                         get_current_method));
    original_surface_.Reset(current_surface);
    if (VideoSurfaceHolder::IsVideoSurfaceAvailable()) {
      return;
    }

    CreateTemporarySurface(env, &fallback_surface_texture_, &fallback_surface_);
    NotifySurfaceChanged(env, fallback_surface_.obj());
  }

  ScopedGlobalVideoSurface(const ScopedGlobalVideoSurface&) = delete;
  ScopedGlobalVideoSurface& operator=(const ScopedGlobalVideoSurface&) = delete;

  ~ScopedGlobalVideoSurface() {
    JNIEnv* env = AttachCurrentThread();
    NotifySurfaceChanged(env, original_surface_.obj());
    ReleaseTemporarySurface(env, &fallback_surface_,
                            &fallback_surface_texture_);
    ReleaseTemporarySurface(env, &replacement_surface_,
                            &replacement_surface_texture_);
  }

  void ReplaceSurface() {
    JNIEnv* env = AttachCurrentThread();
    ReleaseTemporarySurface(env, &replacement_surface_,
                            &replacement_surface_texture_);
    CreateTemporarySurface(env, &replacement_surface_texture_,
                           &replacement_surface_);
    NotifySurfaceChanged(env, replacement_surface_.obj());
  }

 private:
  static void CreateTemporarySurface(
      JNIEnv* env,
      jni_zero::ScopedJavaGlobalRef<jobject>* out_surface_texture,
      jni_zero::ScopedJavaGlobalRef<jobject>* out_surface) {
    jni_zero::ScopedJavaLocalRef<jclass> surface_texture_class(
        env, env->FindClass("android/graphics/SurfaceTexture"));
    jmethodID surface_texture_ctor =
        env->GetMethodID(surface_texture_class.obj(), "<init>", "(I)V");
    jni_zero::ScopedJavaLocalRef<jobject> surface_texture(
        env, env->NewObject(surface_texture_class.obj(), surface_texture_ctor,
                            /*texName=*/0));

    jni_zero::ScopedJavaLocalRef<jclass> surface_class(
        env, env->FindClass("android/view/Surface"));
    jmethodID surface_ctor = env->GetMethodID(
        surface_class.obj(), "<init>", "(Landroid/graphics/SurfaceTexture;)V");
    jni_zero::ScopedJavaLocalRef<jobject> surface(
        env, env->NewObject(surface_class.obj(), surface_ctor,
                            surface_texture.obj()));

    out_surface_texture->Reset(surface_texture);
    out_surface->Reset(surface);
  }

  static void ReleaseTemporarySurface(
      JNIEnv* env,
      jni_zero::ScopedJavaGlobalRef<jobject>* surface,
      jni_zero::ScopedJavaGlobalRef<jobject>* surface_texture) {
    if (*surface) {
      jni_zero::ScopedJavaLocalRef<jclass> surface_class(
          env, env->FindClass("android/view/Surface"));
      jmethodID release_method =
          env->GetMethodID(surface_class.obj(), "release", "()V");
      env->CallVoidMethod(surface->obj(), release_method);
      surface->Reset();
    }
    if (*surface_texture) {
      jni_zero::ScopedJavaLocalRef<jclass> surface_texture_class(
          env, env->FindClass("android/graphics/SurfaceTexture"));
      jmethodID release_method =
          env->GetMethodID(surface_texture_class.obj(), "release", "()V");
      env->CallVoidMethod(surface_texture->obj(), release_method);
      surface_texture->Reset();
    }
  }

  void NotifySurfaceChanged(JNIEnv* env, jobject surface) {
    env->CallStaticVoidMethod(video_surface_view_class_.obj(), notify_method_,
                              surface);
  }

  jni_zero::ScopedJavaGlobalRef<jclass> video_surface_view_class_;
  jmethodID notify_method_ = nullptr;
  jni_zero::ScopedJavaGlobalRef<jobject> original_surface_;
  jni_zero::ScopedJavaGlobalRef<jobject> fallback_surface_texture_;
  jni_zero::ScopedJavaGlobalRef<jobject> fallback_surface_;
  jni_zero::ScopedJavaGlobalRef<jobject> replacement_surface_texture_;
  jni_zero::ScopedJavaGlobalRef<jobject> replacement_surface_;
};

// Fakes the video surface of VideoSurfaceView, and records how the decoder
// uses it.
class FakeVideoSurface : public MediaCodecVideoDecoder::VideoSurface {
 public:
  // Simulates another decoder holding the surface.
  void set_held_by_another_holder(bool held_by_another_holder) {
    held_by_another_holder_.store(held_by_another_holder);
  }

  bool held() const { return held_.load(); }
  int clean_up_count() const { return clean_up_count_.load(); }
  int reset_count() const { return reset_count_.load(); }
  int show_with_next_frame_count() const {
    return show_with_next_frame_count_.load();
  }
  std::vector<bool> visibility_changes() const {
    std::lock_guard lock(mutex_);
    return visibility_changes_;
  }

  // MediaCodecVideoDecoder::VideoSurface implementation.
  jni_zero::ScopedJavaLocalRef<jobject> Acquire() override {
    if (held_.load() || held_by_another_holder_.load()) {
      return {};
    }
    held_.store(true);
    return surface_.AsLocalRef(AttachCurrentThread());
  }
  void Release() override { held_.store(false); }
  bool IsHeldByAnotherHolder() const override {
    return held_by_another_holder_.load();
  }
  void CleanUp(SbDecodeTargetGraphicsContextProvider* gpu_provider) override {
    clean_up_count_++;
  }
  void Reset() override { reset_count_++; }
  void SetVisible(bool visible) override {
    std::lock_guard lock(mutex_);
    visibility_changes_.push_back(visible);
  }
  void ShowWithNextFrame() override { show_with_next_frame_count_++; }

 private:
  const jni_zero::ScopedJavaGlobalRef<jstring> surface_{
      base::android::ConvertUTF8ToJavaString(AttachCurrentThread(),
                                             "fake_video_surface")};
  std::atomic<bool> held_{false};
  std::atomic<bool> held_by_another_holder_{false};
  std::atomic<int> clean_up_count_{0};
  std::atomic<int> reset_count_{0};
  std::atomic<int> show_with_next_frame_count_{0};
  mutable std::mutex mutex_;
  std::vector<bool> visibility_changes_;  // Guarded by |mutex_|.
};

class MediaCodecVideoDecoderTest : public ::testing::Test {
 protected:
  // Creates the decoder without asserting success, so tests can exercise
  // creation failures. The decoder renders to an AndroidOverlay surface if
  // |use_android_overlay| is set, and to |fake_video_surface_| otherwise,
  // unless |use_fake_video_surface_| is unset. |codec_creation_failures| is the
  // number of initial FakeMediaCodecFactory::CreateVideoMediaCodec() calls that
  // fail.
  NonNullResult<std::unique_ptr<MediaCodecVideoDecoder>> TryCreateDecoder(
      const std::string& max_video_capabilities = "",
      const VideoStreamInfo* initial_stream_info = nullptr,
      ExperimentalFeatures experimental_features = {},
      bool enable_flush_during_seek = false,
      std::optional<int> tunnel_mode_audio_session_id = {},
      bool use_android_overlay = true,
      int codec_creation_failures = 0) {
    auto factory = std::make_unique<FakeMediaCodecFactory>();
    fake_factory_ = factory.get();  // Save raw pointer before moving!
    fake_factory_->set_video_codec_creation_failures_remaining(
        codec_creation_failures);
    fake_factory_->set_video_codec_creation_delay_us(
        video_codec_creation_delay_us_);

    MediaCodecVideoDecoder::StreamConfig stream_config{
        initial_stream_info ? *initial_stream_info : kDefaultVideoStreamInfo,
        /*drm_system=*/kSbDrmSystemInvalid, kSbPlayerOutputModePunchOut,
        /*decode_target_graphics_context_provider=*/
        &fake_graphics_context_provider_,
        /*surface_view=*/use_android_overlay ? dummy_surface_.obj() : nullptr,
        max_video_capabilities};

    MediaCodecVideoDecoder::TunnelModeConfig tunnel_config;
    tunnel_config.audio_session_id = tunnel_mode_audio_session_id;
    MediaCodecVideoDecoder::PipelineConfig pipeline_config;
    pipeline_config.experimental_features = std::move(experimental_features);
    pipeline_config.enable_flush_during_seek = enable_flush_during_seek;
    MediaCodecVideoDecoder::PlatformOptions platform_options;

    return MediaCodecVideoDecoder::CreateForTesting(
        std::move(factory),  // Transfer ownership
        use_fake_video_surface_ ? &fake_video_surface_ : nullptr, &job_queue_,
        stream_config, tunnel_config, pipeline_config, platform_options);
  }

  // Like TryCreateDecoder(), but asserts success and sets up the sink.
  void CreateDecoder(const std::string& max_video_capabilities = "",
                     const VideoStreamInfo* initial_stream_info = nullptr,
                     ExperimentalFeatures experimental_features = {},
                     bool enable_flush_during_seek = false,
                     std::optional<int> tunnel_mode_audio_session_id = {},
                     bool use_android_overlay = true,
                     int codec_creation_failures = 0) {
    auto result =
        TryCreateDecoder(max_video_capabilities, initial_stream_info,
                         std::move(experimental_features),
                         enable_flush_during_seek, tunnel_mode_audio_session_id,
                         use_android_overlay, codec_creation_failures);

    ASSERT_TRUE(result);
    decoder_ = std::move(result.value());

    // Setup sink to avoid crashes in Tick() on decoder thread
    auto sink = decoder_->GetSink();
    ASSERT_NE(sink, nullptr);
    sink->SetRenderCB([this](
                          const VideoRendererSink::DrawFrameCB& draw_frame_cb) {
      {
        std::lock_guard lock(callback_mutex_);
        render_count_++;
        if (on_render_cb_) {
          on_render_cb_();
        }
      }
      std::lock_guard lock(render_mutex_);
      while (!frames_to_draw_.empty()) {
        scoped_refptr<VideoFrame> frame = std::move(frames_to_draw_.front());
        frames_to_draw_.pop_front();
        draw_frame_cb(frame, frame->timestamp() * 1000);
      }
    });
  }

  void QueueFrameForDraw(const scoped_refptr<VideoFrame>& frame) {
    std::lock_guard lock(render_mutex_);
    frames_to_draw_.push_back(frame);
  }

  // Creates a decoder that renders to the video surface of VideoSurfaceView,
  // i.e. |fake_video_surface_|, instead of an AndroidOverlay surface.
  void CreateDecoderForVideoSurfaceView(
      bool enable_flush_during_seek = false,
      std::optional<int> tunnel_mode_audio_session_id = {}) {
    CreateDecoder(/*max_video_capabilities=*/"",
                  /*initial_stream_info=*/nullptr,
                  /*experimental_features=*/{}, enable_flush_during_seek,
                  tunnel_mode_audio_session_id, /*use_android_overlay=*/false);
  }

  // Initializes the decoder, which then draws the decoded frames on the next
  // render while |draw_frames_| is set, and drops them otherwise.
  void InitializeDecoderWithDrawing() {
    decoder_->Initialize(
        [this](VideoDecoder::Status status,
               const scoped_refptr<VideoFrame>& frame) {
          if (frame && !frame->is_end_of_stream() && draw_frames_.load()) {
            QueueFrameForDraw(frame);
          }
        },
        [this](SbPlayerError error, const std::string& msg) {
          error_called_ = true;
        });
  }

  // Decodes a frame at |timestamp| via the input and output buffer |index| of
  // the current codec. Returns whether the frame was released for rendering,
  // as opposed to being dropped, or std::nullopt on failure.
  std::optional<bool> DecodeFrame(int index, int64_t timestamp) {
    decoder_->WriteInputBuffers({CreateDummyVideoInputBuffer(timestamp, 1024)});
    // Writing may have created a new codec, e.g. after a seek.
    FakeMediaCodec* codec = GetFakeVideoCodec();
    if (!codec) {
      return std::nullopt;
    }
    codec->SimulateInputBufferAvailable(index);
    if (!codec->WaitForInputQueue(1, 1000)) {
      return std::nullopt;
    }
    codec->ConsumeQueuedInputs();

    codec->SimulateOutputAvailable(index, /*flags=*/0, /*offset=*/0, timestamp,
                                   /*size=*/1024);
    if (!codec->WaitForOutputReleased(1, 1000)) {
      return std::nullopt;
    }
    std::vector<FakeMediaCodec::ReleasedOutput> released =
        codec->ConsumeReleasedOutputs();
    if (released.size() != 1) {
      return std::nullopt;
    }
    return released[0].render;
  }

  // Simulates Android destroying the video surface, e.g. on app suspend. Like
  // JNI_VideoSurfaceView_OnVideoSurfaceChanged(), this notifies the decoder
  // holding the surface, which no longer holds it afterwards.
  void DestroyVideoSurface() {
    decoder_->OnSurfaceDestroyed();
    fake_video_surface_.Release();
  }

  // Experimental features with |retry_count| codec creation retries and a
  // |delay_ms| base delay.
  static ExperimentalFeatures CodecCreationRetryFeatures(int retry_count,
                                                         int delay_ms = 0) {
    return ExperimentalFeatures(ExperimentalFeatures::Map{
        {std::string(kMediaVideoCodecCreationRetryCount.key()),
         static_cast<int64_t>(retry_count)},
        {std::string(kMediaVideoCodecCreationRetryDelayMs.key()),
         static_cast<int64_t>(delay_ms)}});
  }

  // Creates a decoder with a retry budget of |codec_creation_retry_count| and
  // a 10ms base delay, whose first |codec_creation_failures| MediaCodec
  // creations fail.
  void CreateDecoderWithCodecCreationRetries(int codec_creation_retry_count,
                                             int codec_creation_failures) {
    CreateDecoder(/*max_video_capabilities=*/"",
                  /*initial_stream_info=*/nullptr,
                  CodecCreationRetryFeatures(codec_creation_retry_count,
                                             /*delay_ms=*/10),
                  /*enable_flush_during_seek=*/false,
                  /*tunnel_mode_audio_session_id=*/std::nullopt,
                  /*use_android_overlay=*/true, codec_creation_failures);
  }

  // The test thread owns |job_queue_|, so delayed jobs (e.g. codec creation
  // retries) only run when the queue is pumped. Pumps the queue until
  // |predicate| holds or |timeout_ms| elapses; returns whether it holds.
  bool PumpJobQueueUntil(std::function<bool()> predicate, int timeout_ms) {
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeout_ms);
    while (!predicate()) {
      if (std::chrono::steady_clock::now() >= deadline) {
        return false;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
      job_queue_.RunUntilIdle();
    }
    return true;
  }

  // Pumps the job queue for |duration_ms| regardless of state.
  void PumpJobQueueFor(int duration_ms) {
    PumpJobQueueUntil([] { return false; }, duration_ms);
  }

  scoped_refptr<InputBuffer> CreateDummyVideoInputBuffer(
      int64_t timestamp,
      int size,
      const VideoStreamInfo* stream_info = nullptr,
      bool is_key_frame = false) {
    uint8_t* buffer = new uint8_t[size];
    memset(buffer, 0, size);

    SbPlayerSampleInfo sample_info = {};
    sample_info.type = kSbMediaTypeVideo;
    sample_info.buffer = buffer;
    sample_info.buffer_size = size;
    sample_info.timestamp = timestamp;
    const VideoStreamInfo& info =
        stream_info ? *stream_info : kDefaultVideoStreamInfo;
    info.ConvertTo(&sample_info.video_sample_info.stream_info);
    sample_info.video_sample_info.is_key_frame = is_key_frame;

    auto deallocate_func = [](SbPlayer player, void* context,
                              const void* sample_buffer) {
      delete[] static_cast<const uint8_t*>(sample_buffer);
    };

    return make_scoped_refptr<InputBuffer>(deallocate_func, /*player=*/nullptr,
                                           /*context=*/nullptr, sample_info);
  }

  FakeMediaCodec* GetFakeVideoCodec() {
    return fake_factory_ ? fake_factory_->last_created_video_codec() : nullptr;
  }

  void InitializeDecoder() {
    decoder_->Initialize(
        [this](VideoDecoder::Status status,
               const scoped_refptr<VideoFrame>& frame) {
          std::lock_guard lock(callback_mutex_);
          if (status == VideoDecoder::kNeedMoreInput) {
            need_more_input_count_++;
          }
          if (frame && frame->is_end_of_stream()) {
            eos_frame_count_++;
          }
        },
        [this](SbPlayerError error, const std::string& msg) {
          error_called_ = true;
          error_count_++;
          last_error_ = error;
        });
  }

  int need_more_input_count() {
    std::lock_guard lock(callback_mutex_);
    return need_more_input_count_;
  }

  int eos_frame_count() {
    std::lock_guard lock(callback_mutex_);
    return eos_frame_count_;
  }

  // Makes |expected_count| input slots available on |fake_codec|, waits for
  // them to be filled, and returns the queued inputs.
  static std::vector<FakeMediaCodec::QueuedInput> DrainQueuedInputs(
      FakeMediaCodec* fake_codec,
      size_t expected_count) {
    for (size_t i = 0; i < expected_count; ++i) {
      fake_codec->SimulateInputBufferAvailable(static_cast<int>(i));
    }
    EXPECT_TRUE(fake_codec->WaitForInputQueue(expected_count, 1000));
    return fake_codec->ConsumeQueuedInputs();
  }

  // Verifies that |fake_codec| receives one data buffer followed by a single
  // end-of-stream buffer, with no extra end-of-stream queued afterwards.
  static void ExpectSingleInputAndSingleEndOfStream(
      FakeMediaCodec* fake_codec) {
    for (int i = 0; i < 3; ++i) {
      fake_codec->SimulateInputBufferAvailable(i);
    }
    ASSERT_TRUE(fake_codec->WaitForInputQueue(2, 1000));
    // No second end of stream follows.
    EXPECT_FALSE(fake_codec->WaitForInputQueue(3, 200));
    auto queued_inputs = fake_codec->ConsumeQueuedInputs();
    ASSERT_EQ(queued_inputs.size(), 2U);
    EXPECT_EQ(queued_inputs[0].flags & MediaCodec::kBufferFlagEndOfStream, 0);
    EXPECT_NE(queued_inputs[1].flags & MediaCodec::kBufferFlagEndOfStream, 0);
  }

  std::atomic<bool> error_called_{false};
  // Whether a decoder initialized via InitializeDecoderWithDrawing() draws the
  // decoded frames.
  std::atomic<bool> draw_frames_{true};
  std::atomic<int> error_count_{0};
  std::atomic<SbPlayerError> last_error_{kSbPlayerErrorMax};

  std::mutex callback_mutex_;
  std::mutex render_mutex_;
  std::deque<scoped_refptr<VideoFrame>> frames_to_draw_;
  int need_more_input_count_ = 0;
  int eos_frame_count_ = 0;
  int render_count_ = 0;
  std::function<void()> on_render_cb_;
  JobQueue job_queue_;
  FakeMediaCodecFactory* fake_factory_ = nullptr;
  int64_t video_codec_creation_delay_us_ = 0;
  int gles_context_runner_count_ = 0;
  // Punch-out decoders pass it to VideoSurface::CleanUp() on destruction.
  SbDecodeTargetGraphicsContextProvider fake_graphics_context_provider_{
      nullptr, nullptr,
      [](SbDecodeTargetGraphicsContextProvider* provider,
         SbDecodeTargetGlesContextRunnerTarget,
         void*) {
        ++*static_cast<int*>(provider->gles_context_runner_context);
      },
      &gles_context_runner_count_};
  const jni_zero::ScopedJavaGlobalRef<jstring> dummy_surface_{
      base::android::ConvertUTF8ToJavaString(AttachCurrentThread(),
                                             "dummy_surface")};
  // Must outlive |decoder_|.
  FakeVideoSurface fake_video_surface_;
  // If unset, decoders created via CreateDecoder() use the global video surface
  // via VideoSurfaceHolder, instead of |fake_video_surface_|.
  bool use_fake_video_surface_ = true;

  std::unique_ptr<MediaCodecVideoDecoder> decoder_;
};

TEST_F(MediaCodecVideoDecoderTest, InitializesCorrectly) {
  CreateDecoder();

  FakeMediaCodec* fake_codec = GetFakeVideoCodec();
  ASSERT_NE(fake_codec, nullptr);
}

TEST_F(MediaCodecVideoDecoderTest, BasicDecodingFlow) {
  CreateDecoder();

  FakeMediaCodec* fake_codec = GetFakeVideoCodec();
  ASSERT_NE(fake_codec, nullptr);

  bool error_called = false;
  std::mutex output_mutex;
  std::condition_variable output_cv;
  bool frame_received = false;
  scoped_refptr<VideoFrame> received_frame;

  // Initialize once with a callback that captures the frame
  decoder_->Initialize(
      [&](VideoDecoder::Status status, const scoped_refptr<VideoFrame>& frame) {
        if (frame && !frame->is_end_of_stream()) {
          std::lock_guard lock(output_mutex);
          frame_received = true;
          received_frame = frame;
          output_cv.notify_all();
        }
      },
      [&error_called](SbPlayerError error, const std::string& msg) {
        error_called = true;
      });

  // 1. Simulate hardware making input buffer available
  fake_codec->SimulateInputBufferAvailable(0);

  // 2. Write input data
  auto input_buffer = CreateDummyVideoInputBuffer(10000, 1024);
  decoder_->WriteInputBuffers({input_buffer});

  // 3. Wait for FakeMediaCodec to receive the queued input
  ASSERT_TRUE(fake_codec->WaitForInputQueue(1, 1000));

  auto queued_inputs = fake_codec->ConsumeQueuedInputs();
  ASSERT_EQ(queued_inputs.size(), 1U);
  EXPECT_EQ(queued_inputs[0].index, 0);
  EXPECT_EQ(queued_inputs[0].pts, 10000);
  EXPECT_EQ(queued_inputs[0].size, 1024);

  // 4. Simulate output buffer ready
  fake_codec->SimulateOutputAvailable(0, 0, 0, 10000, 1024);

  // Wait for frame callback
  std::unique_lock<std::mutex> lock(output_mutex);
  ASSERT_TRUE(
      output_cv.wait_for(lock, std::chrono::seconds(1),
                         [&frame_received]() { return frame_received; }));

  ASSERT_NE(received_frame, nullptr);
  EXPECT_EQ(received_frame->timestamp(), 10000);

  // Releasing the VideoFrame should release the output buffer back to the fake
  // codec
  received_frame = nullptr;

  ASSERT_TRUE(fake_codec->WaitForOutputReleased(1, 1000));
  auto released_outputs = fake_codec->ConsumeReleasedOutputs();
  ASSERT_EQ(released_outputs.size(), 1U);
  EXPECT_EQ(released_outputs[0].index, 0);
  EXPECT_FALSE(released_outputs[0].render);

  EXPECT_FALSE(error_called);
}

TEST_F(MediaCodecVideoDecoderTest,
       InitializeCodecWithOversizedStreamSizeUpdatesMaxVideoSize) {
  // Create stream info with 1920x1080 resolution exceeding
  // max_video_capabilities (1280x720).
  VideoStreamInfo oversized_info = kDefaultVideoStreamInfo;
  oversized_info.frame_size = {1920, 1080};

  // Initializing codec with oversized initial stream resolution should
  // dynamically update max_video_size_.
  CreateDecoder("width=1280; height=720", &oversized_info);

  FakeMediaCodec* fake_codec = GetFakeVideoCodec();
  ASSERT_NE(fake_codec, nullptr);
}

TEST_F(
    MediaCodecVideoDecoderTest,
    KeyFrameExceedingMaxVideoSizeRaisesCapabilityChangedErrorInWriteInputBuffers) {
  VideoStreamInfo initial_info = kDefaultVideoStreamInfo;
  initial_info.frame_size = {1280, 720};

  // Create decoder configured with max_video_capabilities="width=1280;
  // height=720".
  CreateDecoder("width=1280; height=720", &initial_info);

  SbPlayerError reported_error = kSbPlayerErrorDecode;
  bool error_called = false;

  decoder_->Initialize([](VideoDecoder::Status status,
                          const scoped_refptr<VideoFrame>& frame) {},
                       [&](SbPlayerError error, const std::string& msg) {
                         error_called = true;
                         reported_error = error;
                       });

  // Create a key frame stream info with 1920x1080 resolution (exceeding
  // 1280x720).
  VideoStreamInfo oversized_info = kDefaultVideoStreamInfo;
  oversized_info.frame_size = {1920, 1080};

  auto input_buffer = CreateDummyVideoInputBuffer(10000, 1024, &oversized_info,
                                                  /*is_key_frame=*/true);
  decoder_->WriteInputBuffers({input_buffer});

  EXPECT_TRUE(error_called);
  EXPECT_EQ(reported_error, kSbPlayerErrorCapabilityChanged);
}

TEST_F(MediaCodecVideoDecoderTest, BackpressureOnOutputFrame) {
  CreateDecoder();

  FakeMediaCodec* fake_codec = GetFakeVideoCodec();
  ASSERT_NE(fake_codec, nullptr);

  std::mutex local_mutex;
  std::condition_variable local_cv;
  bool output_received = false;
  VideoDecoder::Status received_status = VideoDecoder::kNeedMoreInput;

  decoder_->Initialize(
      [&](VideoDecoder::Status status, const scoped_refptr<VideoFrame>& frame) {
        std::lock_guard lock(callback_mutex_);
        if (status == VideoDecoder::kNeedMoreInput) {
          need_more_input_count_++;
        }
        if (frame) {
          received_status = status;
          std::lock_guard local_lock(local_mutex);
          output_received = true;
          local_cv.notify_all();
        }
      },
      [](SbPlayerError error, const std::string& msg) {});

  constexpr int kMaxPendingInputs = 512;

  // Write `kMaxPendingInputs + 1` buffers to fill the queue and go beyond.
  // We expect signals for the first `kMaxPendingInputs - 1` writes.
  for (int i = 0; i < kMaxPendingInputs + 1; ++i) {
    auto input_buffer = CreateDummyVideoInputBuffer(i * 1000, 1024);
    decoder_->WriteInputBuffers({input_buffer});
  }

  {
    std::lock_guard lock(callback_mutex_);
    EXPECT_EQ(need_more_input_count_, kMaxPendingInputs - 1);
  }

  // Simulate one input buffer available.
  // Decoder should process it, reducing the pending queue size to the threshold
  // (`kMaxPendingInputs`).
  fake_codec->SimulateInputBufferAvailable(0);
  ASSERT_TRUE(fake_codec->WaitForInputQueue(1, 1000));

  // Simulate output buffer ready.
  // Since the pending queue size is still at the threshold (>=
  // `kMaxPendingInputs`), the decoder should NOT signal `kNeedMoreInput` but
  // instead signal `kBufferFull`.
  fake_codec->SimulateOutputAvailable(/*index=*/0, /*flags=*/0, /*offset=*/0,
                                      /*pts=*/0, /*size=*/1024);

  // Wait for the output callback.
  std::unique_lock<std::mutex> local_lock(local_mutex);
  ASSERT_TRUE(
      local_cv.wait_for(local_lock, std::chrono::seconds(1),
                        [&output_received]() { return output_received; }));

  EXPECT_EQ(received_status, VideoDecoder::kBufferFull);
  {
    std::lock_guard lock(callback_mutex_);
    EXPECT_EQ(need_more_input_count_, kMaxPendingInputs - 1);
  }
}

TEST_F(MediaCodecVideoDecoderTest, FlushSeekSdrToHdrRebuildsCodec) {
  CreateDecoder(/*max_video_capabilities=*/"", /*initial_stream_info=*/nullptr,
                /*experimental_features=*/{},
                /*enable_flush_during_seek=*/true);
  InitializeDecoder();
  decoder_->WriteInputBuffers({CreateDummyVideoInputBuffer(0, 1024)});
  const int created = fake_factory_->video_codec_create_count();

  decoder_->Reset();
  // Reset() should flush the codec, not recreate it.
  ASSERT_EQ(fake_factory_->video_codec_create_count(), created);

  decoder_->WriteInputBuffers(
      {CreateDummyVideoInputBuffer(100'000'000, 1024, &kHdrVideoStreamInfo,
                                   /*is_key_frame=*/true)});

  EXPECT_EQ(fake_factory_->video_codec_create_count(), created + 1);
  auto color_metadata = fake_factory_->last_video_color_metadata();
  ASSERT_TRUE(color_metadata.has_value());
  EXPECT_EQ(color_metadata->transfer, kSbMediaTransferIdSmpteSt2084);
  EXPECT_FALSE(error_called_);
}

TEST_F(MediaCodecVideoDecoderTest, FlushSeekHdrToSdrRebuildsCodec) {
  CreateDecoder(/*max_video_capabilities=*/"", /*initial_stream_info=*/nullptr,
                /*experimental_features=*/{},
                /*enable_flush_during_seek=*/true);
  InitializeDecoder();
  decoder_->WriteInputBuffers(
      {CreateDummyVideoInputBuffer(0, 1024, &kHdrVideoStreamInfo,
                                   /*is_key_frame=*/true)});
  const int created = fake_factory_->video_codec_create_count();

  decoder_->Reset();
  // Reset() should flush the codec, not recreate it.
  ASSERT_EQ(fake_factory_->video_codec_create_count(), created);

  decoder_->WriteInputBuffers({CreateDummyVideoInputBuffer(
      100'000'000, 1024, /*stream_info=*/nullptr, /*is_key_frame=*/true)});

  EXPECT_EQ(fake_factory_->video_codec_create_count(), created + 1);
  EXPECT_FALSE(fake_factory_->last_video_color_metadata().has_value());
  EXPECT_FALSE(error_called_);
}

TEST_F(MediaCodecVideoDecoderTest, FlushSeekSameColorKeepsCodec) {
  CreateDecoder(/*max_video_capabilities=*/"", /*initial_stream_info=*/nullptr,
                /*experimental_features=*/{},
                /*enable_flush_during_seek=*/true);
  InitializeDecoder();
  decoder_->WriteInputBuffers({CreateDummyVideoInputBuffer(0, 1024)});
  const int created = fake_factory_->video_codec_create_count();

  decoder_->Reset();

  VideoStreamInfo larger_sdr_info = kDefaultVideoStreamInfo;
  larger_sdr_info.frame_size = {3840, 2160};
  decoder_->WriteInputBuffers({CreateDummyVideoInputBuffer(
      100'000'000, 1024, &larger_sdr_info, /*is_key_frame=*/true)});

  EXPECT_EQ(fake_factory_->video_codec_create_count(), created);
  EXPECT_FALSE(error_called_);
}

TEST_F(MediaCodecVideoDecoderTest, EndOfStreamWithoutInput) {
  CreateDecoder();

  int eos_frame_count = 0;
  VideoDecoder::Status received_status = VideoDecoder::kNeedMoreInput;
  bool eos_delivered_before_render = false;

  on_render_cb_ = [&]() {
    eos_delivered_before_render = (eos_frame_count == 1);
  };

  decoder_->Initialize(
      [&](VideoDecoder::Status status, const scoped_refptr<VideoFrame>& frame) {
        if (frame && frame->is_end_of_stream()) {
          eos_frame_count++;
          received_status = status;
        }
      },
      [](SbPlayerError error, const std::string& msg) {});

  decoder_->WriteEndOfStream();

  EXPECT_EQ(eos_frame_count, 1);
  EXPECT_EQ(received_status, VideoDecoder::kBufferFull);
  {
    std::lock_guard lock(callback_mutex_);
    EXPECT_EQ(render_count_, 1);
  }
  EXPECT_TRUE(eos_delivered_before_render);

  // A duplicate WriteEndOfStream() call should be ignored.
  decoder_->WriteEndOfStream();
  EXPECT_EQ(eos_frame_count, 1);
  {
    std::lock_guard lock(callback_mutex_);
    EXPECT_EQ(render_count_, 1);
  }
}

// Codec creation retry tests. Retries are scheduled on the job queue with
// linear backoff (mostly a 10ms base delay), so the tests pump the queue with a
// generous timeout.
constexpr int kRetryWaitTimeoutMs = 2000;

TEST_F(MediaCodecVideoDecoderTest,
       CodecCreationFailureWithRetriesDisabledFailsCreate) {
  // An unset (0) or negative retry count disables retries, even with a delay.
  for (int retry_count : {0, -1}) {
    SCOPED_TRACE(::testing::Message() << "retry_count=" << retry_count);
    auto result = TryCreateDecoder(
        /*max_video_capabilities=*/"",
        /*initial_stream_info=*/nullptr,
        CodecCreationRetryFeatures(retry_count, /*delay_ms=*/30),
        /*enable_flush_during_seek=*/false,
        /*tunnel_mode_audio_session_id=*/std::nullopt,
        /*use_android_overlay=*/true,
        /*codec_creation_failures=*/1);

    ASSERT_FALSE(result);
    // The failed decoder (and the fake factory it owns) is destroyed, so only
    // the error message can be inspected.
    EXPECT_NE(result.error().find("Simulated MediaCodec creation failure"),
              std::string::npos);
  }
  fake_factory_ = nullptr;
}

TEST_F(MediaCodecVideoDecoderTest,
       CtorCodecCreationFailureIsRetriedAndInputsAreBuffered) {
  CreateDecoderWithCodecCreationRetries(/*codec_creation_retry_count=*/3,
                                        /*codec_creation_failures=*/1);
  ASSERT_EQ(fake_factory_->video_codec_create_count(), 1);
  ASSERT_EQ(GetFakeVideoCodec(), nullptr);

  InitializeDecoder();

  // Inputs written while the retry is pending are buffered, and the decoder
  // keeps asking for more input.
  decoder_->WriteInputBuffers({CreateDummyVideoInputBuffer(0, 1024)});
  decoder_->WriteInputBuffers({CreateDummyVideoInputBuffer(33'000, 1024)});
  EXPECT_EQ(need_more_input_count(), 2);
  EXPECT_EQ(GetFakeVideoCodec(), nullptr);

  ASSERT_TRUE(PumpJobQueueUntil(
      [this] { return fake_factory_->video_codec_create_count() == 2; },
      kRetryWaitTimeoutMs));
  FakeMediaCodec* fake_codec = GetFakeVideoCodec();
  ASSERT_NE(fake_codec, nullptr);

  // The buffered inputs are handed to the newly created codec.
  auto queued_inputs = DrainQueuedInputs(fake_codec, 2);
  ASSERT_EQ(queued_inputs.size(), 2U);
  EXPECT_EQ(queued_inputs[0].pts, 0);
  EXPECT_EQ(queued_inputs[1].pts, 33'000);

  EXPECT_FALSE(error_called_);
}

TEST_F(MediaCodecVideoDecoderTest,
       CodecCreationRetriesExhaustedReportsDecodeError) {
  CreateDecoderWithCodecCreationRetries(/*codec_creation_retry_count=*/2,
                                        /*codec_creation_failures=*/10);
  InitializeDecoder();

  ASSERT_TRUE(PumpJobQueueUntil([this] { return error_called_.load(); },
                                kRetryWaitTimeoutMs));
  EXPECT_EQ(last_error_, kSbPlayerErrorDecode);
  // Initial attempt + 2 retries.
  EXPECT_EQ(fake_factory_->video_codec_create_count(), 3);
  EXPECT_EQ(GetFakeVideoCodec(), nullptr);

  // No further retries are scheduled, and the error is reported only once.
  PumpJobQueueFor(200);
  EXPECT_EQ(fake_factory_->video_codec_create_count(), 3);
  EXPECT_EQ(error_count_, 1);
}

TEST_F(MediaCodecVideoDecoderTest,
       CodecCreationRetrySettingsSetCountAndBaseDelay) {
  // 2 retries with a 30ms base delay, i.e. after 30 and 60ms.
  const auto start = std::chrono::steady_clock::now();
  CreateDecoder(/*max_video_capabilities=*/"", /*initial_stream_info=*/nullptr,
                CodecCreationRetryFeatures(2, /*delay_ms=*/30),
                /*enable_flush_during_seek=*/false,
                /*tunnel_mode_audio_session_id=*/std::nullopt,
                /*use_android_overlay=*/true,
                /*codec_creation_failures=*/10);
  InitializeDecoder();

  ASSERT_TRUE(PumpJobQueueUntil([this] { return error_called_.load(); },
                                kRetryWaitTimeoutMs));
  const auto elapsed = std::chrono::steady_clock::now() - start;

  EXPECT_EQ(last_error_, kSbPlayerErrorDecode);
  // Initial attempt + 2 retries.
  EXPECT_EQ(fake_factory_->video_codec_create_count(), 3);
  // A delay read as the wrong unit (e.g. seconds) is caught by the
  // kRetryWaitTimeoutMs bound above.
  EXPECT_GE(elapsed, std::chrono::milliseconds(30 + 60));
}

TEST_F(MediaCodecVideoDecoderTest,
       CodecCreationRetryWithoutBaseDelayRetriesWithoutWaiting) {
  // 2 retries with no base delay.
  CreateDecoder(/*max_video_capabilities=*/"", /*initial_stream_info=*/nullptr,
                CodecCreationRetryFeatures(2),
                /*enable_flush_during_seek=*/false,
                /*tunnel_mode_audio_session_id=*/std::nullopt,
                /*use_android_overlay=*/true,
                /*codec_creation_failures=*/10);
  InitializeDecoder();
  ASSERT_EQ(fake_factory_->video_codec_create_count(), 1);

  // The retries are due immediately, so running the jobs that are due
  // performs them all.
  job_queue_.RunUntilIdle();
  // Initial attempt + 2 retries.
  EXPECT_EQ(fake_factory_->video_codec_create_count(), 3);
  EXPECT_TRUE(error_called_);
  EXPECT_EQ(last_error_, kSbPlayerErrorDecode);
}

TEST_F(MediaCodecVideoDecoderTest,
       BufferedInputsAreReleasedWhenCodecCreationRetriesAreExhausted) {
  CreateDecoderWithCodecCreationRetries(/*codec_creation_retry_count=*/1,
                                        /*codec_creation_failures=*/10);
  InitializeDecoder();

  scoped_refptr<InputBuffer> input_buffer =
      CreateDummyVideoInputBuffer(0, 1024);
  decoder_->WriteInputBuffers({input_buffer});
  // The decoder holds a reference while the input is buffered for the retry.
  EXPECT_FALSE(input_buffer->HasOneRef());

  ASSERT_TRUE(PumpJobQueueUntil([this] { return error_called_.load(); },
                                kRetryWaitTimeoutMs));
  EXPECT_EQ(last_error_, kSbPlayerErrorDecode);
  // Once no codec will be created, the decoder no longer holds the input.
  EXPECT_TRUE(input_buffer->HasOneRef());
}

TEST_F(MediaCodecVideoDecoderTest,
       EndOfStreamIsForwardedAcrossMultipleCodecCreationRetries) {
  // The end of stream arrives while the first retry is pending, and the first
  // retry fails too, so it has to carry over to the second one.
  CreateDecoderWithCodecCreationRetries(/*codec_creation_retry_count=*/3,
                                        /*codec_creation_failures=*/2);
  InitializeDecoder();

  decoder_->WriteInputBuffers({CreateDummyVideoInputBuffer(0, 1024)});
  decoder_->WriteEndOfStream();

  ASSERT_TRUE(PumpJobQueueUntil(
      [this] { return fake_factory_->video_codec_create_count() == 3; },
      kRetryWaitTimeoutMs));
  FakeMediaCodec* fake_codec = GetFakeVideoCodec();
  ASSERT_NE(fake_codec, nullptr);
  ExpectSingleInputAndSingleEndOfStream(fake_codec);
  EXPECT_FALSE(error_called_);
}

TEST_F(MediaCodecVideoDecoderTest,
       FpsGatedCodecCreationRetryKeepsRequestingInput) {
  // AV1 codec creation is deferred until enough inputs arrive to estimate the
  // fps.
  ScopedForceAv1FpsCheck force_av1_fps_check;
  CreateDecoder(/*max_video_capabilities=*/"", &kAv1VideoStreamInfo,
                CodecCreationRetryFeatures(3),
                /*enable_flush_during_seek=*/false,
                /*tunnel_mode_audio_session_id=*/std::nullopt,
                /*use_android_overlay=*/true,
                /*codec_creation_failures=*/1);
  ASSERT_EQ(fake_factory_->video_codec_create_count(), 0);

  InitializeDecoder();

  // The third input triggers codec creation, which fails and schedules a
  // retry. The decoder keeps requesting input while the retry is pending.
  for (int i = 0; i < 3; ++i) {
    decoder_->WriteInputBuffers(
        {CreateDummyVideoInputBuffer(i * 33'333, 1024, &kAv1VideoStreamInfo)});
  }
  EXPECT_EQ(fake_factory_->video_codec_create_count(), 1);
  EXPECT_EQ(GetFakeVideoCodec(), nullptr);
  EXPECT_EQ(need_more_input_count(), 3);

  job_queue_.RunUntilIdle();
  EXPECT_EQ(fake_factory_->video_codec_create_count(), 2);
  EXPECT_NE(GetFakeVideoCodec(), nullptr);
  EXPECT_FALSE(error_called_);
}

TEST_F(MediaCodecVideoDecoderTest,
       FpsGatedEndOfStreamCreatesCodecAndForwardsEndOfStreamOnce) {
  ScopedForceAv1FpsCheck force_av1_fps_check;
  CreateDecoder(/*max_video_capabilities=*/"", &kAv1VideoStreamInfo);
  InitializeDecoder();

  // The end of stream arrives before enough inputs for the fps estimate, so
  // it triggers codec creation.
  decoder_->WriteInputBuffers(
      {CreateDummyVideoInputBuffer(0, 1024, &kAv1VideoStreamInfo)});
  decoder_->WriteEndOfStream();
  FakeMediaCodec* fake_codec = GetFakeVideoCodec();
  ASSERT_NE(fake_codec, nullptr);
  ExpectSingleInputAndSingleEndOfStream(fake_codec);
  EXPECT_FALSE(error_called_);
}

TEST_F(MediaCodecVideoDecoderTest,
       FpsGatedEndOfStreamDuringCodecCreationRetryIsForwardedOnce) {
  ScopedForceAv1FpsCheck force_av1_fps_check;
  CreateDecoder(/*max_video_capabilities=*/"", &kAv1VideoStreamInfo,
                CodecCreationRetryFeatures(3),
                /*enable_flush_during_seek=*/false,
                /*tunnel_mode_audio_session_id=*/std::nullopt,
                /*use_android_overlay=*/true,
                /*codec_creation_failures=*/1);
  InitializeDecoder();
  ASSERT_EQ(fake_factory_->video_codec_create_count(), 0);

  // The end of stream arrives before enough inputs for the fps estimate, so
  // it triggers codec creation, which fails and schedules a retry.
  decoder_->WriteInputBuffers(
      {CreateDummyVideoInputBuffer(0, 1024, &kAv1VideoStreamInfo)});
  decoder_->WriteEndOfStream();
  EXPECT_EQ(fake_factory_->video_codec_create_count(), 1);
  EXPECT_EQ(GetFakeVideoCodec(), nullptr);

  job_queue_.RunUntilIdle();
  EXPECT_EQ(fake_factory_->video_codec_create_count(), 2);
  FakeMediaCodec* fake_codec = GetFakeVideoCodec();
  ASSERT_NE(fake_codec, nullptr);
  ExpectSingleInputAndSingleEndOfStream(fake_codec);
  EXPECT_FALSE(error_called_);
}

TEST_F(MediaCodecVideoDecoderTest,
       CodecCreationSucceedsAfterMultipleRetriesWithoutInput) {
  CreateDecoderWithCodecCreationRetries(/*codec_creation_retry_count=*/3,
                                        /*codec_creation_failures=*/2);
  InitializeDecoder();
  ASSERT_EQ(fake_factory_->video_codec_create_count(), 1);

  // Initial attempt + 1 failed retry + 1 successful retry, all without any
  // input written, so the retries reuse the constructor's stream info.
  ASSERT_TRUE(PumpJobQueueUntil(
      [this] { return fake_factory_->video_codec_create_count() == 3; },
      kRetryWaitTimeoutMs));
  EXPECT_NE(GetFakeVideoCodec(), nullptr);
  EXPECT_FALSE(error_called_);

  // Inputs written after the codec exists go straight to it.
  GetFakeVideoCodec()->SimulateInputBufferAvailable(0);
  decoder_->WriteInputBuffers({CreateDummyVideoInputBuffer(0, 1024)});
  ASSERT_TRUE(GetFakeVideoCodec()->WaitForInputQueue(1, 1000));
  EXPECT_FALSE(error_called_);
}

TEST_F(MediaCodecVideoDecoderTest,
       EndOfStreamWithoutInputCancelsPendingCodecCreationRetry) {
  CreateDecoderWithCodecCreationRetries(/*codec_creation_retry_count=*/3,
                                        /*codec_creation_failures=*/1);

  InitializeDecoder();

  // EOS before any input ends the stream directly; no codec is needed.
  decoder_->WriteEndOfStream();
  EXPECT_EQ(eos_frame_count(), 1);

  PumpJobQueueFor(300);
  EXPECT_EQ(fake_factory_->video_codec_create_count(), 1);
  EXPECT_EQ(GetFakeVideoCodec(), nullptr);
  EXPECT_FALSE(error_called_);
}

TEST_F(MediaCodecVideoDecoderTest,
       CapabilityChangedErrorCancelsPendingCodecCreationRetry) {
  VideoStreamInfo initial_info = kDefaultVideoStreamInfo;
  initial_info.frame_size = {1280, 720};
  CreateDecoder("width=1280; height=720", &initial_info,
                CodecCreationRetryFeatures(3),
                /*enable_flush_during_seek=*/false,
                /*tunnel_mode_audio_session_id=*/std::nullopt,
                /*use_android_overlay=*/true,
                /*codec_creation_failures=*/1);
  InitializeDecoder();
  ASSERT_EQ(fake_factory_->video_codec_create_count(), 1);

  VideoStreamInfo oversized_info = kDefaultVideoStreamInfo;
  oversized_info.frame_size = {1920, 1080};
  decoder_->WriteInputBuffers({CreateDummyVideoInputBuffer(
      0, 1024, &oversized_info, /*is_key_frame=*/true)});
  ASSERT_TRUE(error_called_.load());
  EXPECT_EQ(last_error_, kSbPlayerErrorCapabilityChanged);

  // The errored decoder must not create a codec afterwards.
  job_queue_.RunUntilIdle();
  EXPECT_EQ(fake_factory_->video_codec_create_count(), 1);
  EXPECT_EQ(GetFakeVideoCodec(), nullptr);
}

TEST_F(MediaCodecVideoDecoderTest, HdrColorMetadataSurvivesCodecCreationRetry) {
  CreateDecoderWithCodecCreationRetries(/*codec_creation_retry_count=*/3,
                                        /*codec_creation_failures=*/1);
  InitializeDecoder();

  decoder_->WriteInputBuffers({CreateDummyVideoInputBuffer(
      0, 1024, &kHdrVideoStreamInfo, /*is_key_frame=*/true)});
  EXPECT_EQ(GetFakeVideoCodec(), nullptr);

  ASSERT_TRUE(PumpJobQueueUntil(
      [this] { return fake_factory_->video_codec_create_count() == 2; },
      kRetryWaitTimeoutMs));
  ASSERT_NE(GetFakeVideoCodec(), nullptr);

  auto color_metadata = fake_factory_->last_video_color_metadata();
  ASSERT_TRUE(color_metadata.has_value());
  EXPECT_EQ(color_metadata->primaries, kSbMediaPrimaryIdBt2020);
  EXPECT_EQ(color_metadata->transfer, kSbMediaTransferIdSmpteSt2084);
  EXPECT_FALSE(error_called_);
}

TEST_F(MediaCodecVideoDecoderTest,
       ResetDuringPendingCodecCreationRetryCancelsRetry) {
  CreateDecoderWithCodecCreationRetries(/*codec_creation_retry_count=*/3,
                                        /*codec_creation_failures=*/1);
  InitializeDecoder();
  decoder_->WriteInputBuffers({CreateDummyVideoInputBuffer(0, 1024)});

  decoder_->Reset();

  // The scheduled retry must not fire after Reset().
  PumpJobQueueFor(300);
  EXPECT_EQ(fake_factory_->video_codec_create_count(), 1);
  EXPECT_EQ(GetFakeVideoCodec(), nullptr);
  EXPECT_FALSE(error_called_);

  // The next input starts a new initialization episode.
  decoder_->WriteInputBuffers({CreateDummyVideoInputBuffer(0, 1024)});
  EXPECT_EQ(fake_factory_->video_codec_create_count(), 2);
  EXPECT_NE(GetFakeVideoCodec(), nullptr);
  EXPECT_FALSE(error_called_);
}

TEST_F(MediaCodecVideoDecoderTest, PostResetCodecCreationFailureIsRetried) {
  CreateDecoderWithCodecCreationRetries(/*codec_creation_retry_count=*/1,
                                        /*codec_creation_failures=*/0);
  InitializeDecoder();
  decoder_->WriteInputBuffers({CreateDummyVideoInputBuffer(0, 1024)});
  ASSERT_EQ(fake_factory_->video_codec_create_count(), 1);

  // Without flush-during-seek, Reset() tears the codec down; the next input
  // recreates it.
  decoder_->Reset();
  fake_factory_->set_video_codec_creation_failures_remaining(1);
  decoder_->WriteInputBuffers({CreateDummyVideoInputBuffer(0, 1024)});
  EXPECT_EQ(fake_factory_->video_codec_create_count(), 2);
  EXPECT_EQ(GetFakeVideoCodec(), nullptr);
  EXPECT_FALSE(error_called_);

  ASSERT_TRUE(PumpJobQueueUntil(
      [this] { return fake_factory_->video_codec_create_count() == 3; },
      kRetryWaitTimeoutMs));
  FakeMediaCodec* fake_codec = GetFakeVideoCodec();
  ASSERT_NE(fake_codec, nullptr);
  // The input that triggered the failed attempt reaches the new codec.
  auto queued_inputs = DrainQueuedInputs(fake_codec, 1);
  ASSERT_EQ(queued_inputs.size(), 1U);
  EXPECT_EQ(queued_inputs[0].pts, 0);
  EXPECT_FALSE(error_called_);
}

TEST_F(MediaCodecVideoDecoderTest,
       GlobalSurfaceIsRetainedAcrossCodecCreationRetries) {
  ScopedGlobalVideoSurface scoped_surface;
  ASSERT_TRUE(VideoSurfaceHolder::IsVideoSurfaceAvailable());
  // Render to the global video surface via VideoSurfaceHolder.
  use_fake_video_surface_ = false;

  CreateDecoder(/*max_video_capabilities=*/"", /*initial_stream_info=*/nullptr,
                CodecCreationRetryFeatures(3, /*delay_ms=*/10),
                /*enable_flush_during_seek=*/false,
                /*tunnel_mode_audio_session_id=*/std::nullopt,
                /*use_android_overlay=*/false,
                /*codec_creation_failures=*/2);
  InitializeDecoder();
  ASSERT_EQ(fake_factory_->video_codec_create_count(), 1);
  ASSERT_EQ(GetFakeVideoCodec(), nullptr);
  // The decoder remains the global surface holder while retries are pending so
  // another player cannot take it during backoff.
  EXPECT_FALSE(VideoSurfaceHolder::IsVideoSurfaceAvailable());

  ASSERT_TRUE(PumpJobQueueUntil(
      [this] { return fake_factory_->video_codec_create_count() == 3; },
      kRetryWaitTimeoutMs));
  EXPECT_NE(GetFakeVideoCodec(), nullptr);
  EXPECT_FALSE(error_called_);
  EXPECT_FALSE(VideoSurfaceHolder::IsVideoSurfaceAvailable());

  decoder_.reset();
  EXPECT_TRUE(VideoSurfaceHolder::IsVideoSurfaceAvailable());
}

TEST_F(
    MediaCodecVideoDecoderTest,
    SurfaceDestroyedDuringCodecCreationRetryCancelsSilentlyAndRefillsBudget) {
  ScopedGlobalVideoSurface scoped_surface;
  ASSERT_TRUE(VideoSurfaceHolder::IsVideoSurfaceAvailable());
  // Render to the global video surface via VideoSurfaceHolder.
  use_fake_video_surface_ = false;

  // Case 1: surface destroyed while a retry with buffered input is pending
  // cancels silently, releases the buffered input, and releases the surface.
  CreateDecoder(/*max_video_capabilities=*/"", /*initial_stream_info=*/nullptr,
                CodecCreationRetryFeatures(3, /*delay_ms=*/10),
                /*enable_flush_during_seek=*/false,
                /*tunnel_mode_audio_session_id=*/std::nullopt,
                /*use_android_overlay=*/false,
                /*codec_creation_failures=*/1);
  InitializeDecoder();
  scoped_refptr<InputBuffer> input_buffer =
      CreateDummyVideoInputBuffer(0, 1024);
  decoder_->WriteInputBuffers({input_buffer});
  EXPECT_FALSE(input_buffer->HasOneRef());
  EXPECT_FALSE(VideoSurfaceHolder::IsVideoSurfaceAvailable());

  scoped_surface.ReplaceSurface();
  EXPECT_TRUE(input_buffer->HasOneRef());
  EXPECT_TRUE(VideoSurfaceHolder::IsVideoSurfaceAvailable());

  PumpJobQueueFor(200);
  EXPECT_EQ(fake_factory_->video_codec_create_count(), 1);
  EXPECT_EQ(GetFakeVideoCodec(), nullptr);
  EXPECT_FALSE(error_called_);
  decoder_.reset();

  // Case 2: surface destroyed before the first input cancels the constructor
  // retry and refills the retry budget for the subsequent initialization.
  CreateDecoder(/*max_video_capabilities=*/"", /*initial_stream_info=*/nullptr,
                CodecCreationRetryFeatures(1),
                /*enable_flush_during_seek=*/false,
                /*tunnel_mode_audio_session_id=*/std::nullopt,
                /*use_android_overlay=*/false,
                /*codec_creation_failures=*/1);
  InitializeDecoder();
  ASSERT_EQ(fake_factory_->video_codec_create_count(), 1);
  EXPECT_FALSE(VideoSurfaceHolder::IsVideoSurfaceAvailable());

  scoped_surface.ReplaceSurface();
  job_queue_.RunUntilIdle();
  EXPECT_EQ(fake_factory_->video_codec_create_count(), 1);
  EXPECT_EQ(GetFakeVideoCodec(), nullptr);
  EXPECT_FALSE(error_called_);

  // The first input starts a fresh initialization episode with the full retry
  // budget of 1.
  fake_factory_->set_video_codec_creation_failures_remaining(1);
  decoder_->WriteInputBuffers({CreateDummyVideoInputBuffer(0, 1024)});
  EXPECT_EQ(fake_factory_->video_codec_create_count(), 2);
  EXPECT_EQ(GetFakeVideoCodec(), nullptr);
  EXPECT_FALSE(error_called_);

  job_queue_.RunUntilIdle();
  EXPECT_EQ(fake_factory_->video_codec_create_count(), 3);
  EXPECT_NE(GetFakeVideoCodec(), nullptr);
  EXPECT_FALSE(error_called_);
  decoder_.reset();
}

TEST_F(MediaCodecVideoDecoderTest,
       Av1DelayedInitSkipsSurfaceCleanupWhenGuarded) {
  ScopedForceAv1FpsCheck force_av1_fps_check;
  ScopedGlobalVideoSurface scoped_surface;
  ASSERT_TRUE(VideoSurfaceHolder::IsVideoSurfaceAvailable());
  // Clean up the global video surface via VideoSurfaceHolder, which posts a
  // task to |fake_graphics_context_provider_|.
  use_fake_video_surface_ = false;

  // Destroying an uninitialized AV1 decoder with 0 inputs should not clean up
  // the video surface when bit 0 is enabled.
  CreateDecoder(
      /*max_video_capabilities=*/"", &kAv1VideoStreamInfo,
      MakeVideoDecoderImprovementsFeatures(
          android_video_decoder_improvements::
              kGuardSurfaceResetAndCleanupByOwnership));
  ASSERT_EQ(GetFakeVideoCodec(), nullptr);
  decoder_.reset();
  EXPECT_EQ(gles_context_runner_count_, 0);

  // Destroying an AV1 decoder after fewer than 3 inputs (even when
  // `ResetForTeardown()` runs first, as in `~VideoRendererImpl()`) should also
  // skip surface cleanup because `InitializeCodec()` still has not run.
  CreateDecoder(
      /*max_video_capabilities=*/"", &kAv1VideoStreamInfo,
      MakeVideoDecoderImprovementsFeatures(
          android_video_decoder_improvements::
              kGuardSurfaceResetAndCleanupByOwnership));
  InitializeDecoder();
  decoder_->WriteInputBuffers(
      {CreateDummyVideoInputBuffer(0, 1024, &kAv1VideoStreamInfo)});
  ASSERT_EQ(GetFakeVideoCodec(), nullptr);
  decoder_->ResetForTeardown();
  decoder_.reset();
  EXPECT_EQ(gles_context_runner_count_, 0);
}

TEST_F(MediaCodecVideoDecoderTest,
       Av1DelayedInitCleansUpSurfaceWhenUnguardedOrNegativePlacebo) {
  ScopedForceAv1FpsCheck force_av1_fps_check;
  ScopedGlobalVideoSurface scoped_surface;
  ASSERT_TRUE(VideoSurfaceHolder::IsVideoSurfaceAvailable());
  // Clean up the global video surface via VideoSurfaceHolder, which posts a
  // task to |fake_graphics_context_provider_|.
  use_fake_video_surface_ = false;

  CreateDecoder(/*max_video_capabilities=*/"", &kAv1VideoStreamInfo);
  ASSERT_EQ(GetFakeVideoCodec(), nullptr);
  decoder_.reset();
  EXPECT_EQ(gles_context_runner_count_, 1);

  CreateDecoder(/*max_video_capabilities=*/"", &kAv1VideoStreamInfo,
                MakeVideoDecoderImprovementsFeatures(-1));
  ASSERT_EQ(GetFakeVideoCodec(), nullptr);
  decoder_.reset();
  EXPECT_EQ(gles_context_runner_count_, 2);
}

TEST_F(MediaCodecVideoDecoderTest,
       InitializedDecodersStillCleanUpSurfaceAfterResetForTeardownWhenGuarded) {
  ScopedForceAv1FpsCheck force_av1_fps_check;
  ScopedGlobalVideoSurface scoped_surface;
  ASSERT_TRUE(VideoSurfaceHolder::IsVideoSurfaceAvailable());
  // Clean up the global video surface via VideoSurfaceHolder, which posts a
  // task to |fake_graphics_context_provider_|.
  use_fake_video_surface_ = false;

  // Eagerly initialized H.264 playback torn down via `ResetForTeardown()`.
  CreateDecoder(
      /*max_video_capabilities=*/"", /*initial_stream_info=*/nullptr,
      MakeVideoDecoderImprovementsFeatures(
          android_video_decoder_improvements::
              kGuardSurfaceResetAndCleanupByOwnership));
  InitializeDecoder();
  ASSERT_NE(GetFakeVideoCodec(), nullptr);
  decoder_->WriteInputBuffers({CreateDummyVideoInputBuffer(0, 1024)});
  decoder_->ResetForTeardown();
  decoder_.reset();
  EXPECT_EQ(gles_context_runner_count_, 1);

  // Delayed AV1 playback once 3 inputs trigger `InitializeCodec()`, then torn
  // down via `ResetForTeardown()`.
  CreateDecoder(
      /*max_video_capabilities=*/"", &kAv1VideoStreamInfo,
      MakeVideoDecoderImprovementsFeatures(
          android_video_decoder_improvements::
              kGuardSurfaceResetAndCleanupByOwnership));
  InitializeDecoder();
  ASSERT_EQ(GetFakeVideoCodec(), nullptr);
  decoder_->WriteInputBuffers(
      {CreateDummyVideoInputBuffer(0, 1024, &kAv1VideoStreamInfo),
       CreateDummyVideoInputBuffer(33'333, 1024, &kAv1VideoStreamInfo),
       CreateDummyVideoInputBuffer(66'666, 1024, &kAv1VideoStreamInfo)});
  ASSERT_NE(GetFakeVideoCodec(), nullptr);
  decoder_->ResetForTeardown();
  decoder_.reset();
  EXPECT_EQ(gles_context_runner_count_, 2);
}

TEST_F(MediaCodecVideoDecoderTest,
       GlobalSurfaceDestroyedOrHeldByOtherDecoderSkipsCleanupWhenGuarded) {
  ScopedGlobalVideoSurface scoped_surface;
  ASSERT_TRUE(VideoSurfaceHolder::IsVideoSurfaceAvailable());

  MediaCodecVideoDecoder::StreamConfig global_surface_stream_config{
      kDefaultVideoStreamInfo,
      /*drm_system=*/kSbDrmSystemInvalid, kSbPlayerOutputModePunchOut,
      /*decode_target_graphics_context_provider=*/
      &fake_graphics_context_provider_,
      /*surface_view=*/nullptr};
  MediaCodecVideoDecoder::TunnelModeConfig tunnel_config;
  MediaCodecVideoDecoder::PipelineConfig pipeline_config;
  pipeline_config.experimental_features = MakeVideoDecoderImprovementsFeatures(
      android_video_decoder_improvements::
          kGuardSurfaceResetAndCleanupByOwnership);
  MediaCodecVideoDecoder::PlatformOptions platform_options;

  auto first_decoder = MediaCodecVideoDecoder::CreateForTesting(
      std::make_unique<FakeMediaCodecFactory>(), /*video_surface=*/nullptr,
      &job_queue_, global_surface_stream_config, tunnel_config, pipeline_config,
      platform_options);
  ASSERT_TRUE(first_decoder);
  EXPECT_FALSE(VideoSurfaceHolder::IsVideoSurfaceAvailable());

  // A second punch-out decoder failing to acquire the global surface must not
  // clear the first decoder's active surface when its failed instance is
  // destroyed.
  auto second_decoder = MediaCodecVideoDecoder::CreateForTesting(
      std::make_unique<FakeMediaCodecFactory>(), /*video_surface=*/nullptr,
      &job_queue_, global_surface_stream_config, tunnel_config, pipeline_config,
      platform_options);
  EXPECT_FALSE(second_decoder);
  EXPECT_EQ(gles_context_runner_count_, 0);

  // Replacing the global surface triggers `OnSurfaceDestroyed()` on
  // `first_decoder`; destroying `first_decoder` afterwards must not clear the
  // replacement surface.
  scoped_surface.ReplaceSurface();
  EXPECT_TRUE(VideoSurfaceHolder::IsVideoSurfaceAvailable());
  first_decoder.value().reset();
  EXPECT_EQ(gles_context_runner_count_, 0);
}

TEST_F(MediaCodecVideoDecoderTest,
       CleansUpSurfaceOnCallingThreadWhenGraphicsContextProviderIsNull) {
#if !BUILDFLAG(IS_STARBOARD)
  features::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndDisableFeature(
      features::kApplyTransactionToFrameOnSurfaceCleanup);
#endif
  ScopedGlobalVideoSurface scoped_surface;
  ASSERT_TRUE(VideoSurfaceHolder::IsVideoSurfaceAvailable());

  MediaCodecVideoDecoder::StreamConfig stream_config{
      kDefaultVideoStreamInfo,
      /*drm_system=*/kSbDrmSystemInvalid, kSbPlayerOutputModePunchOut,
      /*decode_target_graphics_context_provider=*/nullptr,
      /*surface_view=*/nullptr};
  MediaCodecVideoDecoder::TunnelModeConfig tunnel_config;
  MediaCodecVideoDecoder::PipelineConfig pipeline_config;
  MediaCodecVideoDecoder::PlatformOptions platform_options;

  auto decoder_with_fake_surface = MediaCodecVideoDecoder::CreateForTesting(
      std::make_unique<FakeMediaCodecFactory>(), &fake_video_surface_,
      &job_queue_, stream_config, tunnel_config, pipeline_config,
      platform_options);
  ASSERT_TRUE(decoder_with_fake_surface);
  decoder_with_fake_surface.value().reset();
  EXPECT_EQ(fake_video_surface_.clean_up_count(), 1);

  // Destroying a decoder using the real VideoSurfaceHolder without a graphics
  // context provider clears the video surface on the calling thread.
  auto decoder_with_global_surface = MediaCodecVideoDecoder::CreateForTesting(
      std::make_unique<FakeMediaCodecFactory>(), /*video_surface=*/nullptr,
      &job_queue_, stream_config, tunnel_config, pipeline_config,
      platform_options);
  ASSERT_TRUE(decoder_with_global_surface);
  decoder_with_global_surface.value().reset();
  EXPECT_TRUE(VideoSurfaceHolder::IsVideoSurfaceAvailable());
}

TEST_F(MediaCodecVideoDecoderTest, AndroidVideoDecoderImprovementsBitfield) {
  using android_video_decoder_improvements::
      kGuardSurfaceResetAndCleanupByOwnership;
  constexpr uint32_t kOtherImprovementBit = 1u << 1;

  EXPECT_FALSE(IsAndroidVideoDecoderImprovementEnabled(
      GetAndroidVideoDecoderImprovementsFlags(ExperimentalFeatures()),
      kGuardSurfaceResetAndCleanupByOwnership));

  EXPECT_FALSE(IsAndroidVideoDecoderImprovementEnabled(
      GetAndroidVideoDecoderImprovementsFlags(
          MakeVideoDecoderImprovementsFeatures(0)),
      kGuardSurfaceResetAndCleanupByOwnership));

  // Negative values act as disabled/placebo even though bit 0 is set in two's
  // complement representation.
  EXPECT_FALSE(IsAndroidVideoDecoderImprovementEnabled(
      GetAndroidVideoDecoderImprovementsFlags(
          MakeVideoDecoderImprovementsFeatures(-1)),
      kGuardSurfaceResetAndCleanupByOwnership));

  EXPECT_FALSE(IsAndroidVideoDecoderImprovementEnabled(
      GetAndroidVideoDecoderImprovementsFlags(
          MakeVideoDecoderImprovementsFeatures(kOtherImprovementBit)),
      kGuardSurfaceResetAndCleanupByOwnership));

  EXPECT_TRUE(IsAndroidVideoDecoderImprovementEnabled(
      GetAndroidVideoDecoderImprovementsFlags(
          MakeVideoDecoderImprovementsFeatures(
              kGuardSurfaceResetAndCleanupByOwnership)),
      kGuardSurfaceResetAndCleanupByOwnership));

  EXPECT_TRUE(IsAndroidVideoDecoderImprovementEnabled(
      GetAndroidVideoDecoderImprovementsFlags(
          MakeVideoDecoderImprovementsFeatures(
              kGuardSurfaceResetAndCleanupByOwnership | kOtherImprovementBit)),
      kGuardSurfaceResetAndCleanupByOwnership));
}

#if !BUILDFLAG(IS_STARBOARD)
TEST_F(MediaCodecVideoDecoderTest,
       SurfaceCleanupDefaultUsesCleanUpVideoSurface) {
  features::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndDisableFeature(
      features::kApplyTransactionToFrameOnSurfaceCleanup);

  CreateDecoderForVideoSurfaceView();
  InitializeDecoderWithDrawing();
  EXPECT_THAT(DecodeFrame(/*index=*/0, /*timestamp=*/10000), Optional(true));
  EXPECT_EQ(fake_video_surface_.show_with_next_frame_count(), 0);

  decoder_.reset();
  EXPECT_EQ(fake_video_surface_.clean_up_count(), 1);
  EXPECT_TRUE(fake_video_surface_.visibility_changes().empty());
  EXPECT_FALSE(error_called_);
}

TEST_F(
    MediaCodecVideoDecoderTest,
    ApplyTransactionToFrameOnSurfaceCleanupHidesOnTeardownAndShowsOnFirstDraw) {
  features::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndEnableFeature(
      features::kApplyTransactionToFrameOnSurfaceCleanup);

  CreateDecoderForVideoSurfaceView();
  InitializeDecoderWithDrawing();

  // Frame 0 is dropped without drawing: should not show the surface.
  draw_frames_.store(false);
  EXPECT_THAT(DecodeFrame(/*index=*/0, /*timestamp=*/10000), Optional(false));
  EXPECT_EQ(fake_video_surface_.show_with_next_frame_count(), 0);

  // Frame 1 is drawn: should show the surface together with it on API 34+, and
  // frame 2 should not show it a second time.
  draw_frames_.store(true);
  EXPECT_THAT(DecodeFrame(/*index=*/1, /*timestamp=*/20000), Optional(true));
  EXPECT_THAT(DecodeFrame(/*index=*/2, /*timestamp=*/30000), Optional(true));

  if (android_get_device_api_level() >= 34) {
    EXPECT_EQ(fake_video_surface_.show_with_next_frame_count(), 1);
    EXPECT_TRUE(fake_video_surface_.visibility_changes().empty());

    decoder_.reset();
    EXPECT_EQ(fake_video_surface_.clean_up_count(), 0);
    EXPECT_EQ(fake_video_surface_.visibility_changes(),
              std::vector<bool>{false});
  } else {
    EXPECT_EQ(fake_video_surface_.show_with_next_frame_count(), 0);
    decoder_.reset();
    EXPECT_EQ(fake_video_surface_.clean_up_count(), 1);
    EXPECT_TRUE(fake_video_surface_.visibility_changes().empty());
  }
  EXPECT_FALSE(error_called_);
}

TEST_F(
    MediaCodecVideoDecoderTest,
    ApplyTransactionToFrameOnSurfaceCleanupHidesOnceAcrossResetForTeardownAndDestruction) {
  if (android_get_device_api_level() < 34) {
    GTEST_SKIP() << "Requires API level 34+";
  }
  features::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndEnableFeature(
      features::kApplyTransactionToFrameOnSurfaceCleanup);

  // With enable_flush_during_seek=false, ResetForTeardown() tears down the
  // codec and releases the surface before ~MediaCodecVideoDecoder() runs.
  CreateDecoderForVideoSurfaceView(/*enable_flush_during_seek=*/false);
  InitializeDecoder();
  decoder_->WriteInputBuffers({CreateDummyVideoInputBuffer(10000, 1024)});

  decoder_->ResetForTeardown();
  EXPECT_FALSE(fake_video_surface_.held());
  EXPECT_EQ(fake_video_surface_.visibility_changes(), std::vector<bool>{false});

  decoder_.reset();
  EXPECT_EQ(fake_video_surface_.clean_up_count(), 0);
  EXPECT_EQ(fake_video_surface_.visibility_changes(), std::vector<bool>{false});
  EXPECT_FALSE(error_called_);
}

TEST_F(MediaCodecVideoDecoderTest,
       ApplyTransactionToFrameOnSurfaceCleanupHidesAfterSeekResetBeforeReinit) {
  if (android_get_device_api_level() < 34) {
    GTEST_SKIP() << "Requires API level 34+";
  }
  features::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndEnableFeature(
      features::kApplyTransactionToFrameOnSurfaceCleanup);

  CreateDecoderForVideoSurfaceView(/*enable_flush_during_seek=*/false);
  InitializeDecoderWithDrawing();
  ASSERT_THAT(DecodeFrame(/*index=*/0, /*timestamp=*/10000), Optional(true));
  EXPECT_EQ(fake_video_surface_.show_with_next_frame_count(), 1);

  // A seek with enable_flush_during_seek=false tears down the codec and
  // releases the surface. If the decoder is then destroyed before the next
  // input buffer re-initializes the codec, the surface must still be hidden
  // because a frame was drawn and the surface was not destroyed.
  decoder_->Reset();
  EXPECT_FALSE(fake_video_surface_.held());
  EXPECT_TRUE(fake_video_surface_.visibility_changes().empty());

  decoder_.reset();
  EXPECT_EQ(fake_video_surface_.clean_up_count(), 0);
  EXPECT_EQ(fake_video_surface_.visibility_changes(), std::vector<bool>{false});
  EXPECT_FALSE(error_called_);
}

TEST_F(
    MediaCodecVideoDecoderTest,
    ApplyTransactionToFrameOnSurfaceCleanupDoesNotHideAfterSurfaceDestroyed) {
  if (android_get_device_api_level() < 34) {
    GTEST_SKIP() << "Requires API level 34+";
  }
  features::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndEnableFeature(
      features::kApplyTransactionToFrameOnSurfaceCleanup);

  CreateDecoderForVideoSurfaceView();
  InitializeDecoderWithDrawing();
  ASSERT_THAT(DecodeFrame(/*index=*/0, /*timestamp=*/10000), Optional(true));
  EXPECT_EQ(fake_video_surface_.show_with_next_frame_count(), 1);

  DestroyVideoSurface();
  decoder_->ResetForTeardown();
  decoder_.reset();

  EXPECT_EQ(fake_video_surface_.clean_up_count(), 0);
  EXPECT_TRUE(fake_video_surface_.visibility_changes().empty());
  EXPECT_FALSE(error_called_);
}

TEST_F(
    MediaCodecVideoDecoderTest,
    ApplyTransactionToFrameOnSurfaceCleanupHidesSurfaceAcquiredAfterDestroy) {
  if (android_get_device_api_level() < 34) {
    GTEST_SKIP() << "Requires API level 34+";
  }
  features::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndEnableFeature(
      features::kApplyTransactionToFrameOnSurfaceCleanup);

  CreateDecoderForVideoSurfaceView();
  InitializeDecoderWithDrawing();
  ASSERT_THAT(DecodeFrame(/*index=*/0, /*timestamp=*/10000), Optional(true));
  EXPECT_EQ(fake_video_surface_.show_with_next_frame_count(), 1);

  // Simulate Android destroying the surface (e.g. on app suspend), and the
  // decoder acquiring a new surface after a seek (e.g. on app resume).
  DestroyVideoSurface();
  decoder_->Reset();
  decoder_->WriteInputBuffers({CreateDummyVideoInputBuffer(20000, 1024)});
  ASSERT_EQ(fake_factory_->video_codec_create_count(), 2);
  EXPECT_TRUE(fake_video_surface_.held());

  // The decoder holds the new surface, so it must hide it on teardown.
  decoder_.reset();
  EXPECT_EQ(fake_video_surface_.clean_up_count(), 0);
  EXPECT_EQ(fake_video_surface_.visibility_changes(), std::vector<bool>{false});
  EXPECT_FALSE(error_called_);
}

TEST_F(
    MediaCodecVideoDecoderTest,
    ApplyTransactionToFrameOnSurfaceCleanupHidesSurfaceReleasedAfterReacquiring) {
  if (android_get_device_api_level() < 34) {
    GTEST_SKIP() << "Requires API level 34+";
  }
  features::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndEnableFeature(
      features::kApplyTransactionToFrameOnSurfaceCleanup);

  CreateDecoderForVideoSurfaceView(/*enable_flush_during_seek=*/false);
  InitializeDecoderWithDrawing();
  ASSERT_THAT(DecodeFrame(/*index=*/0, /*timestamp=*/10000), Optional(true));

  // Simulate Android destroying the surface (e.g. on app suspend), and the
  // decoder rendering to a new surface after a seek (e.g. on app resume).
  DestroyVideoSurface();
  decoder_->Reset();
  ASSERT_THAT(DecodeFrame(/*index=*/0, /*timestamp=*/20000), Optional(true));
  ASSERT_EQ(fake_factory_->video_codec_create_count(), 2);

  // Another seek releases the new surface after rendering to it. The surface
  // must still be hidden on teardown, as only the previous one was destroyed.
  decoder_->Reset();
  EXPECT_FALSE(fake_video_surface_.held());
  EXPECT_TRUE(fake_video_surface_.visibility_changes().empty());

  decoder_.reset();
  EXPECT_EQ(fake_video_surface_.clean_up_count(), 0);
  EXPECT_EQ(fake_video_surface_.visibility_changes(), std::vector<bool>{false});
  EXPECT_FALSE(error_called_);
}

TEST_F(MediaCodecVideoDecoderTest,
       ApplyTransactionToFrameOnSurfaceCleanupDoesNotHideSurfaceOfOtherHolder) {
  if (android_get_device_api_level() < 34) {
    GTEST_SKIP() << "Requires API level 34+";
  }
  features::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndEnableFeature(
      features::kApplyTransactionToFrameOnSurfaceCleanup);

  CreateDecoderForVideoSurfaceView(/*enable_flush_during_seek=*/false);
  InitializeDecoderWithDrawing();
  ASSERT_THAT(DecodeFrame(/*index=*/0, /*timestamp=*/10000), Optional(true));
  EXPECT_EQ(fake_video_surface_.show_with_next_frame_count(), 1);

  // A seek with enable_flush_during_seek=false tears down the codec and
  // releases the surface. If another decoder acquires the surface before this
  // decoder is destroyed, this decoder must not hide it, as the other decoder
  // may already be rendering to it.
  decoder_->Reset();
  fake_video_surface_.set_held_by_another_holder(true);
  decoder_.reset();

  EXPECT_EQ(fake_video_surface_.clean_up_count(), 0);
  EXPECT_TRUE(fake_video_surface_.visibility_changes().empty());
  EXPECT_FALSE(error_called_);
}

TEST_F(MediaCodecVideoDecoderTest,
       ApplyTransactionToFrameOnSurfaceCleanupShowsOnFirstTunnelFrame) {
  if (android_get_device_api_level() < 34) {
    GTEST_SKIP() << "Requires API level 34+";
  }
  features::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndEnableFeature(
      features::kApplyTransactionToFrameOnSurfaceCleanup);

  CreateDecoderForVideoSurfaceView(/*enable_flush_during_seek=*/false,
                                   /*tunnel_mode_audio_session_id=*/1);
  FakeMediaCodec* fake_codec = GetFakeVideoCodec();
  ASSERT_NE(fake_codec, nullptr);

  // A previous non-tunnel playback may have hidden the surface, so it is shown
  // when the first tunnel mode frame is ready.
  fake_codec->SimulateFirstTunnelFrameReady();
  EXPECT_EQ(fake_video_surface_.visibility_changes(), std::vector<bool>{true});

  // Tunnel mode playbacks reset the surface on teardown, instead of hiding or
  // cleaning it up.
  decoder_.reset();
  EXPECT_EQ(fake_video_surface_.reset_count(), 1);
  EXPECT_EQ(fake_video_surface_.clean_up_count(), 0);
  EXPECT_EQ(fake_video_surface_.show_with_next_frame_count(), 0);
  EXPECT_EQ(fake_video_surface_.visibility_changes(), std::vector<bool>{true});
}

TEST_F(MediaCodecVideoDecoderTest,
       ApplyTransactionToFrameOnSurfaceCleanupIgnoresAndroidOverlaySurfaces) {
  features::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndEnableFeature(
      features::kApplyTransactionToFrameOnSurfaceCleanup);

  // A decoder rendering to an AndroidOverlay surface, e.g. for a secondary
  // video, must not change the visibility of VideoSurfaceView, which another
  // decoder may be rendering to. It cleans up the surface like without the
  // feature.
  CreateDecoder();
  InitializeDecoderWithDrawing();
  EXPECT_THAT(DecodeFrame(/*index=*/0, /*timestamp=*/10000), Optional(true));
  EXPECT_FALSE(fake_video_surface_.held());
  EXPECT_EQ(fake_video_surface_.show_with_next_frame_count(), 0);

  decoder_.reset();
  EXPECT_EQ(fake_video_surface_.clean_up_count(), 1);
  EXPECT_TRUE(fake_video_surface_.visibility_changes().empty());
  EXPECT_FALSE(error_called_);
}

TEST_F(MediaCodecVideoDecoderTest,
       ApplyTransactionToFrameOnSurfaceCleanupIsDisabledWithExoPlayer) {
  features::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndEnableFeature(
      features::kApplyTransactionToFrameOnSurfaceCleanup);
  // ExoPlayer doesn't show the surface again after a decoder hid it.
  scoped_feature_list.InitAndEnableFeature(features::kEnableExoPlayer);

  CreateDecoderForVideoSurfaceView();
  InitializeDecoderWithDrawing();
  EXPECT_THAT(DecodeFrame(/*index=*/0, /*timestamp=*/10000), Optional(true));
  EXPECT_EQ(fake_video_surface_.show_with_next_frame_count(), 0);

  decoder_.reset();
  EXPECT_EQ(fake_video_surface_.clean_up_count(), 1);
  EXPECT_TRUE(fake_video_surface_.visibility_changes().empty());
  EXPECT_FALSE(error_called_);
}

TEST_F(MediaCodecVideoDecoderTest,
       ClearVideoSurfaceOnCallingThreadDisabledUsesGlesContextRunner) {
  features::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndDisableFeature(
      features::kApplyTransactionToFrameOnSurfaceCleanup);
  scoped_feature_list.InitAndDisableFeature(
      features::kClearVideoSurfaceOnCallingThread);

  ScopedGlobalVideoSurface scoped_surface;
  ASSERT_TRUE(VideoSurfaceHolder::IsVideoSurfaceAvailable());
  use_fake_video_surface_ = false;

  CreateDecoderForVideoSurfaceView();
  decoder_.reset();

  EXPECT_EQ(gles_context_runner_count_, 1);
  EXPECT_TRUE(VideoSurfaceHolder::IsVideoSurfaceAvailable());
}

TEST_F(MediaCodecVideoDecoderTest,
       ClearVideoSurfaceOnCallingThreadEnabledBypassesGlesContextRunner) {
  features::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndDisableFeature(
      features::kApplyTransactionToFrameOnSurfaceCleanup);
  scoped_feature_list.InitAndEnableFeature(
      features::kClearVideoSurfaceOnCallingThread);

  ScopedGlobalVideoSurface scoped_surface;
  ASSERT_TRUE(VideoSurfaceHolder::IsVideoSurfaceAvailable());
  use_fake_video_surface_ = false;

  CreateDecoderForVideoSurfaceView();
  decoder_.reset();

  EXPECT_EQ(gles_context_runner_count_, 0);
  EXPECT_TRUE(VideoSurfaceHolder::IsVideoSurfaceAvailable());
}
#endif  // !BUILDFLAG(IS_STARBOARD)

TEST_F(MediaCodecVideoDecoderTest,
       PrerollDeadlineUnchangedWhenStartAtCodecCreationDisabled) {
  video_codec_creation_delay_us_ = 40'000;
  CreateDecoder();

  const int64_t before_us = CurrentMonotonicTime();
  const auto deadline_us = decoder_->GetPrerollDeadlineUs();
  const int64_t after_us = CurrentMonotonicTime();
  ASSERT_TRUE(deadline_us.has_value());
  EXPECT_GE(*deadline_us, before_us + 250'000);
  EXPECT_LE(*deadline_us, after_us + 250'000);
}

TEST_F(MediaCodecVideoDecoderTest, PrerollDeadlineAnchoredBeforeCodecCreation) {
  video_codec_creation_delay_us_ = 40'000;
  const int64_t before_us = CurrentMonotonicTime();
  CreateDecoder(
      /*max_video_capabilities=*/"",
      /*initial_stream_info=*/nullptr,
      ExperimentalFeatures(ExperimentalFeatures::Map{
          {std::string(kMediaStartPrerollDeadlineAtCodecCreation.key()),
           int64_t{1}}}));
  const int64_t after_us = CurrentMonotonicTime();

  const auto deadline_us = decoder_->GetPrerollDeadlineUs();
  ASSERT_TRUE(deadline_us.has_value());
  EXPECT_GE(*deadline_us, before_us + 250'000);
  EXPECT_LE(*deadline_us, after_us - 40'000 + 250'000);

  // The anchored deadline stays fixed across calls.
  usleep(30'000);
  EXPECT_EQ(decoder_->GetPrerollDeadlineUs(), deadline_us);
}

TEST_F(MediaCodecVideoDecoderTest,
       PrerollDeadlineInPastWhenCodecCreationExceedsTimeout) {
  video_codec_creation_delay_us_ = 260'000;
  CreateDecoder(
      /*max_video_capabilities=*/"",
      /*initial_stream_info=*/nullptr,
      ExperimentalFeatures(ExperimentalFeatures::Map{
          {std::string(kMediaStartPrerollDeadlineAtCodecCreation.key()),
           int64_t{1}}}));

  const auto deadline_us = decoder_->GetPrerollDeadlineUs();
  ASSERT_TRUE(deadline_us.has_value());
  EXPECT_LE(*deadline_us, CurrentMonotonicTime());
}

TEST_F(MediaCodecVideoDecoderTest,
       PrerollDeadlineRestoredAfterResetWithoutFlush) {
  video_codec_creation_delay_us_ = 40'000;
  CreateDecoder(
      /*max_video_capabilities=*/"",
      /*initial_stream_info=*/nullptr,
      ExperimentalFeatures(ExperimentalFeatures::Map{
          {std::string(kMediaStartPrerollDeadlineAtCodecCreation.key()),
           int64_t{1}}}),
      /*enable_flush_during_seek=*/false);

  const auto initial_deadline_us = decoder_->GetPrerollDeadlineUs();
  ASSERT_TRUE(initial_deadline_us.has_value());
  EXPECT_LE(*initial_deadline_us, CurrentMonotonicTime() + 250'000 - 40'000);

  InitializeDecoder();
  decoder_->WriteInputBuffers({CreateDummyVideoInputBuffer(0, 1024)});
  decoder_->Reset();

  const int64_t before_us = CurrentMonotonicTime();
  const auto reset_deadline_us = decoder_->GetPrerollDeadlineUs();
  const int64_t after_us = CurrentMonotonicTime();
  ASSERT_TRUE(reset_deadline_us.has_value());
  EXPECT_GE(*reset_deadline_us, before_us + 250'000);
  EXPECT_LE(*reset_deadline_us, after_us + 250'000);
}

TEST_F(MediaCodecVideoDecoderTest, PrerollDeadlineRestoredAfterResetWithFlush) {
  video_codec_creation_delay_us_ = 40'000;
  CreateDecoder(
      /*max_video_capabilities=*/"",
      /*initial_stream_info=*/nullptr,
      ExperimentalFeatures(ExperimentalFeatures::Map{
          {std::string(kMediaStartPrerollDeadlineAtCodecCreation.key()),
           int64_t{1}}}),
      /*enable_flush_during_seek=*/true);

  const auto initial_deadline_us = decoder_->GetPrerollDeadlineUs();
  ASSERT_TRUE(initial_deadline_us.has_value());
  EXPECT_LE(*initial_deadline_us, CurrentMonotonicTime() + 250'000 - 40'000);

  // Calling Reset() before any WriteInputBuffers() keeps
  // input_buffer_written_ == 0 on the flush path, exercising the explicit
  // reset of initial_preroll_deadline_us_.
  FakeMediaCodec* initial_codec = fake_factory_->last_created_video_codec();
  ASSERT_NE(initial_codec, nullptr);
  InitializeDecoder();
  decoder_->Reset();
  EXPECT_EQ(fake_factory_->last_created_video_codec(), initial_codec);
  EXPECT_EQ(fake_factory_->video_codec_create_count(), 1);

  const int64_t before_us = CurrentMonotonicTime();
  const auto reset_deadline_us = decoder_->GetPrerollDeadlineUs();
  const int64_t after_us = CurrentMonotonicTime();
  ASSERT_TRUE(reset_deadline_us.has_value());
  EXPECT_GE(*reset_deadline_us, before_us + 250'000);
  EXPECT_LE(*reset_deadline_us, after_us + 250'000);
}

TEST_F(MediaCodecVideoDecoderTest,
       PrerollDeadlineRestoredAfterSurfaceDestroyedBeforeFirstInput) {
  video_codec_creation_delay_us_ = 40'000;
  CreateDecoder(
      /*max_video_capabilities=*/"",
      /*initial_stream_info=*/nullptr,
      ExperimentalFeatures(ExperimentalFeatures::Map{
          {std::string(kMediaStartPrerollDeadlineAtCodecCreation.key()),
           int64_t{1}}}));

  const auto initial_deadline_us = decoder_->GetPrerollDeadlineUs();
  ASSERT_TRUE(initial_deadline_us.has_value());
  EXPECT_LE(*initial_deadline_us, CurrentMonotonicTime() + 250'000 - 40'000);

  DestroyVideoSurface();

  const int64_t before_us = CurrentMonotonicTime();
  const auto reset_deadline_us = decoder_->GetPrerollDeadlineUs();
  const int64_t after_us = CurrentMonotonicTime();
  ASSERT_TRUE(reset_deadline_us.has_value());
  EXPECT_GE(*reset_deadline_us, before_us + 250'000);
  EXPECT_LE(*reset_deadline_us, after_us + 250'000);
}

TEST_F(MediaCodecVideoDecoderTest,
       PrerollDeadlineUnchangedForDeferredAv1Creation) {
  ScopedForceAv1FpsCheck force_av1_fps_check;
  video_codec_creation_delay_us_ = 40'000;
  CreateDecoder(
      /*max_video_capabilities=*/"", &kAv1VideoStreamInfo,
      ExperimentalFeatures(ExperimentalFeatures::Map{
          {std::string(kMediaStartPrerollDeadlineAtCodecCreation.key()),
           int64_t{1}}}));

  // Constructor skipped InitializeCodec() while waiting for FPS estimation.
  const int64_t before_us = CurrentMonotonicTime();
  const auto deadline_us = decoder_->GetPrerollDeadlineUs();
  const int64_t after_us = CurrentMonotonicTime();
  ASSERT_TRUE(deadline_us.has_value());
  EXPECT_GE(*deadline_us, before_us + 250'000);
  EXPECT_LE(*deadline_us, after_us + 250'000);
}

TEST_F(MediaCodecVideoDecoderTest, PrerollDeadlineIsNulloptInTunnelMode) {
  video_codec_creation_delay_us_ = 40'000;
  CreateDecoder(
      /*max_video_capabilities=*/"",
      /*initial_stream_info=*/nullptr,
      ExperimentalFeatures(ExperimentalFeatures::Map{
          {std::string(kMediaStartPrerollDeadlineAtCodecCreation.key()),
           int64_t{1}}}),
      /*enable_flush_during_seek=*/false,
      /*tunnel_mode_audio_session_id=*/1);

  EXPECT_EQ(decoder_->GetPrerollDeadlineUs(), std::nullopt);
}

TEST_F(MediaCodecVideoDecoderTest,
       PrerollDeadlineIsNulloptAfterNonZeroInputBuffer) {
  CreateDecoder(
      /*max_video_capabilities=*/"",
      /*initial_stream_info=*/nullptr,
      ExperimentalFeatures(ExperimentalFeatures::Map{
          {std::string(kMediaStartPrerollDeadlineAtCodecCreation.key()),
           int64_t{1}}}));

  InitializeDecoder();
  decoder_->WriteInputBuffers({CreateDummyVideoInputBuffer(10'000, 1024)});

  EXPECT_EQ(decoder_->GetPrerollDeadlineUs(), std::nullopt);
}

TEST_F(MediaCodecVideoDecoderTest,
       HdrStartupInitializesColorMetadataInConstructorWhenEnabled) {
  CreateDecoder(/*max_video_capabilities=*/"", &kHdrVideoStreamInfo,
                MakeInitializeVideoCodecWithColorMetadataFeatures(true));

  EXPECT_EQ(fake_factory_->video_codec_create_count(), 1);
  auto initial_color_metadata = fake_factory_->last_video_color_metadata();
  ASSERT_TRUE(initial_color_metadata.has_value());
  EXPECT_EQ(initial_color_metadata->transfer, kSbMediaTransferIdSmpteSt2084);

  InitializeDecoder();
  decoder_->WriteInputBuffers(
      {CreateDummyVideoInputBuffer(0, 1024, &kHdrVideoStreamInfo,
                                   /*is_key_frame=*/true)});

  EXPECT_EQ(fake_factory_->video_codec_create_count(), 1);
  EXPECT_FALSE(error_called_);
}

TEST_F(MediaCodecVideoDecoderTest,
       FullRangeSdrStartupInitializesColorMetadataInConstructorWhenEnabled) {
  VideoStreamInfo full_range_info = kDefaultVideoStreamInfo;
  full_range_info.color_metadata.range = kSbMediaRangeIdFull;

  CreateDecoder(/*max_video_capabilities=*/"", &full_range_info,
                MakeInitializeVideoCodecWithColorMetadataFeatures(true));

  EXPECT_EQ(fake_factory_->video_codec_create_count(), 1);
  auto initial_color_metadata = fake_factory_->last_video_color_metadata();
  ASSERT_TRUE(initial_color_metadata.has_value());
  EXPECT_EQ(initial_color_metadata->range, kSbMediaRangeIdFull);

  InitializeDecoder();
  decoder_->WriteInputBuffers({CreateDummyVideoInputBuffer(
      0, 1024, &full_range_info, /*is_key_frame=*/true)});

  EXPECT_EQ(fake_factory_->video_codec_create_count(), 1);
  EXPECT_FALSE(error_called_);
}

TEST_F(MediaCodecVideoDecoderTest,
       HdrStartupRecreatesCodecOnFirstInputWhenDisabled) {
  const std::pair<const char*, ExperimentalFeatures> cases[] = {
      {"unset", ExperimentalFeatures()},
      {"false", MakeInitializeVideoCodecWithColorMetadataFeatures(false)},
  };
  for (const auto& [label, features] : cases) {
    SCOPED_TRACE(label);
    CreateDecoder(/*max_video_capabilities=*/"", &kHdrVideoStreamInfo,
                  features);
    EXPECT_EQ(fake_factory_->video_codec_create_count(), 1);
    EXPECT_FALSE(fake_factory_->last_video_color_metadata().has_value());

    InitializeDecoder();
    decoder_->WriteInputBuffers(
        {CreateDummyVideoInputBuffer(0, 1024, &kHdrVideoStreamInfo,
                                     /*is_key_frame=*/true)});
    EXPECT_EQ(fake_factory_->video_codec_create_count(), 2);
    ASSERT_TRUE(fake_factory_->last_video_color_metadata().has_value());
    EXPECT_FALSE(error_called_);
    decoder_.reset();
    error_called_ = false;
  }
}

TEST_F(MediaCodecVideoDecoderTest,
       InitialInputColorMetadataMismatchStillRebuildsCodecWhenEnabled) {
  const auto features = MakeInitializeVideoCodecWithColorMetadataFeatures(true);

  {
    SCOPED_TRACE("SDR StreamConfig -> HDR first input");
    CreateDecoder(/*max_video_capabilities=*/"", &kDefaultVideoStreamInfo,
                  features);
    EXPECT_EQ(fake_factory_->video_codec_create_count(), 1);
    EXPECT_FALSE(fake_factory_->last_video_color_metadata().has_value());
    InitializeDecoder();
    decoder_->WriteInputBuffers(
        {CreateDummyVideoInputBuffer(0, 1024, &kHdrVideoStreamInfo,
                                     /*is_key_frame=*/true)});
    EXPECT_EQ(fake_factory_->video_codec_create_count(), 2);
    ASSERT_TRUE(fake_factory_->last_video_color_metadata().has_value());
    EXPECT_EQ(fake_factory_->last_video_color_metadata()->transfer,
              kSbMediaTransferIdSmpteSt2084);
    EXPECT_FALSE(error_called_);
    decoder_.reset();
    error_called_ = false;
  }

  {
    SCOPED_TRACE("HDR StreamConfig -> SDR first input");
    CreateDecoder(/*max_video_capabilities=*/"", &kHdrVideoStreamInfo,
                  features);
    EXPECT_EQ(fake_factory_->video_codec_create_count(), 1);
    ASSERT_TRUE(fake_factory_->last_video_color_metadata().has_value());
    InitializeDecoder();
    decoder_->WriteInputBuffers(
        {CreateDummyVideoInputBuffer(0, 1024, &kDefaultVideoStreamInfo,
                                     /*is_key_frame=*/true)});
    EXPECT_EQ(fake_factory_->video_codec_create_count(), 2);
    EXPECT_FALSE(fake_factory_->last_video_color_metadata().has_value());
    EXPECT_FALSE(error_called_);
    decoder_.reset();
    error_called_ = false;
  }

  {
    SCOPED_TRACE("PQ HDR StreamConfig -> HLG HDR first input");
    VideoStreamInfo hlg_info = kHdrVideoStreamInfo;
    hlg_info.color_metadata.transfer = kSbMediaTransferIdAribStdB67;
    CreateDecoder(/*max_video_capabilities=*/"", &kHdrVideoStreamInfo,
                  features);
    EXPECT_EQ(fake_factory_->video_codec_create_count(), 1);
    ASSERT_TRUE(fake_factory_->last_video_color_metadata().has_value());
    EXPECT_EQ(fake_factory_->last_video_color_metadata()->transfer,
              kSbMediaTransferIdSmpteSt2084);
    InitializeDecoder();
    decoder_->WriteInputBuffers({CreateDummyVideoInputBuffer(
        0, 1024, &hlg_info, /*is_key_frame=*/true)});
    EXPECT_EQ(fake_factory_->video_codec_create_count(), 2);
    ASSERT_TRUE(fake_factory_->last_video_color_metadata().has_value());
    EXPECT_EQ(fake_factory_->last_video_color_metadata()->transfer,
              kSbMediaTransferIdAribStdB67);
    EXPECT_FALSE(error_called_);
    decoder_.reset();
    error_called_ = false;
  }
}

TEST_F(MediaCodecVideoDecoderTest,
       Av1DelayedHdrInitStillInitializesOnceWhenEnabled) {
  ScopedForceAv1FpsCheck force_av1_fps_check;
  VideoStreamInfo av1_hdr_info = kHdrVideoStreamInfo;
  av1_hdr_info.codec = kSbMediaVideoCodecAv1;

  CreateDecoder(/*max_video_capabilities=*/"", &av1_hdr_info,
                MakeInitializeVideoCodecWithColorMetadataFeatures(true));
  ASSERT_EQ(GetFakeVideoCodec(), nullptr);
  EXPECT_EQ(fake_factory_->video_codec_create_count(), 0);

  InitializeDecoder();
  decoder_->WriteInputBuffers(
      {CreateDummyVideoInputBuffer(0, 1024, &av1_hdr_info,
                                   /*is_key_frame=*/true),
       CreateDummyVideoInputBuffer(33'333, 1024, &av1_hdr_info),
       CreateDummyVideoInputBuffer(66'666, 1024, &av1_hdr_info)});

  EXPECT_EQ(fake_factory_->video_codec_create_count(), 1);
  ASSERT_TRUE(fake_factory_->last_video_color_metadata().has_value());
  EXPECT_EQ(fake_factory_->last_video_color_metadata()->transfer,
            kSbMediaTransferIdSmpteSt2084);
  EXPECT_FALSE(error_called_);
}

TEST_F(MediaCodecVideoDecoderTest,
       PendingCtorRetryUsesHdrFirstInputColorMetadataWhenEnabled) {
  ExperimentalFeatures features(ExperimentalFeatures::Map{
      {std::string(kMediaInitializeVideoCodecWithColorMetadata.key()),
       int64_t{1}},
      {std::string(kMediaVideoCodecCreationRetryCount.key()), int64_t{3}},
      {std::string(kMediaVideoCodecCreationRetryDelayMs.key()), int64_t{10}}});
  CreateDecoder(/*max_video_capabilities=*/"", &kHdrVideoStreamInfo,
                std::move(features), /*enable_flush_during_seek=*/false,
                /*tunnel_mode_audio_session_id=*/std::nullopt,
                /*use_android_overlay=*/true, /*codec_creation_failures=*/1);
  ASSERT_EQ(fake_factory_->video_codec_create_count(), 1);
  ASSERT_EQ(GetFakeVideoCodec(), nullptr);
  auto initial_color_metadata = fake_factory_->last_video_color_metadata();
  ASSERT_TRUE(initial_color_metadata.has_value());
  EXPECT_EQ(initial_color_metadata->transfer, kSbMediaTransferIdSmpteSt2084);

  InitializeDecoder();
  VideoStreamInfo hlg_info = kHdrVideoStreamInfo;
  hlg_info.color_metadata.transfer = kSbMediaTransferIdAribStdB67;
  decoder_->WriteInputBuffers(
      {CreateDummyVideoInputBuffer(0, 1024, &hlg_info, /*is_key_frame=*/true)});

  ASSERT_TRUE(PumpJobQueueUntil(
      [this] { return fake_factory_->video_codec_create_count() == 2; },
      kRetryWaitTimeoutMs));
  ASSERT_NE(GetFakeVideoCodec(), nullptr);
  auto retried_color_metadata = fake_factory_->last_video_color_metadata();
  ASSERT_TRUE(retried_color_metadata.has_value());
  EXPECT_EQ(retried_color_metadata->transfer, kSbMediaTransferIdAribStdB67);
  EXPECT_FALSE(error_called_);
}

TEST_F(MediaCodecVideoDecoderTest,
       PendingCtorRetryClearsStaleHdrMetadataOnSdrFirstInputWhenEnabled) {
  ExperimentalFeatures features(ExperimentalFeatures::Map{
      {std::string(kMediaInitializeVideoCodecWithColorMetadata.key()),
       int64_t{1}},
      {std::string(kMediaVideoCodecCreationRetryCount.key()), int64_t{3}},
      {std::string(kMediaVideoCodecCreationRetryDelayMs.key()), int64_t{10}}});
  CreateDecoder(/*max_video_capabilities=*/"", &kHdrVideoStreamInfo,
                std::move(features), /*enable_flush_during_seek=*/false,
                /*tunnel_mode_audio_session_id=*/std::nullopt,
                /*use_android_overlay=*/true, /*codec_creation_failures=*/1);
  ASSERT_EQ(fake_factory_->video_codec_create_count(), 1);
  ASSERT_EQ(GetFakeVideoCodec(), nullptr);
  auto initial_color_metadata = fake_factory_->last_video_color_metadata();
  ASSERT_TRUE(initial_color_metadata.has_value());
  EXPECT_EQ(initial_color_metadata->transfer, kSbMediaTransferIdSmpteSt2084);

  InitializeDecoder();
  decoder_->WriteInputBuffers(
      {CreateDummyVideoInputBuffer(0, 1024, &kDefaultVideoStreamInfo,
                                   /*is_key_frame=*/true)});

  ASSERT_TRUE(PumpJobQueueUntil(
      [this] { return fake_factory_->video_codec_create_count() == 2; },
      kRetryWaitTimeoutMs));
  ASSERT_NE(GetFakeVideoCodec(), nullptr);
  EXPECT_FALSE(fake_factory_->last_video_color_metadata().has_value());
  EXPECT_FALSE(error_called_);
}

TEST_F(MediaCodecVideoDecoderTest,
       PostResetHdrInputReinitializesWithColorMetadataWhenEnabled) {
  CreateDecoder(/*max_video_capabilities=*/"", &kHdrVideoStreamInfo,
                MakeInitializeVideoCodecWithColorMetadataFeatures(true),
                /*enable_flush_during_seek=*/false);
  ASSERT_EQ(fake_factory_->video_codec_create_count(), 1);

  InitializeDecoder();
  decoder_->WriteInputBuffers(
      {CreateDummyVideoInputBuffer(0, 1024, &kHdrVideoStreamInfo,
                                   /*is_key_frame=*/true)});
  ASSERT_EQ(fake_factory_->video_codec_create_count(), 1);

  decoder_->Reset();
  ASSERT_EQ(GetFakeVideoCodec(), nullptr);

  decoder_->WriteInputBuffers(
      {CreateDummyVideoInputBuffer(50'000'000, 1024, &kHdrVideoStreamInfo,
                                   /*is_key_frame=*/true)});
  EXPECT_EQ(fake_factory_->video_codec_create_count(), 2);
  auto color_metadata = fake_factory_->last_video_color_metadata();
  ASSERT_TRUE(color_metadata.has_value());
  EXPECT_EQ(color_metadata->transfer, kSbMediaTransferIdSmpteSt2084);
  EXPECT_FALSE(error_called_);
}

TEST_F(MediaCodecVideoDecoderTest,
       PlayerMetricsDecodedFramesMonotonicAcrossReset) {
  PlayerMetricsState metrics_state;
  auto factory = std::make_unique<FakeMediaCodecFactory>();
  fake_factory_ = factory.get();

  MediaCodecVideoDecoder::StreamConfig stream_config;
  stream_config.video_stream_info = kDefaultVideoStreamInfo;
  stream_config.drm_system = kSbDrmSystemInvalid;
  stream_config.output_mode = kSbPlayerOutputModePunchOut;
  stream_config.decode_target_graphics_context_provider =
      &fake_graphics_context_provider_;
  stream_config.surface_view = dummy_surface_.obj();
  stream_config.metrics_state = &metrics_state;

  MediaCodecVideoDecoder::TunnelModeConfig tunnel_config;
  MediaCodecVideoDecoder::PipelineConfig pipeline_config;
  MediaCodecVideoDecoder::PlatformOptions platform_options;

  auto result = MediaCodecVideoDecoder::CreateForTesting(
      std::move(factory), /*video_surface=*/nullptr, &job_queue_, stream_config,
      tunnel_config, pipeline_config, platform_options);
  ASSERT_TRUE(result);
  decoder_ = std::move(result.value());
  auto sink = decoder_->GetSink();
  ASSERT_NE(sink, nullptr);
  sink->SetRenderCB([](const VideoRendererSink::DrawFrameCB&) {});

  std::mutex output_mutex;
  std::condition_variable output_cv;
  int received_frames = 0;
  decoder_->Initialize(
      [&](VideoDecoder::Status /*status*/,
          const scoped_refptr<VideoFrame>& frame) {
        if (frame && !frame->is_end_of_stream()) {
          std::lock_guard lock(output_mutex);
          ++received_frames;
          output_cv.notify_all();
        }
      },
      [this](SbPlayerError /*error*/, const std::string& /*msg*/) {
        error_called_ = true;
      });

  FakeMediaCodec* fake_codec = GetFakeVideoCodec();
  ASSERT_NE(fake_codec, nullptr);
  fake_codec->SimulateInputBufferAvailable(0);
  decoder_->WriteInputBuffers({CreateDummyVideoInputBuffer(10000, 512)});
  ASSERT_TRUE(fake_codec->WaitForInputQueue(1, 1000));
  fake_codec->SimulateOutputAvailable(0, /*flags=*/0, /*offset=*/0,
                                      /*pts=*/10000, /*size=*/512);
  {
    std::unique_lock lock(output_mutex);
    ASSERT_TRUE(output_cv.wait_for(lock, std::chrono::milliseconds(1000),
                                   [&] { return received_frames == 1; }));
  }

  {
    const auto metrics = metrics_state.Read();
    EXPECT_TRUE(metrics.has_decoded_video_frames);
    EXPECT_EQ(metrics.decoded_video_frames, 1u);
  }

  // Reset() tears down and resets decoded_output_frames_ to 0, while
  // PlayerMetricsState::decoded_video_frames_ must stay strictly monotonic.
  decoder_->Reset();
  {
    const auto metrics = metrics_state.Read();
    EXPECT_TRUE(metrics.has_decoded_video_frames);
    EXPECT_EQ(metrics.decoded_video_frames, 1u);
  }

  decoder_->WriteInputBuffers({CreateDummyVideoInputBuffer(20000, 512)});
  FakeMediaCodec* recreated_codec = GetFakeVideoCodec();
  ASSERT_NE(recreated_codec, nullptr);
  recreated_codec->SimulateInputBufferAvailable(0);
  ASSERT_TRUE(recreated_codec->WaitForInputQueue(1, 1000));
  recreated_codec->SimulateOutputAvailable(0, /*flags=*/0, /*offset=*/0,
                                           /*pts=*/20000, /*size=*/512);
  {
    std::unique_lock lock(output_mutex);
    ASSERT_TRUE(output_cv.wait_for(lock, std::chrono::milliseconds(1000),
                                   [&] { return received_frames == 2; }));
  }

  {
    const auto metrics = metrics_state.Read();
    EXPECT_TRUE(metrics.has_decoded_video_frames);
    EXPECT_EQ(metrics.decoded_video_frames, 2u);
  }
  EXPECT_FALSE(error_called_);
}

TEST_F(MediaCodecVideoDecoderTest,
       PlayerMetricsPresentedFalseWhenCallbackDisabled) {
  PlayerMetricsState metrics_state;
  auto factory = std::make_unique<FakeMediaCodecFactory>();
  factory->set_frame_rendered_callback_enabled_override(false);
  factory->set_canonical_name_override("OMX.amlogic.vp9.decoder.awesome2");
  fake_factory_ = factory.get();

  MediaCodecVideoDecoder::StreamConfig stream_config;
  stream_config.video_stream_info = kDefaultVideoStreamInfo;
  stream_config.drm_system = kSbDrmSystemInvalid;
  stream_config.output_mode = kSbPlayerOutputModePunchOut;
  stream_config.decode_target_graphics_context_provider =
      &fake_graphics_context_provider_;
  stream_config.surface_view = dummy_surface_.obj();
  stream_config.metrics_state = &metrics_state;

  auto result = MediaCodecVideoDecoder::CreateForTesting(
      std::move(factory), /*video_surface=*/nullptr, &job_queue_, stream_config,
      MediaCodecVideoDecoder::TunnelModeConfig{},
      MediaCodecVideoDecoder::PipelineConfig{},
      MediaCodecVideoDecoder::PlatformOptions{});
  ASSERT_TRUE(result);
  decoder_ = std::move(result.value());

  const auto metrics = metrics_state.Read();
  EXPECT_TRUE(metrics.has_decoded_video_frames);
  EXPECT_EQ(metrics.decoded_video_frames, 0u);
  EXPECT_FALSE(metrics.has_presented_video_frames);
  EXPECT_EQ(metrics.presented_video_frames, 0u);
  EXPECT_EQ(metrics.presented_video_frames_accuracy,
            kStarboardExtensionPresentedFramesAccuracyUnknown);
}

TEST_F(MediaCodecVideoDecoderTest,
       PlayerMetricsTunnelModeLeavesDecodedNullAndTracksPresented) {
  PlayerMetricsState metrics_state;
  auto factory = std::make_unique<FakeMediaCodecFactory>();
  factory->set_frame_rendered_callback_enabled_override(true);
  factory->set_canonical_name_override("OMX.amlogic.vp9.decoder.awesome2");
  fake_factory_ = factory.get();

  MediaCodecVideoDecoder::StreamConfig stream_config;
  stream_config.video_stream_info = kDefaultVideoStreamInfo;
  stream_config.drm_system = kSbDrmSystemInvalid;
  stream_config.output_mode = kSbPlayerOutputModePunchOut;
  stream_config.decode_target_graphics_context_provider =
      &fake_graphics_context_provider_;
  stream_config.surface_view = dummy_surface_.obj();
  stream_config.metrics_state = &metrics_state;

  MediaCodecVideoDecoder::TunnelModeConfig tunnel_config;
  tunnel_config.audio_session_id = 42;

  auto result = MediaCodecVideoDecoder::CreateForTesting(
      std::move(factory), /*video_surface=*/nullptr, &job_queue_, stream_config,
      tunnel_config, MediaCodecVideoDecoder::PipelineConfig{},
      MediaCodecVideoDecoder::PlatformOptions{});
  ASSERT_TRUE(result);
  decoder_ = std::move(result.value());

  FakeMediaCodec* fake_codec = GetFakeVideoCodec();
  ASSERT_NE(fake_codec, nullptr);
  EXPECT_EQ(fake_codec->get_canonical_name_calls(), 0u);
  fake_codec->SimulateFrameRendered(1000);
  fake_codec->SimulateFrameRendered(2000);

  const auto metrics = metrics_state.Read();
  EXPECT_FALSE(metrics.has_decoded_video_frames);
  EXPECT_EQ(metrics.decoded_video_frames, 0u);
  EXPECT_TRUE(metrics.has_presented_video_frames);
  EXPECT_EQ(metrics.presented_video_frames, 2u);
  EXPECT_EQ(metrics.presented_video_frames_accuracy,
            android_get_device_api_level() >= 34
                ? kStarboardExtensionPresentedFramesAccuracyExact
                : kStarboardExtensionPresentedFramesAccuracyUnknown);
}

TEST_F(MediaCodecVideoDecoderTest,
       PlayerMetricsOnFrameRenderedSafeWithoutFrameTracker) {
  PlayerMetricsState metrics_state;
  auto factory = std::make_unique<FakeMediaCodecFactory>();
  factory->set_frame_rendered_callback_enabled_override(true);
  fake_factory_ = factory.get();

  MediaCodecVideoDecoder::StreamConfig stream_config;
  stream_config.video_stream_info = kDefaultVideoStreamInfo;
  stream_config.drm_system = kSbDrmSystemInvalid;
  stream_config.output_mode = kSbPlayerOutputModePunchOut;
  stream_config.decode_target_graphics_context_provider =
      &fake_graphics_context_provider_;
  stream_config.surface_view = dummy_surface_.obj();
  stream_config.metrics_state = &metrics_state;

  auto result = MediaCodecVideoDecoder::CreateForTesting(
      std::move(factory), /*video_surface=*/nullptr, &job_queue_, stream_config,
      MediaCodecVideoDecoder::TunnelModeConfig{},
      MediaCodecVideoDecoder::PipelineConfig{},
      MediaCodecVideoDecoder::PlatformOptions{});
  ASSERT_TRUE(result);
  decoder_ = std::move(result.value());

  FakeMediaCodec* fake_codec = GetFakeVideoCodec();
  ASSERT_NE(fake_codec, nullptr);
  // Safe even on API < 34 where video_frame_tracker_ is nullptr.
  fake_codec->SimulateFrameRendered(10000);
  fake_codec->SimulateFrameRendered(20000);

  const auto metrics = metrics_state.Read();
  EXPECT_TRUE(metrics.has_decoded_video_frames);
  EXPECT_TRUE(metrics.has_presented_video_frames);
  EXPECT_EQ(metrics.presented_video_frames, 2u);
}

TEST_F(MediaCodecVideoDecoderTest,
       PlayerMetricsDecodeToTextureLeavesPresentedFalseAndTracksDecoded) {
  // Provides a minimal headless 1x1 EGL pbuffer context so DecodeTarget::Create
  // succeeds in DecodeToTexture mode without requiring an SbWindow.
  class ScopedHeadlessEglContext {
   public:
    ScopedHeadlessEglContext() {
      display_ = eglGetDisplay(EGL_DEFAULT_DISPLAY);
      if (display_ == EGL_NO_DISPLAY ||
          !eglInitialize(display_, nullptr, nullptr)) {
        return;
      }
      constexpr EGLint kConfigAttribs[] = {
          EGL_SURFACE_TYPE,
          EGL_PBUFFER_BIT,
          EGL_RENDERABLE_TYPE,
          EGL_OPENGL_ES2_BIT,
          EGL_RED_SIZE,
          8,
          EGL_GREEN_SIZE,
          8,
          EGL_BLUE_SIZE,
          8,
          EGL_ALPHA_SIZE,
          8,
          EGL_NONE,
      };
      EGLConfig config = nullptr;
      EGLint num_configs = 0;
      if (!eglChooseConfig(display_, kConfigAttribs, &config, 1,
                           &num_configs) ||
          num_configs < 1) {
        return;
      }
      constexpr EGLint kPbufferAttribs[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1,
                                            EGL_NONE};
      surface_ = eglCreatePbufferSurface(display_, config, kPbufferAttribs);
      constexpr EGLint kContextAttribs[] = {EGL_CONTEXT_CLIENT_VERSION, 2,
                                            EGL_NONE};
      context_ =
          eglCreateContext(display_, config, EGL_NO_CONTEXT, kContextAttribs);
      provider_ = {display_, context_, &RunInGlesContext, this};
    }

    ~ScopedHeadlessEglContext() {
      if (display_ != EGL_NO_DISPLAY) {
        eglMakeCurrent(display_, EGL_NO_SURFACE, EGL_NO_SURFACE,
                       EGL_NO_CONTEXT);
        if (context_ != EGL_NO_CONTEXT) {
          eglDestroyContext(display_, context_);
        }
        if (surface_ != EGL_NO_SURFACE) {
          eglDestroySurface(display_, surface_);
        }
      }
    }

    bool IsValid() const {
      return display_ != EGL_NO_DISPLAY && surface_ != EGL_NO_SURFACE &&
             context_ != EGL_NO_CONTEXT;
    }

    SbDecodeTargetGraphicsContextProvider* provider() { return &provider_; }

   private:
    static void RunInGlesContext(
        SbDecodeTargetGraphicsContextProvider* provider,
        SbDecodeTargetGlesContextRunnerTarget target,
        void* target_context) {
      auto* self = static_cast<ScopedHeadlessEglContext*>(
          provider->gles_context_runner_context);
      std::lock_guard lock(self->mutex_);
      if (!eglMakeCurrent(self->display_, self->surface_, self->surface_,
                          self->context_)) {
        return;
      }
      target(target_context);
      eglMakeCurrent(self->display_, EGL_NO_SURFACE, EGL_NO_SURFACE,
                     EGL_NO_CONTEXT);
    }

    std::mutex mutex_;
    EGLDisplay display_ = EGL_NO_DISPLAY;
    EGLSurface surface_ = EGL_NO_SURFACE;
    EGLContext context_ = EGL_NO_CONTEXT;
    SbDecodeTargetGraphicsContextProvider provider_{};
  };

  ScopedHeadlessEglContext egl_context;
  ASSERT_TRUE(egl_context.IsValid());

  PlayerMetricsState metrics_state;
  auto factory = std::make_unique<FakeMediaCodecFactory>();
  // Even when the codec reports OnFrameRendered callback enabled (e.g. API
  // 34+), DecodeToTexture must keep has_presented_video_frames == false.
  factory->set_frame_rendered_callback_enabled_override(true);
  fake_factory_ = factory.get();

  MediaCodecVideoDecoder::StreamConfig stream_config;
  stream_config.video_stream_info = kDefaultVideoStreamInfo;
  stream_config.drm_system = kSbDrmSystemInvalid;
  stream_config.output_mode = kSbPlayerOutputModeDecodeToTexture;
  stream_config.decode_target_graphics_context_provider =
      egl_context.provider();
  stream_config.surface_view = nullptr;
  stream_config.metrics_state = &metrics_state;

  auto result = MediaCodecVideoDecoder::CreateForTesting(
      std::move(factory), /*video_surface=*/nullptr, &job_queue_, stream_config,
      MediaCodecVideoDecoder::TunnelModeConfig{},
      MediaCodecVideoDecoder::PipelineConfig{},
      MediaCodecVideoDecoder::PlatformOptions{});
  ASSERT_TRUE(result);
  decoder_ = std::move(result.value());
  auto sink = decoder_->GetSink();
  if (sink) {
    sink->SetRenderCB([](const VideoRendererSink::DrawFrameCB&) {});
  }

  std::mutex output_mutex;
  std::condition_variable output_cv;
  int received_frames = 0;
  decoder_->Initialize(
      [&](VideoDecoder::Status /*status*/,
          const scoped_refptr<VideoFrame>& frame) {
        if (frame && !frame->is_end_of_stream()) {
          std::lock_guard lock(output_mutex);
          ++received_frames;
          output_cv.notify_all();
        }
      },
      [this](SbPlayerError /*error*/, const std::string& /*msg*/) {
        error_called_ = true;
      });

  FakeMediaCodec* fake_codec = GetFakeVideoCodec();
  ASSERT_NE(fake_codec, nullptr);
  fake_codec->SimulateInputBufferAvailable(0);
  decoder_->WriteInputBuffers({CreateDummyVideoInputBuffer(10000, 512)});
  ASSERT_TRUE(fake_codec->WaitForInputQueue(1, 1000));
  fake_codec->SimulateOutputAvailable(0, /*flags=*/0, /*offset=*/0,
                                      /*pts=*/10000, /*size=*/512);
  {
    std::unique_lock lock(output_mutex);
    ASSERT_TRUE(output_cv.wait_for(lock, std::chrono::milliseconds(1000),
                                   [&] { return received_frames == 1; }));
  }

  // Even if a spurious OnFrameRendered fires in DecodeToTexture mode,
  // presentedVideoFrames must stay unlatched and zero.
  fake_codec->SimulateFrameRendered(10000);

  const auto metrics = metrics_state.Read();
  EXPECT_TRUE(metrics.has_decoded_video_frames);
  EXPECT_EQ(metrics.decoded_video_frames, 1u);
  EXPECT_FALSE(metrics.has_presented_video_frames);
  EXPECT_EQ(metrics.presented_video_frames, 0u);
  EXPECT_EQ(metrics.presented_video_frames_accuracy,
            kStarboardExtensionPresentedFramesAccuracyUnknown);
  EXPECT_FALSE(error_called_);

  // Destroy decoder before egl_context so DecodeTarget::~DecodeTarget runs
  // while the headless EGL context is still valid.
  decoder_.reset();
}

TEST_F(MediaCodecVideoDecoderTest, PlayerMetricsAccuracyClassificationRules) {
  // API >= 34 always classifies as Exact (Codec2 / Android 14+ ACodec).
  EXPECT_EQ(MediaCodecVideoDecoder::ClassifyPresentedFramesAccuracyForTesting(
                34, /*is_tunnel_mode=*/false, "c2.mtk.vp9.decoder"),
            kStarboardExtensionPresentedFramesAccuracyExact);
  EXPECT_EQ(MediaCodecVideoDecoder::ClassifyPresentedFramesAccuracyForTesting(
                34, /*is_tunnel_mode=*/true, "c2.mtk.vp9.decoder"),
            kStarboardExtensionPresentedFramesAccuracyExact);
  EXPECT_EQ(MediaCodecVideoDecoder::ClassifyPresentedFramesAccuracyForTesting(
                35, /*is_tunnel_mode=*/false, ""),
            kStarboardExtensionPresentedFramesAccuracyExact);

  // API < 34, non-tunneled, canonical name starting with "omx." (case
  // insensitive) classifies as LowerBound.
  EXPECT_EQ(
      MediaCodecVideoDecoder::ClassifyPresentedFramesAccuracyForTesting(
          30, /*is_tunnel_mode=*/false, "OMX.amlogic.vp9.decoder.awesome2"),
      kStarboardExtensionPresentedFramesAccuracyLowerBound);
  EXPECT_EQ(MediaCodecVideoDecoder::ClassifyPresentedFramesAccuracyForTesting(
                29, /*is_tunnel_mode=*/false, "omx.qcom.video.decoder.avc"),
            kStarboardExtensionPresentedFramesAccuracyLowerBound);
  EXPECT_EQ(MediaCodecVideoDecoder::ClassifyPresentedFramesAccuracyForTesting(
                28, /*is_tunnel_mode=*/false, "OmX.vendor.av1.decoder"),
            kStarboardExtensionPresentedFramesAccuracyLowerBound);

  // API < 34 Codec2, missing/malformed name, or tunnel mode stays Unknown.
  EXPECT_EQ(MediaCodecVideoDecoder::ClassifyPresentedFramesAccuracyForTesting(
                30, /*is_tunnel_mode=*/false, "c2.android.vp9.decoder"),
            kStarboardExtensionPresentedFramesAccuracyUnknown);
  EXPECT_EQ(MediaCodecVideoDecoder::ClassifyPresentedFramesAccuracyForTesting(
                30, /*is_tunnel_mode=*/false, ""),
            kStarboardExtensionPresentedFramesAccuracyUnknown);
  EXPECT_EQ(MediaCodecVideoDecoder::ClassifyPresentedFramesAccuracyForTesting(
                30, /*is_tunnel_mode=*/false, "omx"),
            kStarboardExtensionPresentedFramesAccuracyUnknown);
  EXPECT_EQ(
      MediaCodecVideoDecoder::ClassifyPresentedFramesAccuracyForTesting(
          30, /*is_tunnel_mode=*/true, "OMX.amlogic.vp9.decoder.awesome2"),
      kStarboardExtensionPresentedFramesAccuracyUnknown);
}

TEST_F(MediaCodecVideoDecoderTest,
       PlayerMetricsAccuracyOnCodecRecreationClassification) {
  using Recreation = MediaCodecVideoDecoder::PresentedFramesAccuracyRecreation;
  constexpr uint8_t kUnknown =
      kStarboardExtensionPresentedFramesAccuracyUnknown;
  constexpr uint8_t kLowerBound =
      kStarboardExtensionPresentedFramesAccuracyLowerBound;
  EXPECT_EQ(MediaCodecVideoDecoder::ClassifyAccuracyOnCodecRecreation(
                kLowerBound, kUnknown),
            Recreation::kLowerBoundThenUnknown);
  EXPECT_EQ(MediaCodecVideoDecoder::ClassifyAccuracyOnCodecRecreation(
                kUnknown, kLowerBound),
            Recreation::kUnknownThenLowerBound);
  EXPECT_EQ(MediaCodecVideoDecoder::ClassifyAccuracyOnCodecRecreation(
                kLowerBound, kLowerBound),
            Recreation::kSame);
  EXPECT_EQ(MediaCodecVideoDecoder::ClassifyAccuracyOnCodecRecreation(kUnknown,
                                                                      kUnknown),
            Recreation::kSame);
}

TEST_F(MediaCodecVideoDecoderTest,
       PlayerMetricsStateAccuracyLatchAndPublishInvariant) {
  PlayerMetricsState metrics_state;

  // Before has_presented is true, Read() must report Unknown regardless of
  // accuracy stored ahead of publication.
  metrics_state.SetPresentedFramesAccuracy(
      kStarboardExtensionPresentedFramesAccuracyExact);
  {
    const auto metrics = metrics_state.Read();
    EXPECT_FALSE(metrics.has_presented_video_frames);
    EXPECT_EQ(metrics.presented_video_frames_accuracy,
              kStarboardExtensionPresentedFramesAccuracyUnknown);
  }

  // Publishing has_presented exposes the previously stored Exact accuracy.
  metrics_state.SetHasPresentedVideoFrames(true);
  {
    const auto metrics = metrics_state.Read();
    EXPECT_TRUE(metrics.has_presented_video_frames);
    EXPECT_EQ(metrics.presented_video_frames_accuracy,
              kStarboardExtensionPresentedFramesAccuracyExact);
  }

  // LowerBound latches monotonically and cannot be downgraded back to Exact or
  // Unknown.
  metrics_state.SetPresentedFramesAccuracy(
      kStarboardExtensionPresentedFramesAccuracyUnknown);
  {
    const auto metrics = metrics_state.Read();
    EXPECT_EQ(metrics.presented_video_frames_accuracy,
              kStarboardExtensionPresentedFramesAccuracyExact);
  }

  // Out-of-range values (> kMaxPresentedFramesAccuracy) must be rejected so
  // they cannot poison the monotonic CAS latch.
  metrics_state.SetPresentedFramesAccuracy(
      PlayerMetricsState::kMaxPresentedFramesAccuracy + 1);
  metrics_state.SetPresentedFramesAccuracy(255);
  {
    const auto metrics = metrics_state.Read();
    EXPECT_EQ(metrics.presented_video_frames_accuracy,
              kStarboardExtensionPresentedFramesAccuracyExact);
  }

  metrics_state.SetPresentedFramesAccuracy(
      kStarboardExtensionPresentedFramesAccuracyLowerBound);
  {
    const auto metrics = metrics_state.Read();
    EXPECT_EQ(metrics.presented_video_frames_accuracy,
              kStarboardExtensionPresentedFramesAccuracyLowerBound);
  }

  metrics_state.SetPresentedFramesAccuracy(
      kStarboardExtensionPresentedFramesAccuracyExact);
  metrics_state.SetPresentedFramesAccuracy(
      kStarboardExtensionPresentedFramesAccuracyUnknown);
  metrics_state.SetPresentedFramesAccuracy(
      PlayerMetricsState::kMaxPresentedFramesAccuracy + 1);
  {
    const auto metrics = metrics_state.Read();
    EXPECT_EQ(metrics.presented_video_frames_accuracy,
              kStarboardExtensionPresentedFramesAccuracyLowerBound);
  }
}

TEST_F(MediaCodecVideoDecoderTest,
       PlayerMetricsAccuracyClassificationAndLatchAcrossReset) {
  const bool is_api_34_plus = android_get_device_api_level() >= 34;

  // 1. Missing canonical name leaves Unknown on API < 34 (Exact on API >= 34).
  {
    PlayerMetricsState metrics_state;
    auto factory = std::make_unique<FakeMediaCodecFactory>();
    factory->set_frame_rendered_callback_enabled_override(true);
    factory->set_canonical_name_override("");
    fake_factory_ = factory.get();

    MediaCodecVideoDecoder::StreamConfig stream_config;
    stream_config.video_stream_info = kDefaultVideoStreamInfo;
    stream_config.drm_system = kSbDrmSystemInvalid;
    stream_config.output_mode = kSbPlayerOutputModePunchOut;
    stream_config.decode_target_graphics_context_provider =
        &fake_graphics_context_provider_;
    stream_config.surface_view = dummy_surface_.obj();
    stream_config.metrics_state = &metrics_state;

    auto result = MediaCodecVideoDecoder::CreateForTesting(
        std::move(factory), /*video_surface=*/nullptr, &job_queue_,
        stream_config, MediaCodecVideoDecoder::TunnelModeConfig{},
        MediaCodecVideoDecoder::PipelineConfig{},
        MediaCodecVideoDecoder::PlatformOptions{});
    ASSERT_TRUE(result);
    decoder_ = std::move(result.value());

    const auto metrics = metrics_state.Read();
    EXPECT_TRUE(metrics.has_presented_video_frames);
    EXPECT_EQ(metrics.presented_video_frames_accuracy,
              is_api_34_plus
                  ? kStarboardExtensionPresentedFramesAccuracyExact
                  : kStarboardExtensionPresentedFramesAccuracyUnknown);
    decoder_.reset();
  }

  // 2. With the pre-API-34 counter on, an OMX canonical name sets LowerBound on
  // API < 34 (Exact on API >= 34) and never downgrades across Reset() + codec
  // recreation to a c2.* codec. On API < 34, the recreation histogram records
  // kSame, kLowerBoundThenUnknown, and kUnknownThenLowerBound accurately.
  {
    constexpr char kHistogramName[] =
        "Cobalt.Media.PlayerMetrics.PreApi34AccuracyOnCodecRecreation";
    using Recreation =
        MediaCodecVideoDecoder::PresentedFramesAccuracyRecreation;
    base::HistogramTester histogram_tester;

    PlayerMetricsState metrics_state;
    auto factory = std::make_unique<FakeMediaCodecFactory>();
    factory->set_frame_rendered_callback_enabled_override(true);
    factory->set_canonical_name_override("OMX.amlogic.vp9.decoder.awesome2");
    fake_factory_ = factory.get();

    MediaCodecVideoDecoder::StreamConfig stream_config;
    stream_config.video_stream_info = kDefaultVideoStreamInfo;
    stream_config.drm_system = kSbDrmSystemInvalid;
    stream_config.output_mode = kSbPlayerOutputModePunchOut;
    stream_config.decode_target_graphics_context_provider =
        &fake_graphics_context_provider_;
    stream_config.surface_view = dummy_surface_.obj();
    stream_config.metrics_state = &metrics_state;

    MediaCodecVideoDecoder::PipelineConfig pipeline_config;
    pipeline_config.enable_batched_frame_rendered_counter = true;

    auto result = MediaCodecVideoDecoder::CreateForTesting(
        std::move(factory), /*video_surface=*/nullptr, &job_queue_,
        stream_config, MediaCodecVideoDecoder::TunnelModeConfig{},
        pipeline_config, MediaCodecVideoDecoder::PlatformOptions{});
    ASSERT_TRUE(result);
    decoder_ = std::move(result.value());
    InitializeDecoder();

    {
      const auto metrics = metrics_state.Read();
      EXPECT_TRUE(metrics.has_presented_video_frames);
      const uint8_t expected_initial =
          is_api_34_plus ? kStarboardExtensionPresentedFramesAccuracyExact
                         : kStarboardExtensionPresentedFramesAccuracyLowerBound;
      EXPECT_EQ(metrics.presented_video_frames_accuracy, expected_initial);
    }
    // First codec of a decoder is not a recreation.
    histogram_tester.ExpectTotalCount(kHistogramName, 0);

    // Same framework recreation: OMX.* -> OMX.*.
    decoder_->Reset();
    decoder_->WriteInputBuffers({CreateDummyVideoInputBuffer(5000, 512)});
    EXPECT_GE(fake_factory_->video_codec_create_count(), 2);

    // Latch LowerBound explicitly too so even on API >= 34 we verify Reset() +
    // c2.* codec re-creation cannot downgrade LowerBound -> Exact.
    metrics_state.SetPresentedFramesAccuracy(
        kStarboardExtensionPresentedFramesAccuracyLowerBound);

    // OMX.* -> c2.* recreation.
    fake_factory_->set_canonical_name_override("c2.android.vp9.decoder");
    decoder_->Reset();
    decoder_->WriteInputBuffers({CreateDummyVideoInputBuffer(10000, 512)});
    EXPECT_GE(fake_factory_->video_codec_create_count(), 3);

    {
      const auto metrics = metrics_state.Read();
      EXPECT_TRUE(metrics.has_presented_video_frames);
      EXPECT_EQ(metrics.presented_video_frames_accuracy,
                kStarboardExtensionPresentedFramesAccuracyLowerBound);
    }
    decoder_.reset();

    // Reverse transition on a fresh decoder: c2.* -> OMX.*.
    auto factory2 = std::make_unique<FakeMediaCodecFactory>();
    factory2->set_frame_rendered_callback_enabled_override(true);
    factory2->set_canonical_name_override("c2.android.vp9.decoder");
    fake_factory_ = factory2.get();
    PlayerMetricsState metrics_state2;
    stream_config.metrics_state = &metrics_state2;

    auto result2 = MediaCodecVideoDecoder::CreateForTesting(
        std::move(factory2), /*video_surface=*/nullptr, &job_queue_,
        stream_config, MediaCodecVideoDecoder::TunnelModeConfig{},
        pipeline_config, MediaCodecVideoDecoder::PlatformOptions{});
    ASSERT_TRUE(result2);
    decoder_ = std::move(result2.value());
    InitializeDecoder();
    fake_factory_->set_canonical_name_override(
        "OMX.amlogic.vp9.decoder.awesome2");
    decoder_->Reset();
    decoder_->WriteInputBuffers({CreateDummyVideoInputBuffer(15000, 512)});
    decoder_.reset();

    if (is_api_34_plus) {
      histogram_tester.ExpectTotalCount(kHistogramName, 0);
    } else {
      histogram_tester.ExpectBucketCount(kHistogramName, Recreation::kSame, 1);
      histogram_tester.ExpectBucketCount(kHistogramName,
                                         Recreation::kLowerBoundThenUnknown, 1);
      histogram_tester.ExpectBucketCount(kHistogramName,
                                         Recreation::kUnknownThenLowerBound, 1);
      histogram_tester.ExpectTotalCount(kHistogramName, 3);
    }
  }
}

TEST_F(MediaCodecVideoDecoderTest,
       PlayerMetricsDecodedCapabilityLatchesOnlyAfterCodecCreation) {
  ScopedForceAv1FpsCheck force_av1_fps_check;
  PlayerMetricsState metrics_state;
  auto factory = std::make_unique<FakeMediaCodecFactory>();
  fake_factory_ = factory.get();

  MediaCodecVideoDecoder::StreamConfig stream_config;
  stream_config.video_stream_info = kAv1VideoStreamInfo;
  stream_config.drm_system = kSbDrmSystemInvalid;
  stream_config.output_mode = kSbPlayerOutputModePunchOut;
  stream_config.decode_target_graphics_context_provider =
      &fake_graphics_context_provider_;
  stream_config.surface_view = dummy_surface_.obj();
  stream_config.metrics_state = &metrics_state;

  auto result = MediaCodecVideoDecoder::CreateForTesting(
      std::move(factory), /*video_surface=*/nullptr, &job_queue_, stream_config,
      MediaCodecVideoDecoder::TunnelModeConfig{},
      MediaCodecVideoDecoder::PipelineConfig{},
      MediaCodecVideoDecoder::PlatformOptions{});
  ASSERT_TRUE(result);
  decoder_ = std::move(result.value());
  auto sink = decoder_->GetSink();
  ASSERT_NE(sink, nullptr);
  sink->SetRenderCB([](const VideoRendererSink::DrawFrameCB&) {});
  InitializeDecoder();

  // Delayed AV1 init: no codec exists yet, so decodedVideoFrames stays null
  // rather than reporting 0.
  ASSERT_EQ(GetFakeVideoCodec(), nullptr);
  EXPECT_FALSE(metrics_state.Read().has_decoded_video_frames);

  decoder_->WriteInputBuffers(
      {CreateDummyVideoInputBuffer(0, 1024, &kAv1VideoStreamInfo),
       CreateDummyVideoInputBuffer(33'333, 1024, &kAv1VideoStreamInfo),
       CreateDummyVideoInputBuffer(66'666, 1024, &kAv1VideoStreamInfo)});
  ASSERT_NE(GetFakeVideoCodec(), nullptr);
  {
    const auto metrics = metrics_state.Read();
    EXPECT_TRUE(metrics.has_decoded_video_frames);
    EXPECT_EQ(metrics.decoded_video_frames, 0u);
  }

  decoder_->ResetForTeardown();
  decoder_.reset();
}

TEST_F(MediaCodecVideoDecoderTest,
       PlayerMetricsNullMetricsStateSkipsCodecQueriesAndFrameCounting) {
  auto factory = std::make_unique<FakeMediaCodecFactory>();
  factory->set_frame_rendered_callback_enabled_override(true);
  factory->set_canonical_name_override("OMX.amlogic.vp9.decoder.awesome2");
  fake_factory_ = factory.get();

  MediaCodecVideoDecoder::StreamConfig stream_config;
  stream_config.video_stream_info = kDefaultVideoStreamInfo;
  stream_config.drm_system = kSbDrmSystemInvalid;
  stream_config.output_mode = kSbPlayerOutputModePunchOut;
  stream_config.decode_target_graphics_context_provider =
      &fake_graphics_context_provider_;
  stream_config.surface_view = dummy_surface_.obj();
  stream_config.metrics_state = nullptr;

  auto result = MediaCodecVideoDecoder::CreateForTesting(
      std::move(factory), /*video_surface=*/nullptr, &job_queue_, stream_config,
      MediaCodecVideoDecoder::TunnelModeConfig{},
      MediaCodecVideoDecoder::PipelineConfig{},
      MediaCodecVideoDecoder::PlatformOptions{});
  ASSERT_TRUE(result);
  decoder_ = std::move(result.value());
  auto sink = decoder_->GetSink();
  ASSERT_NE(sink, nullptr);
  sink->SetRenderCB([](const VideoRendererSink::DrawFrameCB&) {});

  FakeMediaCodec* fake_codec = GetFakeVideoCodec();
  ASSERT_NE(fake_codec, nullptr);
  auto options = fake_factory_->last_video_platform_options();
  ASSERT_TRUE(options.has_value());
  EXPECT_NE(options->frame_rendered_callback_mode,
            FrameRenderedCallbackMode::kCounterOnly);
  EXPECT_EQ(fake_codec->is_frame_rendered_callback_enabled_calls(), 0u);
  EXPECT_EQ(fake_codec->get_canonical_name_calls(), 0u);

  std::mutex output_mutex;
  std::condition_variable output_cv;
  int received_frames = 0;
  decoder_->Initialize(
      [&](VideoDecoder::Status /*status*/,
          const scoped_refptr<VideoFrame>& frame) {
        if (frame && !frame->is_end_of_stream()) {
          std::lock_guard lock(output_mutex);
          ++received_frames;
          output_cv.notify_all();
        }
      },
      [this](SbPlayerError /*error*/, const std::string& /*msg*/) {
        error_called_ = true;
      });

  fake_codec->SimulateInputBufferAvailable(0);
  decoder_->WriteInputBuffers({CreateDummyVideoInputBuffer(10000, 512)});
  ASSERT_TRUE(fake_codec->WaitForInputQueue(1, 1000));
  fake_codec->SimulateOutputAvailable(0, /*flags=*/0, /*offset=*/0,
                                      /*pts=*/10000, /*size=*/512);
  {
    std::unique_lock lock(output_mutex);
    ASSERT_TRUE(output_cv.wait_for(lock, std::chrono::milliseconds(1000),
                                   [&] { return received_frames == 1; }));
  }

  fake_codec->SimulateFrameRendered(10000);
  fake_codec->SimulateFramesPresented(5);
  EXPECT_EQ(fake_codec->is_frame_rendered_callback_enabled_calls(), 0u);
  EXPECT_EQ(fake_codec->get_canonical_name_calls(), 0u);
  EXPECT_FALSE(error_called_);
}

TEST_F(MediaCodecVideoDecoderTest,
       PlayerMetricsCounterOnlyAndCanonicalNameGatedToPreApi34) {
  auto counter_only_for = [this](PlayerMetricsState* metrics_state,
                                 bool enable_batched_counter) {
    auto factory = std::make_unique<FakeMediaCodecFactory>();
    factory->set_canonical_name_override("OMX.amlogic.vp9.decoder.awesome2");
    fake_factory_ = factory.get();

    MediaCodecVideoDecoder::StreamConfig stream_config;
    stream_config.video_stream_info = kDefaultVideoStreamInfo;
    stream_config.drm_system = kSbDrmSystemInvalid;
    stream_config.output_mode = kSbPlayerOutputModePunchOut;
    stream_config.decode_target_graphics_context_provider =
        &fake_graphics_context_provider_;
    stream_config.surface_view = dummy_surface_.obj();
    stream_config.metrics_state = metrics_state;

    MediaCodecVideoDecoder::PipelineConfig pipeline_config;
    pipeline_config.enable_batched_frame_rendered_counter =
        enable_batched_counter;

    auto result = MediaCodecVideoDecoder::CreateForTesting(
        std::move(factory), /*video_surface=*/nullptr, &job_queue_,
        stream_config, MediaCodecVideoDecoder::TunnelModeConfig{},
        pipeline_config, MediaCodecVideoDecoder::PlatformOptions{});
    EXPECT_TRUE(result);
    if (!result) {
      return false;
    }
    decoder_ = std::move(result.value());
    auto options = fake_factory_->last_video_platform_options();
    EXPECT_TRUE(options.has_value());
    const bool enabled =
        options.has_value() && options->frame_rendered_callback_mode ==
                                   FrameRenderedCallbackMode::kCounterOnly;
    FakeMediaCodec* fake_codec = GetFakeVideoCodec();
    EXPECT_NE(fake_codec, nullptr);
    if (fake_codec) {
      EXPECT_EQ(fake_codec->get_canonical_name_calls(), enabled ? 1u : 0u);
    }
    decoder_.reset();
    return enabled;
  };

  PlayerMetricsState metrics_state;
  // Master flag off (no metrics state): never enabled.
  EXPECT_FALSE(counter_only_for(nullptr, /*enable_batched_counter=*/true));
  // Master flag on, batched counter off: never enabled.
  EXPECT_FALSE(
      counter_only_for(&metrics_state, /*enable_batched_counter=*/false));
  // Both flags on: enabled only when VideoFrameTracker is inactive (API < 34).
  EXPECT_EQ(counter_only_for(&metrics_state, /*enable_batched_counter=*/true),
            android_get_device_api_level() < 34);
}

TEST_F(MediaCodecVideoDecoderTest,
       PlayerMetricsFeatureFlagDefaultsOffAndToggles) {
  EXPECT_STREQ(features::kEnablePlayerMetricsFrameCounters.name,
               "EnablePlayerMetricsFrameCounters");
  EXPECT_FALSE(features::kEnablePlayerMetricsFrameCounters.is_enabled);
  EXPECT_FALSE(features::FeatureList::IsEnabled(
      features::kEnablePlayerMetricsFrameCounters));

  {
    features::ScopedFeatureList scoped_feature_list;
    scoped_feature_list.InitAndEnableFeature(
        features::kEnablePlayerMetricsFrameCounters);
    EXPECT_TRUE(features::FeatureList::IsEnabled(
        features::kEnablePlayerMetricsFrameCounters));
  }

  EXPECT_FALSE(features::FeatureList::IsEnabled(
      features::kEnablePlayerMetricsFrameCounters));
}

TEST_F(MediaCodecVideoDecoderTest,
       PlayerMetricsBatchedCounterFeatureFlagDefaultsOffAndToggles) {
  EXPECT_STREQ(features::kEnableBatchedFrameRenderedCounter.name,
               "EnableBatchedFrameRenderedCounter");
  EXPECT_FALSE(features::kEnableBatchedFrameRenderedCounter.is_enabled);
  EXPECT_FALSE(features::FeatureList::IsEnabled(
      features::kEnableBatchedFrameRenderedCounter));

  {
    features::ScopedFeatureList scoped_feature_list;
    scoped_feature_list.InitAndEnableFeature(
        features::kEnableBatchedFrameRenderedCounter);
    EXPECT_TRUE(features::FeatureList::IsEnabled(
        features::kEnableBatchedFrameRenderedCounter));
    // Master flag remains false unless explicitly enabled.
    EXPECT_FALSE(features::FeatureList::IsEnabled(
        features::kEnablePlayerMetricsFrameCounters));
  }

  EXPECT_FALSE(features::FeatureList::IsEnabled(
      features::kEnableBatchedFrameRenderedCounter));
}

TEST_F(MediaCodecVideoDecoderTest,
       PlayerMetricsBatchedCounterFlagEnablesFramesPresentedDeltaPush) {
  PlayerMetricsState metrics_state;
  base::HistogramTester histogram_tester;
  auto factory = std::make_unique<FakeMediaCodecFactory>();
  factory->set_canonical_name_override("OMX.amlogic.vp9.decoder.awesome2");
  fake_factory_ = factory.get();

  MediaCodecVideoDecoder::StreamConfig stream_config;
  stream_config.video_stream_info = kDefaultVideoStreamInfo;
  stream_config.drm_system = kSbDrmSystemInvalid;
  stream_config.output_mode = kSbPlayerOutputModePunchOut;
  stream_config.decode_target_graphics_context_provider =
      &fake_graphics_context_provider_;
  stream_config.surface_view = dummy_surface_.obj();
  stream_config.metrics_state = &metrics_state;

  MediaCodecVideoDecoder::PipelineConfig pipeline_config;
  pipeline_config.enable_batched_frame_rendered_counter = true;

  auto result = MediaCodecVideoDecoder::CreateForTesting(
      std::move(factory), /*video_surface=*/nullptr, &job_queue_, stream_config,
      MediaCodecVideoDecoder::TunnelModeConfig{}, pipeline_config,
      MediaCodecVideoDecoder::PlatformOptions{});
  ASSERT_TRUE(result);
  decoder_ = std::move(result.value());

  FakeMediaCodec* fake_codec = GetFakeVideoCodec();
  ASSERT_NE(fake_codec, nullptr);
  auto options = fake_factory_->last_video_platform_options();
  ASSERT_TRUE(options.has_value());
  EXPECT_EQ(options->frame_rendered_callback_mode,
            android_get_device_api_level() >= 34
                ? FrameRenderedCallbackMode::kFull
                : FrameRenderedCallbackMode::kCounterOnly);
  // Canonical name is queried on-demand only on pre-API-34 non-tunnel codecs.
  EXPECT_EQ(fake_codec->get_canonical_name_calls(),
            android_get_device_api_level() >= 34 ? 0u : 1u);

  // Batch delta push from pre-API-34 CobaltFrameRendered thread accumulates
  // monotonically in PlayerMetricsState, and OMX canonical name classifies as
  // LowerBound on pre-API-34 (Exact on API 34+).
  fake_codec->SimulateFramesPresented(1);
  fake_codec->SimulateFramesPresented(14);
  fake_codec->SimulateFramesPresented(6);

  {
    const auto metrics = metrics_state.Read();
    EXPECT_TRUE(metrics.has_decoded_video_frames);
    EXPECT_TRUE(metrics.has_presented_video_frames);
    EXPECT_EQ(metrics.presented_video_frames, 21u);
    EXPECT_EQ(metrics.presented_video_frames_accuracy,
              android_get_device_api_level() >= 34
                  ? kStarboardExtensionPresentedFramesAccuracyExact
                  : kStarboardExtensionPresentedFramesAccuracyLowerBound);
  }
  // The first codec of a playback is not a recreation, so nothing is recorded.
  histogram_tester.ExpectTotalCount(
      "Cobalt.Media.PlayerMetrics.PreApi34AccuracyOnCodecRecreation", 0);
}

TEST_F(MediaCodecVideoDecoderTest,
       PlayerMetricsBatchedCounterFlagOffLeavesCounterOnlyDisabled) {
  PlayerMetricsState metrics_state;
  auto factory = std::make_unique<FakeMediaCodecFactory>();
  factory->set_canonical_name_override("OMX.amlogic.vp9.decoder.awesome2");
  fake_factory_ = factory.get();

  MediaCodecVideoDecoder::StreamConfig stream_config;
  stream_config.video_stream_info = kDefaultVideoStreamInfo;
  stream_config.drm_system = kSbDrmSystemInvalid;
  stream_config.output_mode = kSbPlayerOutputModePunchOut;
  stream_config.decode_target_graphics_context_provider =
      &fake_graphics_context_provider_;
  stream_config.surface_view = dummy_surface_.obj();
  stream_config.metrics_state = &metrics_state;

  MediaCodecVideoDecoder::PipelineConfig pipeline_config;
  pipeline_config.enable_batched_frame_rendered_counter = false;

  auto result = MediaCodecVideoDecoder::CreateForTesting(
      std::move(factory), /*video_surface=*/nullptr, &job_queue_, stream_config,
      MediaCodecVideoDecoder::TunnelModeConfig{}, pipeline_config,
      MediaCodecVideoDecoder::PlatformOptions{});
  ASSERT_TRUE(result);
  decoder_ = std::move(result.value());

  auto options = fake_factory_->last_video_platform_options();
  ASSERT_TRUE(options.has_value());
  EXPECT_EQ(options->frame_rendered_callback_mode,
            android_get_device_api_level() >= 34
                ? FrameRenderedCallbackMode::kFull
                : FrameRenderedCallbackMode::kDisabled);

  if (android_get_device_api_level() < 34) {
    const auto metrics = metrics_state.Read();
    EXPECT_TRUE(metrics.has_decoded_video_frames);
    EXPECT_FALSE(metrics.has_presented_video_frames);
    EXPECT_EQ(metrics.presented_video_frames, 0u);
    EXPECT_EQ(metrics.presented_video_frames_accuracy,
              kStarboardExtensionPresentedFramesAccuracyUnknown);
  }
}

TEST_F(MediaCodecVideoDecoderTest,
       PlayerMetricsBatchedCounterNullMetricsStateDisablesCounterOnly) {
  auto factory = std::make_unique<FakeMediaCodecFactory>();
  factory->set_canonical_name_override("OMX.amlogic.vp9.decoder.awesome2");
  fake_factory_ = factory.get();

  MediaCodecVideoDecoder::StreamConfig stream_config;
  stream_config.video_stream_info = kDefaultVideoStreamInfo;
  stream_config.drm_system = kSbDrmSystemInvalid;
  stream_config.output_mode = kSbPlayerOutputModePunchOut;
  stream_config.decode_target_graphics_context_provider =
      &fake_graphics_context_provider_;
  stream_config.surface_view = dummy_surface_.obj();
  stream_config.metrics_state = nullptr;

  MediaCodecVideoDecoder::PipelineConfig pipeline_config;
  pipeline_config.enable_batched_frame_rendered_counter = true;

  auto result = MediaCodecVideoDecoder::CreateForTesting(
      std::move(factory), /*video_surface=*/nullptr, &job_queue_, stream_config,
      MediaCodecVideoDecoder::TunnelModeConfig{}, pipeline_config,
      MediaCodecVideoDecoder::PlatformOptions{});
  ASSERT_TRUE(result);
  decoder_ = std::move(result.value());

  auto options = fake_factory_->last_video_platform_options();
  ASSERT_TRUE(options.has_value());
  EXPECT_EQ(options->frame_rendered_callback_mode,
            android_get_device_api_level() >= 34
                ? FrameRenderedCallbackMode::kFull
                : FrameRenderedCallbackMode::kDisabled);
}

TEST_F(MediaCodecVideoDecoderTest,
       ShouldAllowNdkVideoGuardsLatchedCounterOnlyOnApiBelow33) {
  // NDK disabled stays disabled regardless of mode or API level.
  EXPECT_FALSE(MediaCodecVideoDecoder::ShouldAllowNdkVideoForTesting(
      /*enable_ndk_video=*/false, FrameRenderedCallbackMode::kCounterOnly,
      /*api_level=*/33, /*has_prior_presented_video_frames=*/false));

  // First codec (no prior latched presentedVideoFrames): NDK stays allowed on
  // all APIs so Media.NdkVideo is never silently disabled.
  for (int api : {28, 31, 32, 33, 34}) {
    EXPECT_TRUE(MediaCodecVideoDecoder::ShouldAllowNdkVideoForTesting(
        /*enable_ndk_video=*/true, FrameRenderedCallbackMode::kCounterOnly, api,
        /*has_prior_presented_video_frames=*/false))
        << "api=" << api;
  }

  // After a prior codec has latched presentedVideoFrames = true (e.g. HDR ->
  // SDR or Java-fallback -> seek), block switching to callback-less NDK on
  // API < 33 so the counter cannot freeze, while keeping NDK on API >= 33.
  for (int api : {28, 31, 32}) {
    EXPECT_FALSE(MediaCodecVideoDecoder::ShouldAllowNdkVideoForTesting(
        /*enable_ndk_video=*/true, FrameRenderedCallbackMode::kCounterOnly, api,
        /*has_prior_presented_video_frames=*/true))
        << "api=" << api;
  }
  for (int api : {33, 34}) {
    EXPECT_TRUE(MediaCodecVideoDecoder::ShouldAllowNdkVideoForTesting(
        /*enable_ndk_video=*/true, FrameRenderedCallbackMode::kCounterOnly, api,
        /*has_prior_presented_video_frames=*/true))
        << "api=" << api;
  }

  // Full and Disabled modes never block NDK even after prior presentation.
  EXPECT_TRUE(MediaCodecVideoDecoder::ShouldAllowNdkVideoForTesting(
      /*enable_ndk_video=*/true, FrameRenderedCallbackMode::kFull,
      /*api_level=*/31, /*has_prior_presented_video_frames=*/true));
  EXPECT_TRUE(MediaCodecVideoDecoder::ShouldAllowNdkVideoForTesting(
      /*enable_ndk_video=*/true, FrameRenderedCallbackMode::kDisabled,
      /*api_level=*/31, /*has_prior_presented_video_frames=*/true));
}

TEST_F(MediaCodecVideoDecoderTest,
       PlayerMetricsNdkVideoAllowedOnFirstCodecAndGuardedOnRecreation) {
  PlayerMetricsState metrics_state;
  auto factory = std::make_unique<FakeMediaCodecFactory>();
  factory->set_canonical_name_override("OMX.amlogic.vp9.decoder.awesome2");
  fake_factory_ = factory.get();

  MediaCodecVideoDecoder::StreamConfig stream_config;
  stream_config.video_stream_info = kDefaultVideoStreamInfo;
  stream_config.drm_system = kSbDrmSystemInvalid;
  stream_config.output_mode = kSbPlayerOutputModePunchOut;
  stream_config.decode_target_graphics_context_provider =
      &fake_graphics_context_provider_;
  stream_config.surface_view = dummy_surface_.obj();
  stream_config.metrics_state = &metrics_state;

  MediaCodecVideoDecoder::PipelineConfig pipeline_config;
  pipeline_config.enable_batched_frame_rendered_counter = true;
  pipeline_config.experimental_features =
      ExperimentalFeatures(ExperimentalFeatures::Map{
          {std::string(kMediaNdkVideo.key()), int64_t{1}}});

  auto result = MediaCodecVideoDecoder::CreateForTesting(
      std::move(factory), /*video_surface=*/nullptr, &job_queue_, stream_config,
      MediaCodecVideoDecoder::TunnelModeConfig{}, pipeline_config,
      MediaCodecVideoDecoder::PlatformOptions{});
  ASSERT_TRUE(result);
  decoder_ = std::move(result.value());
  auto sink = decoder_->GetSink();
  ASSERT_NE(sink, nullptr);
  sink->SetRenderCB([](const VideoRendererSink::DrawFrameCB&) {});
  InitializeDecoder();

  // First codec always permits NDK (never disabled by counter-only flag).
  auto first_options = fake_factory_->last_video_platform_options();
  ASSERT_TRUE(first_options.has_value());
  EXPECT_TRUE(first_options->enable_ndk_video);

  // On recreation after presentedVideoFrames has latched true, API < 33 keeps
  // the codec off callback-less NDK while API >= 33 keeps NDK enabled.
  decoder_->Reset();
  decoder_->WriteInputBuffers({CreateDummyVideoInputBuffer(15000, 512)});
  auto second_options = fake_factory_->last_video_platform_options();
  ASSERT_TRUE(second_options.has_value());
  EXPECT_EQ(second_options->enable_ndk_video,
            android_get_device_api_level() >= 33);
}

}  // namespace
}  // namespace starboard
