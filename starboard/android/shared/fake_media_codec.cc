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

#include "starboard/android/shared/fake_media_codec.h"

#include <unistd.h>

#include <utility>

#include "starboard/common/check_op.h"
#include "starboard/common/log.h"

namespace starboard {
namespace {
constexpr int kNumBuffers = 8;
constexpr size_t kBufferSize = 8192;
}  // namespace

FakeMediaCodec::FakeMediaCodec(Handler* handler,
                               std::atomic<FakeMediaCodec*>* tracker,
                               EventCallback event_cb)
    : handler_(handler),
      buffers_(kNumBuffers),
      event_cb_(std::move(event_cb)),
      tracker_(tracker) {
  SB_CHECK(handler_);
  for (int i = 0; i < kNumBuffers; ++i) {
    buffers_[i].resize(kBufferSize);
  }
}

FakeMediaCodec::~FakeMediaCodec() {
  RecordEvent("MediaCodec::Destroy");
  if (tracker_) {
    FakeMediaCodec* expected = this;
    tracker_->compare_exchange_strong(expected, nullptr);
  }
}

span<uint8_t> FakeMediaCodec::GetInputBufferAddress(jint index) {
  std::lock_guard lock(mutex_);
  if (index < 0 || index >= kNumBuffers) {
    return {};
  }
  return {buffers_[index].data(), kBufferSize};
}

jint FakeMediaCodec::QueueInputBuffer(jint index,
                                      jint offset,
                                      jint size,
                                      jlong presentation_time_microseconds,
                                      jint flags,
                                      jboolean is_decode_only) {
  std::lock_guard lock(mutex_);
  SB_CHECK_GE(index, 0);
  SB_CHECK_LT(index, kNumBuffers);
  ++queue_input_buffer_attempts_;
  if (queue_input_buffer_status_ != 0) {
    return queue_input_buffer_status_;
  }

  QueuedInput input;
  input.index = index;
  input.offset = offset;
  input.size = size;
  input.pts = presentation_time_microseconds;
  input.flags = flags;
  input.is_decode_only = is_decode_only;
  queued_inputs_.push_back(input);

  cv_.notify_all();
  return 0;  // Success
}

jint FakeMediaCodec::QueueSecureInputBuffer(
    jint index,
    jint offset,
    const SbDrmSampleInfo& drm_sample_info,
    jlong presentation_time_microseconds,
    jboolean is_decode_only) {
  return -1;  // Not supported in Fake
}

span<uint8_t> FakeMediaCodec::GetOutputBufferAddress(jint index) {
  std::lock_guard lock(mutex_);
  if (index < 0 || index >= kNumBuffers) {
    return {};
  }
  return {buffers_[index].data(), kBufferSize};
}

void FakeMediaCodec::ReleaseOutputBuffer(jint index, jboolean render) {
  std::lock_guard lock(mutex_);
  released_outputs_.push_back({index, static_cast<bool>(render), -1});
  cv_.notify_all();
}

void FakeMediaCodec::ReleaseOutputBufferAtTimestamp(jint index,
                                                    jlong render_timestamp_ns) {
  std::lock_guard lock(mutex_);
  released_outputs_.push_back({index, true, render_timestamp_ns});
  cv_.notify_all();
}

void FakeMediaCodec::SetPlaybackRate(double playback_rate) {}

bool FakeMediaCodec::Restart() {
  {
    std::lock_guard lock(mutex_);
    SB_CHECK(queued_inputs_.empty());
    SB_CHECK(released_outputs_.empty());
    ++restart_count_;
  }
  RecordEvent("MediaCodec::Restart");
  return true;
}

jint FakeMediaCodec::Flush() {
  jint status = MEDIA_CODEC_OK;
  {
    std::lock_guard lock(mutex_);
    ++flush_count_;
    status = flush_status_;
    if (status == MEDIA_CODEC_OK) {
      queue_input_buffer_status_ = MEDIA_CODEC_OK;
      queue_input_buffer_attempts_ = 0;
      queued_inputs_.clear();
      released_outputs_.clear();
    }
  }
  RecordEvent("MediaCodec::Flush");
  return status;
}

std::optional<FrameSize> FakeMediaCodec::GetOutputSize() {
  return FrameSize({1920, 1080}, false);
}

std::optional<AudioOutputFormatResult> FakeMediaCodec::GetAudioOutputFormat() {
  return AudioOutputFormatResult{44100, 2};
}

void FakeMediaCodec::set_queue_input_buffer_status(jint status) {
  std::lock_guard lock(mutex_);
  queue_input_buffer_status_ = status;
}

size_t FakeMediaCodec::queue_input_buffer_attempts() const {
  std::lock_guard lock(mutex_);
  return queue_input_buffer_attempts_;
}

void FakeMediaCodec::set_flush_status(jint status) {
  std::lock_guard lock(mutex_);
  flush_status_ = status;
}

int FakeMediaCodec::flush_count() const {
  std::lock_guard lock(mutex_);
  return flush_count_;
}

int FakeMediaCodec::restart_count() const {
  std::lock_guard lock(mutex_);
  return restart_count_;
}

void FakeMediaCodec::set_event_callback(EventCallback event_cb) {
  std::lock_guard lock(mutex_);
  event_cb_ = std::move(event_cb);
}

void FakeMediaCodec::SimulateInputBufferAvailable(int index) {
  handler_->OnMediaCodecInputBufferAvailable(index);
}

void FakeMediaCodec::SimulateOutputAvailable(int index,
                                             int flags,
                                             int offset,
                                             int64_t pts,
                                             int size) {
  handler_->OnMediaCodecOutputBufferAvailable(index, flags, offset, pts, size);
}

void FakeMediaCodec::SimulateFirstTunnelFrameReady() {
  handler_->OnMediaCodecFirstTunnelFrameReady();
}

bool FakeMediaCodec::WaitForInputQueue(size_t num_packets, int timeout_ms) {
  std::unique_lock<std::mutex> lock(mutex_);
  return cv_.wait_for(
      lock, std::chrono::milliseconds(timeout_ms),
      [this, num_packets]() { return queued_inputs_.size() >= num_packets; });
}

bool FakeMediaCodec::WaitForOutputReleased(size_t num_packets, int timeout_ms) {
  std::unique_lock<std::mutex> lock(mutex_);
  return cv_.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                      [this, num_packets]() {
                        return released_outputs_.size() >= num_packets;
                      });
}

