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

#ifndef STARBOARD_ANDROID_SHARED_FAKE_MEDIA_CODEC_H_
#define STARBOARD_ANDROID_SHARED_FAKE_MEDIA_CODEC_H_

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "starboard/android/shared/media_codec.h"
#include "starboard/common/span.h"
#include "testing/gmock/include/gmock/gmock.h"
#include "third_party/jni_zero/jni_zero.h"

namespace starboard {

// FakeMediaCodec is a thread-safe simulation of Android's MediaCodec,
// used to verify decoder logic in JVM-free native unit tests.
//
// This class is thread-safe.
class FakeMediaCodec : public MediaCodec {
 public:
  struct QueuedInput {
    int index;
    int offset;
    int size;
    int64_t pts;
    int flags;
    bool is_decode_only;
  };

  struct ReleasedOutput {
    int index;
    bool render;
    int64_t timestamp_ns;
  };

  explicit FakeMediaCodec(Handler* handler,
                          std::atomic<FakeMediaCodec*>* tracker);
  ~FakeMediaCodec() override;

  // MediaCodec implementation
  bool IsFrameRenderedCallbackEnabled() const override;
  std::string GetCanonicalName() const override;
  span<uint8_t> GetInputBufferAddress(jint index) override;
  jint QueueInputBuffer(jint index,
                        jint offset,
                        jint size,
                        jlong presentation_time_microseconds,
                        jint flags,
                        jboolean is_decode_only) override;
  jint QueueSecureInputBuffer(jint index,
                              jint offset,
                              const SbDrmSampleInfo& drm_sample_info,
                              jlong presentation_time_microseconds,
                              jboolean is_decode_only) override;

  span<uint8_t> GetOutputBufferAddress(jint index) override;
  void ReleaseOutputBuffer(jint index, jboolean render) override;
  void ReleaseOutputBufferAtTimestamp(jint index,
                                      jlong render_timestamp_ns) override;

  void SetPlaybackRate(double playback_rate) override;
  bool Restart() override;
  jint Flush() override;
  std::optional<FrameSize> GetOutputSize() override;
  std::optional<AudioOutputFormatResult> GetAudioOutputFormat() override;

  // Test control methods
  // Simulates QueueInputBuffer() failures (e.g. MEDIA_CODEC_NO_KEY) and counts
  // attempts to test retry handling.
  void set_queue_input_buffer_status(jint status);
  size_t queue_input_buffer_attempts() const;
  void SimulateInputBufferAvailable(int index);
  void SimulateOutputAvailable(int index,
                               int flags,
                               int offset,
                               int64_t pts,
                               int size);
  void SimulateFirstTunnelFrameReady();
  void SimulateFrameRendered(int64_t presentation_time_us);
  void SimulateFramesPresented(uint32_t delta);
  void SetFrameRenderedCallbackEnabled(bool enabled);
  void SetCanonicalName(std::string canonical_name);
  size_t is_frame_rendered_callback_enabled_calls() const {
    return is_frame_rendered_callback_enabled_calls_.load(
        std::memory_order_relaxed);
  }
  size_t get_canonical_name_calls() const {
    return get_canonical_name_calls_.load(std::memory_order_relaxed);
  }
  bool WaitForInputQueue(size_t num_packets, int timeout_ms);
  bool WaitForOutputReleased(size_t num_packets, int timeout_ms);

  std::vector<QueuedInput> ConsumeQueuedInputs();
  std::vector<ReleasedOutput> ConsumeReleasedOutputs();

 private:
  Handler* const handler_;
  mutable std::mutex mutex_;
  std::condition_variable cv_;

