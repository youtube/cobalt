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

#include <chrono>
#include <utility>

#include "starboard/common/check_op.h"
#include "starboard/common/log.h"

namespace starboard {
namespace {
constexpr int kNumBuffers = 8;
constexpr size_t kBufferSize = 8192;
}  // namespace

FakeMediaCodec::FakeMediaCodec(Handler* handler,
                               std::atomic<FakeMediaCodec*>* tracker)
    : handler_(handler), buffers_(kNumBuffers), tracker_(tracker) {
  SB_CHECK(handler_);
  for (int i = 0; i < kNumBuffers; ++i) {
    buffers_[i].resize(kBufferSize);
  }
}

FakeMediaCodec::~FakeMediaCodec() {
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
  std::lock_guard lock(mutex_);
  SB_CHECK(queued_inputs_.empty());
  SB_CHECK(released_outputs_.empty());
  return true;
}

jint FakeMediaCodec::Flush() {
  std::lock_guard lock(mutex_);
  queue_input_buffer_status_ = MEDIA_CODEC_OK;
  queue_input_buffer_attempts_ = 0;
  queued_inputs_.clear();
  released_outputs_.clear();
  return 0;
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

// FakeMediaCodecFactory
struct FakeMediaCodecFactory::PreparedVideoCodecState {
  void AddEvent(const std::string& event) {
    {
      std::lock_guard lock(mutex);
      events.push_back(event);
      if (event == "prepare") {
        ++prepare_calls;
        prepare_thread = std::this_thread::get_id();
      } else if (event == "release") {
        ++released;
        release_thread = std::this_thread::get_id();
      }
    }
    cv.notify_all();
  }

  std::mutex mutex;
  std::condition_variable cv;
  // The members below are guarded by |mutex|.
  bool block_prepare = false;
  bool fail_attach = false;
  int attach_failures_remaining = 0;
  int prepare_calls = 0;
  int prepare_returns = 0;
  int released = 0;
  std::vector<std::string> events;
  std::thread::id prepare_thread;
  std::thread::id release_thread;
};

class FakeMediaCodecFactory::FakePreparedVideoCodec
    : public MediaCodec::PreparedVideoCodec {
 public:
  explicit FakePreparedVideoCodec(
      std::shared_ptr<PreparedVideoCodecState> state)
      : state_(std::move(state)) {}

  ~FakePreparedVideoCodec() override {
    if (!attached_) {
      state_->AddEvent("release");
    }
  }

  void set_attached() { attached_ = true; }

 private:
  const std::shared_ptr<PreparedVideoCodecState> state_;
  bool attached_ = false;
};

FakeMediaCodecFactory::FakeMediaCodecFactory()
    : prepared_video_codec_state_(std::make_shared<PreparedVideoCodecState>()) {
}

FakeMediaCodecFactory::~FakeMediaCodecFactory() = default;

std::unique_ptr<MediaCodec> FakeMediaCodecFactory::CreateAudioMediaCodec(
    const AudioStreamInfo& audio_stream_info,
    MediaCodec::Handler* handler,
    const jni_zero::JavaRef<jobject>& j_media_crypto) {
  auto fake =
      std::make_unique<FakeMediaCodec>(handler, &last_created_audio_codec_);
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
  {
    std::lock_guard lock(mutex_);
    last_video_color_metadata_ =
        color_metadata ? std::make_optional(*color_metadata) : std::nullopt;
  }
  video_codec_create_count_++;
  if (video_codec_creation_failures_remaining_ > 0) {
    --video_codec_creation_failures_remaining_;
    SB_LOG(INFO) << "[FakeMediaCodec] Simulating video codec creation failure";
    return Failure("Simulated MediaCodec creation failure");
  }
  auto fake =
      std::make_unique<FakeMediaCodec>(handler, &last_created_video_codec_);
  last_created_video_codec_ = fake.get();
  return std::move(fake);
}

NonNullResult<std::unique_ptr<MediaCodec::PreparedVideoCodec>>
FakeMediaCodecFactory::PrepareVideoMediaCodec(
    SbMediaVideoCodec video_codec,
    const Size& frame_size_hint,
    int fps,
    const std::optional<Size>& max_frame_size,
    const jni_zero::JavaRef<jobject>& j_surface,
    const SbMediaColorMetadata* color_metadata,
    const MediaCodec::VideoPlatformOptions& platform_options) {
  SB_LOG(INFO) << "[FakeMediaCodec] PrepareVideoMediaCodec called";
  {
    std::lock_guard lock(mutex_);
    last_video_color_metadata_ =
        color_metadata ? std::make_optional(*color_metadata) : std::nullopt;
  }
  video_codec_create_count_++;
  auto& state = *prepared_video_codec_state_;
  state.AddEvent("prepare");
  {
    std::unique_lock lock(state.mutex);
    state.cv.wait(lock, [&state] { return !state.block_prepare; });
    ++state.prepare_returns;
  }
  state.cv.notify_all();
  if (video_codec_creation_failures_remaining_ > 0) {
    --video_codec_creation_failures_remaining_;
    SB_LOG(INFO) << "[FakeMediaCodec] Simulating video codec creation failure";
    return Failure("Simulated MediaCodec creation failure");
  }
  return std::make_unique<FakePreparedVideoCodec>(prepared_video_codec_state_);
}

NonNullResult<std::unique_ptr<MediaCodec>>
FakeMediaCodecFactory::AttachVideoMediaCodec(
    std::unique_ptr<MediaCodec::PreparedVideoCodec> prepared_codec,
    MediaCodec::Handler* handler) {
  SB_CHECK(prepared_codec);
  auto& state = *prepared_video_codec_state_;
  {
    std::lock_guard lock(state.mutex);
    if (state.fail_attach || state.attach_failures_remaining > 0) {
      if (state.attach_failures_remaining > 0) {
        --state.attach_failures_remaining;
      }
      // |prepared_codec| is released on return.
      return Failure("Simulated MediaCodec start failure");
    }
  }
  static_cast<FakePreparedVideoCodec*>(prepared_codec.get())->set_attached();
  state.AddEvent("attach");
  auto fake =
      std::make_unique<FakeMediaCodec>(handler, &last_created_video_codec_);
  last_created_video_codec_ = fake.get();
  return std::move(fake);
}

void FakeMediaCodecFactory::set_block_video_codec_prepare(bool block) {
  auto& state = *prepared_video_codec_state_;
  {
    std::lock_guard lock(state.mutex);
    state.block_prepare = block;
  }
  state.cv.notify_all();
}

bool FakeMediaCodecFactory::WaitForVideoCodecPrepareCalls(int count,
                                                          int timeout_ms) {
  auto& state = *prepared_video_codec_state_;
  std::unique_lock lock(state.mutex);
  return state.cv.wait_for(
      lock, std::chrono::milliseconds(timeout_ms),
      [&state, count] { return state.prepare_calls >= count; });
}

bool FakeMediaCodecFactory::WaitForVideoCodecPrepareReturns(int count,
                                                            int timeout_ms) {
  auto& state = *prepared_video_codec_state_;
  std::unique_lock lock(state.mutex);
  return state.cv.wait_for(
      lock, std::chrono::milliseconds(timeout_ms),
      [&state, count] { return state.prepare_returns >= count; });
}

bool FakeMediaCodecFactory::WaitForPreparedVideoCodecsReleased(int count,
                                                               int timeout_ms) {
  auto& state = *prepared_video_codec_state_;
  std::unique_lock lock(state.mutex);
  return state.cv.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                           [&state, count] { return state.released >= count; });
}

int FakeMediaCodecFactory::released_prepared_video_codec_count() const {
  std::lock_guard lock(prepared_video_codec_state_->mutex);
  return prepared_video_codec_state_->released;
}

void FakeMediaCodecFactory::set_fail_video_codec_attach(bool fail) {
  std::lock_guard lock(prepared_video_codec_state_->mutex);
  prepared_video_codec_state_->fail_attach = fail;
}

void FakeMediaCodecFactory::set_video_codec_attach_failures_remaining(
    int count) {
  std::lock_guard lock(prepared_video_codec_state_->mutex);
  prepared_video_codec_state_->attach_failures_remaining = count;
}

std::vector<std::string> FakeMediaCodecFactory::prepared_video_codec_events()
    const {
  std::lock_guard lock(prepared_video_codec_state_->mutex);
  return prepared_video_codec_state_->events;
}

std::thread::id FakeMediaCodecFactory::last_video_codec_prepare_thread() const {
  std::lock_guard lock(prepared_video_codec_state_->mutex);
  return prepared_video_codec_state_->prepare_thread;
}

std::thread::id
FakeMediaCodecFactory::last_prepared_video_codec_release_thread() const {
  std::lock_guard lock(prepared_video_codec_state_->mutex);
  return prepared_video_codec_state_->release_thread;
}

}  // namespace starboard