std::vector<FakeMediaCodec::QueuedInput> FakeMediaCodec::ConsumeQueuedInputs() {
  std::lock_guard lock(mutex_);
  return std::move(queued_inputs_);
}

std::vector<FakeMediaCodec::ReleasedOutput>
FakeMediaCodec::ConsumeReleasedOutputs() {
  std::lock_guard lock(mutex_);
  return std::move(released_outputs_);
}

void FakeMediaCodec::RecordEvent(const std::string& event) {
  EventCallback cb;
  {
    std::lock_guard lock(mutex_);
    cb = event_cb_;
  }
  if (cb) {
    cb(event);
  }
}

// FakeMediaCodecFactory
std::unique_ptr<MediaCodec> FakeMediaCodecFactory::CreateAudioMediaCodec(
    const AudioStreamInfo& audio_stream_info,
    MediaCodec::Handler* handler,
    const jni_zero::JavaRef<jobject>& j_media_crypto) {
  EventCallback event_cb;
  {
    std::lock_guard lock(mutex_);
    event_cb = event_cb_;
  }
  auto fake = std::make_unique<FakeMediaCodec>(
      handler, &last_created_audio_codec_, std::move(event_cb));
  last_created_audio_codec_ = fake.get();
  return fake;
}

NonNullResult<std::unique_ptr<MediaCodec>>
FakeMediaCodecFactory::CreateVideoMediaCodec(
    SbMediaVideoCodec video_codec,
    const Size& frame_size_hint,
    int fps,
    const std::optional<Size>& max_frame_size,
    MediaCodec::Handler* handler,
    const jni_zero::JavaRef<jobject>& j_surface,
    const jni_zero::JavaRef<jobject>& j_media_crypto,
    const SbMediaColorMetadata* color_metadata,
    const MediaCodec::VideoPlatformOptions& platform_options) {
  SB_LOG(INFO) << "[FakeMediaCodec] CreateVideoMediaCodec called";
  EventCallback event_cb;
  {
    std::lock_guard lock(mutex_);
    last_video_color_metadata_ =
        color_metadata ? std::make_optional(*color_metadata) : std::nullopt;
    event_cb = event_cb_;
  }
  video_codec_create_count_++;
  const int64_t delay_us = video_codec_creation_delay_us_.load();
  if (delay_us > 0) {
    usleep(delay_us);
  }
  if (video_codec_creation_failures_remaining_ > 0) {
    --video_codec_creation_failures_remaining_;
    SB_LOG(INFO) << "[FakeMediaCodec] Simulating video codec creation failure";
    if (event_cb) {
      event_cb("MediaCodec::CreateFailed");
    }
    return Failure("Simulated MediaCodec creation failure");
  }
  if (event_cb) {
    event_cb("MediaCodec::Create");
  }
  auto fake = std::make_unique<FakeMediaCodec>(
      handler, &last_created_video_codec_, std::move(event_cb));
  last_created_video_codec_ = fake.get();
  return std::move(fake);
}

}  // namespace starboard
