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

#include "starboard/android/shared/aaudio_stream_controller.h"

#include <android/api-level.h>
#include <unistd.h>

#include <algorithm>
#include <functional>
#include <optional>
#include <utility>

#include "starboard/android/shared/aaudio_loader.h"
#include "starboard/common/log.h"
#include "starboard/common/no_destructor.h"
#include "starboard/common/time.h"
#include "starboard/shared/starboard/player/job_thread.h"

namespace starboard {
namespace {

// AAudio calls on the worker thread taking longer than this are logged.
constexpr int64_t kSlowStreamOperationUs = 1'000'000;
// How long the AAudio callback user data is kept after its stream is closed,
// as callbacks may still run after AAudioStream_close() before Android 12.
constexpr int64_t kCallbackHandleReleaseDelayUs = 10'000'000;

int64_t ElapsedMs(int64_t start_us) {
  return (CurrentMonotonicTime() - start_us) / 1'000;
}

// Runs the AAudio stream operations of all controllers serially on one thread.
// This keeps AAudio calls off the player threads, bounds the number of
// threads, and orders opening a stream after closing the streams of previous
// sinks (e.g. when the player is recreated), which may compete for the same
// output.
//
// The thread is never stopped, as the worker is owned by a NoDestructor; at
// process exit, a task may still be running. Tasks must only touch heap or
// NoDestructor state.
class StreamWorker {
 public:
  static StreamWorker* GetInstance() {
    static NoDestructor<StreamWorker> instance;
    return instance.get();
  }

  StreamWorker() : thread_(JobThread::Create("aaudio_worker")) {
    SB_CHECK(thread_);
  }

  void Post(const char* name, std::function<void()> task, int64_t delay_us) {
    thread_->Schedule(
        [name, task = std::move(task)] {
          const int64_t start_us = CurrentMonotonicTime();
          task();
          const int64_t elapsed_us = CurrentMonotonicTime() - start_us;
          SB_LOG_IF(WARNING, elapsed_us > kSlowStreamOperationUs)
              << "AAudio stream operation \"" << name << "\" took "
              << elapsed_us / 1'000 << " ms.";
        },
        delay_us);
  }

  // Waits for the tasks that are due now (not delayed ones).
  void WaitForTasksDueNowForTesting() {
    thread_->ScheduleAndWait([] {});
  }