  jint queue_input_buffer_status_ = 0;            // Guarded by |mutex_|.
  size_t queue_input_buffer_attempts_ = 0;        // Guarded by |mutex_|.
  std::vector<std::vector<uint8_t>> buffers_;     // Guarded by |mutex_|.
  std::vector<QueuedInput> queued_inputs_;        // Guarded by |mutex_|.
  std::vector<ReleasedOutput> released_outputs_;  // Guarded by |mutex_|.
  std::string canonical_name_;                    // Guarded by |mutex_|.
  std::atomic<bool> frame_rendered_callback_enabled_{false};
  mutable std::atomic<size_t> is_frame_rendered_callback_enabled_calls_{0};
  mutable std::atomic<size_t> get_canonical_name_calls_{0};
  std::atomic<FakeMediaCodec*>* const tracker_ = nullptr;
};

// FakeMediaCodecFactory is a factory implementation used to inject
// FakeMediaCodec instances during unit tests.
//
// This class is thread-safe.
class FakeMediaCodecFactory : public MediaCodec::Factory {
 public:
  FakeMediaCodecFactory() = default;
  ~FakeMediaCodecFactory() override = default;

  std::unique_ptr<MediaCodec> CreateAudioMediaCodec(
      const AudioStreamInfo& audio_stream_info,
      MediaCodec::Handler* handler,
      const jni_zero::JavaRef<jobject>& j_media_crypto) override;

  NonNullResult<std::unique_ptr<MediaCodec>> CreateVideoMediaCodec(
      SbMediaVideoCodec video_codec,
      const Size& frame_size_hint,
      int fps,
      const std::optional<Size>& max_frame_size,
      MediaCodec::Handler* handler,
      const jni_zero::JavaRef<jobject>& j_surface,
      const jni_zero::JavaRef<jobject>& j_media_crypto,
      const SbMediaColorMetadata* color_metadata,
      const MediaCodec::VideoPlatformOptions& platform_options) override;

  FakeMediaCodec* last_created_audio_codec() const {
    return last_created_audio_codec_;
  }
  FakeMediaCodec* last_created_video_codec() const {
    return last_created_video_codec_;
  }
  int video_codec_create_count() const { return video_codec_create_count_; }
  // The next |count| CreateVideoMediaCodec() calls fail to simulate transient
  // MediaCodec creation errors. Failed attempts still count towards
  // video_codec_create_count().
  void set_video_codec_creation_failures_remaining(int count) {
    video_codec_creation_failures_remaining_ = count;
  }
  // Sleeps for |delay_us| inside CreateVideoMediaCodec() to simulate slow
  // platform codec initialization.
  void set_video_codec_creation_delay_us(int64_t delay_us) {
    video_codec_creation_delay_us_ = delay_us;
  }
  std::optional<SbMediaColorMetadata> last_video_color_metadata() const {
    std::lock_guard lock(mutex_);
    return last_video_color_metadata_;
  }
  std::optional<MediaCodec::VideoPlatformOptions> last_video_platform_options()
      const {
    std::lock_guard lock(mutex_);
    return last_video_platform_options_;
  }
  void set_frame_rendered_callback_enabled_override(
      std::optional<bool> enabled) {
    std::lock_guard lock(mutex_);
    frame_rendered_callback_enabled_override_ = enabled;
  }
  void set_canonical_name_override(std::string canonical_name) {
    std::lock_guard lock(mutex_);
    canonical_name_override_ = std::move(canonical_name);
  }

 private:
  std::atomic<FakeMediaCodec*> last_created_audio_codec_{nullptr};
  std::atomic<FakeMediaCodec*> last_created_video_codec_{nullptr};
  std::atomic<int> video_codec_create_count_{0};
  std::atomic<int> video_codec_creation_failures_remaining_{0};
  std::atomic<int64_t> video_codec_creation_delay_us_{0};
  mutable std::mutex mutex_;
  std::optional<SbMediaColorMetadata>
      last_video_color_metadata_;  // Guarded by |mutex_|.
  std::optional<MediaCodec::VideoPlatformOptions>
      last_video_platform_options_;  // Guarded by |mutex_|.
  std::optional<bool>
      frame_rendered_callback_enabled_override_;  // Guarded by |mutex_|.
  std::string canonical_name_override_;           // Guarded by |mutex_|.
};

}  // namespace starboard

#endif  // STARBOARD_ANDROID_SHARED_FAKE_MEDIA_CODEC_H_
