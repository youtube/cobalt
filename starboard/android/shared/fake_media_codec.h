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

  // Blocks while BlockAudioPrepare() is in effect.
  std::unique_ptr<MediaCodec::PreparedAudioCodec> PrepareAudioMediaCodec(
      const AudioStreamInfo& audio_stream_info) override;
  std::unique_ptr<MediaCodec> AttachAudioMediaCodec(
      std::unique_ptr<MediaCodec::PreparedAudioCodec> prepared_codec,
      MediaCodec::Handler* handler) override;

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

  // Makes PrepareAudioMediaCodec() wait, on the thread it is called on, until
  // UnblockAudioPrepare() is called.
  void BlockAudioPrepare();
  void UnblockAudioPrepare();
  // Waits until PrepareAudioMediaCodec() has been entered |count| times in
  // total. Returns false on timeout.
  bool WaitForAudioPrepareEntered(int count, int timeout_ms);
  // Each makes the respective call return nullptr.
  void set_fail_audio_prepare(bool fail) { fail_audio_prepare_ = fail; }
  void set_fail_audio_attach(bool fail) { fail_audio_attach_ = fail; }
  void set_fail_audio_create(bool fail) { fail_audio_create_ = fail; }
  // The number of calls of CreateAudioMediaCodec(), PrepareAudioMediaCodec()
  // and AttachAudioMediaCodec(), whether or not they succeeded.
  int audio_create_count() const { return audio_create_count_; }
  int audio_prepare_count() const { return audio_prepare_count_; }
  int audio_attach_count() const { return audio_attach_count_; }
  // The number of prepared audio codecs that have been destroyed, attached or
  // not. A prepared codec is released when it is destroyed without having been
  // attached. The counters outlive the factory.
  int prepared_audio_codec_destroyed_count() const {
    return prepared_audio_codec_counters_->destroyed;
  }
  int prepared_audio_codec_released_count() const {
    return prepared_audio_codec_counters_->released;
  }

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

 private:
  struct PreparedAudioCodecCounters {
    std::atomic<int> destroyed{0};
    std::atomic<int> released{0};
  };
  class FakePreparedAudioCodec;

  std::atomic_bool fail_audio_prepare_{false};
  std::atomic_bool fail_audio_attach_{false};
  std::atomic_bool fail_audio_create_{false};
  std::atomic<int> audio_create_count_{0};
  std::atomic<int> audio_prepare_count_{0};
  std::atomic<int> audio_attach_count_{0};
  const std::shared_ptr<PreparedAudioCodecCounters>
      prepared_audio_codec_counters_ =
          std::make_shared<PreparedAudioCodecCounters>();
  std::condition_variable audio_prepare_cv_;
  bool audio_prepare_blocked_ = false;   // Guarded by |mutex_|.
  int audio_prepare_entered_count_ = 0;  // Guarded by |mutex_|.

  std::atomic<FakeMediaCodec*> last_created_audio_codec_{nullptr};
  std::atomic<FakeMediaCodec*> last_created_video_codec_{nullptr};
  std::atomic<int> video_codec_create_count_{0};
  std::atomic<int> video_codec_creation_failures_remaining_{0};
  std::atomic<int64_t> video_codec_creation_delay_us_{0};
  mutable std::mutex mutex_;
  std::optional<SbMediaColorMetadata>
      last_video_color_metadata_;  // Guarded by |mutex_|.
};

}  // namespace starboard

#endif  // STARBOARD_ANDROID_SHARED_FAKE_MEDIA_CODEC_H_