 private:
  const std::unique_ptr<JobThread> thread_;
};

struct AAudioStreamBuilderDeleter {
  void operator()(AAudioStreamBuilder* builder) const {
    if (!builder) {
      return;
    }
    AAudio::StreamBuilder_Delete(builder);
  }
};

// Same as Oboe's AudioStream::calculateDefaultDelayBeforeCloseMillis(): one
// burst plus 1 ms of margin, clamped to [10, 100] ms.
int64_t GetDelayBeforeCloseUs(int burst_frames, int sample_rate) {
  constexpr int64_t kMinDelayBeforeCloseMs = 10;
  constexpr int64_t kMaxDelayBeforeCloseMs = 100;
  const int64_t burst_ms =
      sample_rate > 0 ? burst_frames * 1'000LL / sample_rate : 0;
  const int64_t delay_ms =
      std::clamp(1 + burst_ms, kMinDelayBeforeCloseMs, kMaxDelayBeforeCloseMs);
  return delay_ms * 1'000;
}

const char* PerformanceModeToString(aaudio_performance_mode_t mode) {
  switch (mode) {
    case AAUDIO_PERFORMANCE_MODE_NONE:
      return "NONE";
    case AAUDIO_PERFORMANCE_MODE_POWER_SAVING:
      return "POWER_SAVING";
    case AAUDIO_PERFORMANCE_MODE_LOW_LATENCY:
      return "LOW_LATENCY";
    default:
      SB_NOTREACHED();
      return "UNKNOWN";
  }
}

const char* SharingModeToString(aaudio_sharing_mode_t mode) {
  switch (mode) {
    case AAUDIO_SHARING_MODE_EXCLUSIVE:
      return "EXCLUSIVE";
    case AAUDIO_SHARING_MODE_SHARED:
      return "SHARED";
    default:
      SB_NOTREACHED();
      return "UNKNOWN";
  }
}

// Only shrink the buffer to 2 bursts when Android actually granted LOW_LATENCY
// (e.g. MMAP / FastMixer). When Android uses NONE (legacy AudioStreamTrack,
// e.g. 44.1 kHz fallback or explicit NONE mode; see b/565474970), leave
// Android's default buffer size untouched: legacy AudioStreamTrack already
// defaults to capacity, and shrinking it to 2 bursts causes continuous
// underruns and slow playback.
std::optional<int32_t> GetTargetBufferFrames(
    aaudio_performance_mode_t negotiated_perf_mode,
    int32_t burst_frames) {
  if (negotiated_perf_mode == AAUDIO_PERFORMANCE_MODE_LOW_LATENCY &&
      burst_frames > 0) {
    return burst_frames * 2;
  }
  return std::nullopt;
}

}  // namespace

// The AAudio callback user data. It only holds a weak reference, so the
// controller can be destroyed while AAudio may still call back (before Android
// 12, callbacks may run after AAudioStream_close(), see CloseStream()); it is
// released |kCallbackHandleReleaseDelayUs| after its stream is closed.
struct AaudioStreamController::CallbackHandle {
  std::weak_ptr<AaudioStreamController> controller;
  // Identifies the stream, to ignore callbacks from closed/replaced streams.
  int generation;
  int channels;
};

// static
std::shared_ptr<AaudioStreamController> AaudioStreamController::Create(
    Delegate* delegate,
    int channels,
    int sample_rate,
    int frames_per_channel,
    bool is_web_audio,
    aaudio_performance_mode_t performance_mode) {
  // Not std::make_shared(), so that the memory of the controller is freed even
  // while weak references from callback handles remain.
  return std::shared_ptr<AaudioStreamController>(new AaudioStreamController(
      PassKey<AaudioStreamController>(), delegate, channels, sample_rate,
      frames_per_channel, is_web_audio, performance_mode));
}

AaudioStreamController::AaudioStreamController(
    PassKey<AaudioStreamController>,
    Delegate* delegate,
    int channels,
    int sample_rate,
    int frames_per_channel,
    bool is_web_audio,
    aaudio_performance_mode_t performance_mode)
    : channels_(channels),
      sample_rate_(sample_rate),
      frames_per_channel_(frames_per_channel),
      is_web_audio_(is_web_audio),
      performance_mode_(performance_mode),
      delegate_(delegate) {
  SB_CHECK(delegate_);
}

AaudioStreamController::~AaudioStreamController() {
  // The last reference may be dropped by a callback on an AAudio thread (see
  // DataCallback()), so this must stay trivial. The stream is always closed on
  // the worker thread beforehand, as the close task holds a reference.
  SB_CHECK(!stream_);
  SB_CHECK(!handle_);
}

void AaudioStreamController::Start() {
  StreamWorker::GetInstance()->Post(
      "open", [self = shared_from_this()] { self->OpenAndStartStream(); },
      /*delay_us=*/0);
  SB_LOG(INFO) << "AaudioAudioSink (Pull Mode) creating asynchronously: "
               << "channels=" << channels_ << ", rate=" << sample_rate_
               << ", sink_buffer_size=" << frames_per_channel_
               << ", requested_perf_mode="
               << PerformanceModeToString(performance_mode_);
}

void AaudioStreamController::DetachDelegateAndShutdown() {
  {
    std::lock_guard lock(callback_mutex_);
    delegate_ = nullptr;
  }
  quit_.store(true, std::memory_order_release);
  StreamWorker::GetInstance()->Post(
      "close", [self = shared_from_this()] { self->CloseStream(); },
      /*delay_us=*/0);
}

aaudio_data_callback_result_t
AaudioStreamController::SimulateAudioDataForTesting(void* audio_data,
                                                    int32_t num_frames) {
  return OnAudioData(active_generation_.load(), audio_data, num_frames);
}

void AaudioStreamController::SimulateErrorForTesting(aaudio_result_t error) {
  OnAudioError(active_generation_.load(), error);
}

// static
void AaudioStreamController::WaitForPendingStreamOperationsForTesting() {
  StreamWorker::GetInstance()->WaitForTasksDueNowForTesting();
}

// static
aaudio_data_callback_result_t AaudioStreamController::DataCallback(
    AAudioStream* /*stream*/,
    void* user_data,
    void* audio_data,
    int32_t num_frames) {
  auto* handle = static_cast<CallbackHandle*>(user_data);
  std::shared_ptr<AaudioStreamController> controller =
      handle->controller.lock();
  if (!controller) {
    std::fill_n(static_cast<float*>(audio_data), num_frames * handle->channels,
                0.0f);
    return AAUDIO_CALLBACK_RESULT_STOP;
  }
  return controller->OnAudioData(handle->generation, audio_data, num_frames);
}

// static
void AaudioStreamController::ErrorCallback(AAudioStream* /*stream*/,
                                           void* user_data,
                                           aaudio_result_t error) {
  auto* handle = static_cast<CallbackHandle*>(user_data);
  if (std::shared_ptr<AaudioStreamController> controller =
          handle->controller.lock()) {
    controller->OnAudioError(handle->generation, error);
  }
}

void AaudioStreamController::OpenAndStartStream() {
  if (quit_.load(std::memory_order_acquire)) {
    return;
  }
  const aaudio_result_t result = TryOpenAndStartStream();
  if (result == AAUDIO_OK || quit_.load(std::memory_order_acquire)) {
    return;
  }
  const std::string result_text = AAudio::ConvertResultToText(result);
  SB_LOG(ERROR) << "Failed to open AAudio stream: " << result_text;
  ReportError(/*capability_changed=*/true,
              "AAudio stream open failed (" + result_text + ")");
}

aaudio_result_t AaudioStreamController::TryOpenAndStartStream() {
  SB_CHECK(!stream_);

  AAudioStreamBuilder* raw_builder = nullptr;
  if (aaudio_result_t result = AAudio::CreateStreamBuilder(&raw_builder);
      result != AAUDIO_OK || !raw_builder) {
    SB_LOG(ERROR) << "Failed to create AAudioStreamBuilder: "
                  << AAudio::ConvertResultToText(result);
    return result != AAUDIO_OK ? result : AAUDIO_ERROR_INTERNAL;
  }
  std::unique_ptr<AAudioStreamBuilder, AAudioStreamBuilderDeleter> builder(
      raw_builder);

  auto* handle =
      new CallbackHandle{weak_from_this(), ++last_generation_, channels_};
  // Callbacks are only forwarded to the delegate for the active stream.
  // Publish the generation before opening the stream so that an error
  // delivered during or right after StreamBuilder_OpenStream() isn't ignored.
  active_generation_.store(handle->generation);

  AAudio::StreamBuilder_SetDirection(builder.get(), AAUDIO_DIRECTION_OUTPUT);
  AAudio::StreamBuilder_SetSampleRate(builder.get(), sample_rate_);
  AAudio::StreamBuilder_SetChannelCount(builder.get(), channels_);
  AAudio::StreamBuilder_SetFormat(builder.get(), AAUDIO_FORMAT_PCM_FLOAT);
  AAudio::StreamBuilder_SetSharingMode(builder.get(),
                                       AAUDIO_SHARING_MODE_SHARED);
  AAudio::StreamBuilder_SetPerformanceMode(builder.get(), performance_mode_);
  AAudio::StreamBuilder_SetUsage(builder.get(), is_web_audio_
                                                    ? AAUDIO_USAGE_NOTIFICATION
                                                    : AAUDIO_USAGE_MEDIA);
  AAudio::StreamBuilder_SetContentType(
      builder.get(),
      is_web_audio_ ? AAUDIO_CONTENT_TYPE_MUSIC : AAUDIO_CONTENT_TYPE_MOVIE);
  AAudio::StreamBuilder_SetDataCallback(builder.get(), &DataCallback, handle);
  AAudio::StreamBuilder_SetErrorCallback(builder.get(), &ErrorCallback, handle);

  const int64_t open_start_us = CurrentMonotonicTime();
  AAudioStream* stream = nullptr;
  if (aaudio_result_t result =
          AAudio::StreamBuilder_OpenStream(builder.get(), &stream);
      result != AAUDIO_OK || !stream) {
    SB_LOG(ERROR) << "Failed to open AAudioStream: "
                  << AAudio::ConvertResultToText(result);
    // No stream was created, so AAudio never calls back with |handle|.
    active_generation_.store(0);
    delete handle;
    return result != AAUDIO_OK ? result : AAUDIO_ERROR_INTERNAL;
  }
  const int64_t open_ms = ElapsedMs(open_start_us);

  const int32_t burst_frames = AAudio::Stream_GetFramesPerBurst(stream);
  const aaudio_performance_mode_t negotiated_perf_mode =
      AAudio::Stream_GetPerformanceMode(stream);
  const int32_t capacity_frames =
      AAudio::Stream_GetBufferCapacityInFrames(stream);
  stream_ = stream;
  handle_ = handle;
  delay_before_close_us_ = GetDelayBeforeCloseUs(burst_frames, sample_rate_);
  if (quit_.load(std::memory_order_acquire)) {
    // The delegate was destroyed while OpenStream() was in flight. Close
    // without calling requestStart()/requestStop() on a brand-new stream.
    CloseStream();
    return AAUDIO_OK;
  }
  if (std::optional<int32_t> frames =
          GetTargetBufferFrames(negotiated_perf_mode, burst_frames)) {
    if (aaudio_result_t result =
            AAudio::Stream_SetBufferSizeInFrames(stream, *frames);
        result < 0) {
      SB_LOG(WARNING) << "Failed to set AAudio buffer size to " << *frames
                      << " frames: " << AAudio::ConvertResultToText(result);
    }
  }

  const int64_t start_start_us = CurrentMonotonicTime();
  if (aaudio_result_t result = AAudio::Stream_RequestStart(stream);
      result != AAUDIO_OK) {
    SB_LOG(ERROR) << "Failed to start AAudioStream: "
                  << AAudio::ConvertResultToText(result);
    CloseStream();
    return result;
  }

  stream_started_ = true;
  open_count_.fetch_add(1);
  SB_LOG(INFO) << "AaudioAudioSink (Pull Mode) created: channels=" << channels_
               << ", rate=" << sample_rate_
               << ", sink_buffer_size=" << frames_per_channel_
               << ", burst=" << burst_frames << ", requested_perf_mode="
               << PerformanceModeToString(performance_mode_) << ", perf_mode="
               << PerformanceModeToString(negotiated_perf_mode)
               << ", sharing_mode="
               << SharingModeToString(AAudio::Stream_GetSharingMode(stream))
               << ", capacity=" << capacity_frames << ", stream_buffer_size="
               << AAudio::Stream_GetBufferSizeInFrames(stream)
               << ", open_ms=" << open_ms
               << ", start_ms=" << ElapsedMs(start_start_us);
  return AAUDIO_OK;
}

void AaudioStreamController::CloseStream() {
  if (!stream_) {
    return;
  }
  active_generation_.store(0);

  const int64_t close_start_us = CurrentMonotonicTime();
  const int32_t xrun_count = AAudio::Stream_GetXRunCount(stream_);
  if (stream_started_) {
    AAudio::Stream_RequestStop(stream_);
    // Before Android 12 (S, API level 31), AAudioStream_close() doesn't wait
    // for the callback thread, so callbacks may still run after requestStop()
    // and even after close() returns (crbug.com/1183255). Like Oboe's
    // sleepBeforeClose(), give them time to finish. Callbacks after close()
    // only reach |handle_|, which is released later, and see an inactive
    // stream.
    if (android_get_device_api_level() < __ANDROID_API_S__) {
      usleep(delay_before_close_us_);
    }
    stream_started_ = false;
  }
  AAudio::Stream_Close(stream_);
  stream_ = nullptr;
  StreamWorker::GetInstance()->Post(
      "release_handle", [handle = handle_] { delete handle; },
      kCallbackHandleReleaseDelayUs);
  handle_ = nullptr;
  SB_LOG(INFO) << "AAudio stream closed in " << ElapsedMs(close_start_us)
               << " ms, xrun_count=" << xrun_count;
}

aaudio_data_callback_result_t AaudioStreamController::OnAudioData(
    int generation,
    void* audio_data,
    int32_t num_frames) {
  float* dest = static_cast<float*>(audio_data);
  if (generation == 0 || generation != active_generation_.load()) {
    std::fill_n(dest, num_frames * channels_, 0.0f);
    return AAUDIO_CALLBACK_RESULT_STOP;
  }
  // If the lock isn't acquired (Flush(), Resume(), or the delegate destructor
  // is running), output silence and don't call into the delegate.
  std::unique_lock lock(callback_mutex_, std::try_to_lock);
  if (!lock.owns_lock()) {
    std::fill_n(dest, num_frames * channels_, 0.0f);
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
  }
  if (!delegate_) {
    std::fill_n(dest, num_frames * channels_, 0.0f);
    return AAUDIO_CALLBACK_RESULT_STOP;
  }
  return delegate_->OnAudioData(audio_data, num_frames);
}

void AaudioStreamController::OnAudioError(int generation,
                                          aaudio_result_t error) {
  SB_LOG(WARNING) << "AAudio pull stream error: "
                  << AAudio::ConvertResultToText(error);
  if (generation == 0 || generation != active_generation_.load() ||
      quit_.load(std::memory_order_acquire)) {
    // A late error from a stream that is closing/closed, or the delegate is
    // being destroyed.
    return;
  }
  const bool capability_changed = (error == AAUDIO_ERROR_DISCONNECTED);
  ReportError(capability_changed, "AAudio stream error");
}

void AaudioStreamController::ReportError(bool capability_changed,
                                         const std::string& message) {
  std::lock_guard lock(callback_mutex_);
  if (delegate_) {
    delegate_->ReportError(capability_changed, message);
  }
}

}  // namespace starboard
