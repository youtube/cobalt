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

#include "starboard/android/shared/aaudio_audio_sink.h"

#include <android/api-level.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <iterator>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <tuple>
#include <utility>

#include "starboard/android/shared/aaudio_loader.h"
#include "starboard/common/check_op.h"
#include "starboard/common/log.h"
#include "starboard/common/no_destructor.h"
#include "starboard/common/time.h"
#include "starboard/shared/starboard/audio_sink/audio_sink_internal.h"
#include "starboard/shared/starboard/player/job_thread.h"

namespace starboard {
namespace {

// Delays before retrying to open and start a stream (3 attempts total) before
// giving up and reporting an error.
constexpr int64_t kOpenRetryDelaysUs[] = {100'000, 200'000};
// How long AAudio isn't used for a format after it failed to open a stream.
constexpr int64_t kUnsupportedFormatRetryIntervalUs = 5 * 60 * 1'000'000LL;
// AAudio calls on the worker thread taking longer than this are logged.
constexpr int64_t kSlowStreamOperationUs = 1'000'000;
// How long the AAudio callback user data is kept after its stream is closed,
// as callbacks may still run after AAudioStream_close() before Android 12.
constexpr int64_t kCallbackHandleReleaseDelayUs = 10'000'000;

std::atomic_int g_open_failures_for_testing = 0;

int64_t ElapsedMs(int64_t start_us) {
  return (CurrentMonotonicTime() - start_us) / 1'000;
}

bool ConsumeInjectedOpenFailureForTesting() {
  int expected = g_open_failures_for_testing.load();
  while (expected > 0) {
    if (g_open_failures_for_testing.compare_exchange_weak(expected,
                                                          expected - 1)) {
      return true;
    }
  }
  return false;
}

enum class FallbackReason {
  // AAudio failed to open a stream (the format is marked unsupported).
  kOpenFailed,
  // Create() refused a format marked unsupported.
  kUnsupportedFormat,
  kCount,
};

// Logs falling back from AAudio to AudioTrack with a stable tag, once per
// reason and process, so the fallback rate can be found in field logs.
void LogFallbackOnce(FallbackReason reason) {
  static constexpr const char* kNames[] = {"open_failed", "unsupported_format"};
  static_assert(std::size(kNames) ==
                static_cast<size_t>(FallbackReason::kCount));
  static std::atomic_bool logged[static_cast<size_t>(FallbackReason::kCount)];
  const auto index = static_cast<size_t>(reason);
  if (!logged[index].exchange(true)) {
    SB_LOG(ERROR) << "AAUDIO_FALLBACK reason=" << kNames[index];
  }
}

// Formats (channels, sample rate, performance mode) for which AAudio recently
// failed to open or start a stream. Because the stream is opened
// asynchronously, the sink can't fall back to AudioTrack itself, so the failure
// is reported as a capability change (which recreates the player) and Create()
// returns nullptr for the format for |kUnsupportedFormatRetryIntervalUs|, so
// that AudioRendererSinkAndroid uses AudioTrack instead. A successful open of
// the format clears it.
class UnsupportedFormats {
 public:
  using Key = std::tuple<int, int, aaudio_performance_mode_t>;

  static UnsupportedFormats* GetInstance() {
    static NoDestructor<UnsupportedFormats> instance;
    return instance.get();
  }

  void MarkFailed(int channels,
                  int sample_rate,
                  aaudio_performance_mode_t performance_mode) {
    std::lock_guard lock(mutex_);
    failure_times_us_[{channels, sample_rate, performance_mode}] =
        CurrentMonotonicTime();
  }

  void MarkSucceeded(int channels,
                     int sample_rate,
                     aaudio_performance_mode_t performance_mode) {
    std::lock_guard lock(mutex_);
    failure_times_us_.erase({channels, sample_rate, performance_mode});
  }

  bool IsUnsupported(int channels,
                     int sample_rate,
                     aaudio_performance_mode_t performance_mode) {
    std::lock_guard lock(mutex_);
    auto iter =
        failure_times_us_.find({channels, sample_rate, performance_mode});
    if (iter == failure_times_us_.end()) {
      return false;
    }
    if (CurrentMonotonicTime() - iter->second >=
        kUnsupportedFormatRetryIntervalUs) {
      failure_times_us_.erase(iter);
      return false;
    }
    return true;
  }

  void Reset() {
    std::lock_guard lock(mutex_);
    failure_times_us_.clear();
  }

 private:
  std::mutex mutex_;
  // Guarded by |mutex_|.
  std::map<Key, int64_t> failure_times_us_;
};

// Runs the AAudio stream operations of all sinks serially on one thread. This
// keeps AAudio calls off the player threads, bounds the number of threads, and
// orders opening a stream after closing the streams of previous sinks (e.g.
// when the player is recreated), which may compete for the same output.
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

  // Waits for the tasks that are due now (not delayed ones, e.g. retries).
  void WaitForTasksDueNow() {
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

void CopyWithVolume(const float* src,
                    int num_samples,
                    float volume,
                    float* dest) {
  if (volume == 1.0f) {
    std::memcpy(dest, src, num_samples * sizeof(float));
    return;
  }
  for (int i = 0; i < num_samples; ++i) {
    dest[i] = src[i] * volume;
  }
}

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

// Owns the AAudio stream of a sink. All stream operations run on the
// StreamWorker thread, and the tasks posted there keep the controller alive.
// The sink detaches itself in its destructor (under |callback_mutex_|), after
// which callbacks output silence and never call into the sink or the renderer.
class AaudioAudioSink::StreamController
    : public std::enable_shared_from_this<StreamController> {
 public:
  StreamController(AaudioAudioSink* sink,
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
        sink_(sink) {}

  ~StreamController() {
    // The last reference may be dropped by a callback on an AAudio thread
    // (see DataCallback()), so this must stay trivial. The stream is always
    // closed on the worker thread beforehand, as the close task holds a
    // reference.
    SB_DCHECK(!stream_);
    SB_DCHECK(!handle_);
  }

  void Start() {
    StreamWorker::GetInstance()->Post(
        "open", [self = shared_from_this()] { self->OpenAndStartStream(0); },
        /*delay_us=*/0);
  }

  // Called by the sink destructor on the player thread. Never blocks on
  // AAudio: it only waits for an in-flight callback to return, then posts
  // stopping and closing the stream to the worker thread.
  void DetachSinkAndShutdown() {
    {
      std::lock_guard lock(callback_mutex_);
      sink_ = nullptr;
    }
    quit_.store(true, std::memory_order_release);
    StreamWorker::GetInstance()->Post(
        "close", [self = shared_from_this()] { self->CloseStream(); },
        /*delay_us=*/0);
  }

  std::mutex& callback_mutex() { return callback_mutex_; }

  int open_count() const { return open_count_.load(); }

  aaudio_data_callback_result_t SimulateAudioData(void* audio_data,
                                                  int32_t num_frames) {
    return OnAudioData(active_generation_.load(), audio_data, num_frames);
  }

  void SimulateError(aaudio_result_t error) {
    OnAudioError(active_generation_.load(), error);
  }

 private:
  // The AAudio callback user data. It only holds a weak reference, so the
  // controller can be destroyed while AAudio may still call back (before
  // Android 12, callbacks may run after AAudioStream_close(), see
  // CloseStream()); it is released |kCallbackHandleReleaseDelayUs| after its
  // stream is closed.
  struct CallbackHandle {
    std::weak_ptr<StreamController> controller;
    // Identifies the stream, to ignore callbacks from closed/replaced streams.
    int generation;
    int channels;
  };

  void MarkFormatFailed() {
    SB_LOG(ERROR) << "Falling back to AudioTrack for channels=" << channels_
                  << ", rate=" << sample_rate_ << ", requested_perf_mode="
                  << PerformanceModeToString(performance_mode_) << " for "
                  << kUnsupportedFormatRetryIntervalUs / 1'000'000 << " s.";
    LogFallbackOnce(FallbackReason::kOpenFailed);
    UnsupportedFormats::GetInstance()->MarkFailed(channels_, sample_rate_,
                                                  performance_mode_);
  }

  static aaudio_data_callback_result_t DataCallback(AAudioStream* /*stream*/,
                                                    void* user_data,
                                                    void* audio_data,
                                                    int32_t num_frames) {
    auto* handle = static_cast<CallbackHandle*>(user_data);
    std::shared_ptr<StreamController> controller = handle->controller.lock();
    if (!controller) {
      std::fill_n(static_cast<float*>(audio_data),
                  num_frames * handle->channels, 0.0f);
      return AAUDIO_CALLBACK_RESULT_STOP;
    }
    return controller->OnAudioData(handle->generation, audio_data, num_frames);
  }

  static void ErrorCallback(AAudioStream* /*stream*/,
                            void* user_data,
                            aaudio_result_t error) {
    auto* handle = static_cast<CallbackHandle*>(user_data);
    if (std::shared_ptr<StreamController> controller =
            handle->controller.lock()) {
      controller->OnAudioError(handle->generation, error);
    }
  }

  void OnAudioError(int generation, aaudio_result_t error) {
    SB_LOG(WARNING) << "AAudio pull stream error: "
                    << AAudio::ConvertResultToText(error);
    if (generation == 0 || generation != active_generation_.load() ||
        quit_.load(std::memory_order_acquire)) {
      // A late error from a stream that is closing/closed, or the sink is
      // being destroyed.
      return;
    }
    const bool capability_changed = (error == AAUDIO_ERROR_DISCONNECTED);
    ReportError(capability_changed, "AAudio stream error");
  }

  // Runs on the worker thread. Retries are posted with a delay so that the
  // worker thread isn't blocked during the backoff.
  void OpenAndStartStream(int attempt) {
    if (quit_.load(std::memory_order_acquire)) {
      return;
    }
    const aaudio_result_t result = TryOpenAndStartStream();
    if (result == AAUDIO_OK) {
      if (!quit_.load(std::memory_order_acquire)) {
        UnsupportedFormats::GetInstance()->MarkSucceeded(
            channels_, sample_rate_, performance_mode_);
      }
      return;
    }
    const int max_retries = static_cast<int>(std::size(kOpenRetryDelaysUs));
    if (attempt < max_retries && !quit_.load(std::memory_order_acquire)) {
      StreamWorker::GetInstance()->Post(
          "open_retry",
          [self = shared_from_this(), attempt] {
            self->OpenAndStartStream(attempt + 1);
          },
          kOpenRetryDelaysUs[attempt]);
      return;
    }
    if (quit_.load(std::memory_order_acquire)) {
      return;
    }
    const std::string result_text = AAudio::ConvertResultToText(result);
    SB_LOG(ERROR) << "Failed to open AAudio stream: " << result_text;
    MarkFormatFailed();
    ReportError(/*capability_changed=*/true,
                "AAudio stream open failed (" + result_text +
                    "), falling back to AudioTrack");
  }

  // Runs on the worker thread.
  aaudio_result_t TryOpenAndStartStream() {
    SB_DCHECK(!stream_);

    if (ConsumeInjectedOpenFailureForTesting()) {
      return AAUDIO_ERROR_UNAVAILABLE;
    }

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
    // Callbacks are only forwarded to the sink for the active stream. Publish
    // the generation before opening the stream so that an error delivered
    // during or right after StreamBuilder_OpenStream() isn't ignored.
    active_generation_.store(handle->generation);

    AAudio::StreamBuilder_SetDirection(builder.get(), AAUDIO_DIRECTION_OUTPUT);
    AAudio::StreamBuilder_SetSampleRate(builder.get(), sample_rate_);
    AAudio::StreamBuilder_SetChannelCount(builder.get(), channels_);
    AAudio::StreamBuilder_SetFormat(builder.get(), AAUDIO_FORMAT_PCM_FLOAT);
    AAudio::StreamBuilder_SetSharingMode(builder.get(),
                                         AAUDIO_SHARING_MODE_SHARED);
    AAudio::StreamBuilder_SetPerformanceMode(builder.get(), performance_mode_);
    AAudio::StreamBuilder_SetUsage(
        builder.get(),
        is_web_audio_ ? AAUDIO_USAGE_NOTIFICATION : AAUDIO_USAGE_MEDIA);
    AAudio::StreamBuilder_SetContentType(
        builder.get(),
        is_web_audio_ ? AAUDIO_CONTENT_TYPE_MUSIC : AAUDIO_CONTENT_TYPE_MOVIE);
    AAudio::StreamBuilder_SetDataCallback(builder.get(), &DataCallback, handle);
    AAudio::StreamBuilder_SetErrorCallback(builder.get(), &ErrorCallback,
                                           handle);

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
      // The sink was destroyed while OpenStream() was in flight. Close without
      // calling requestStart()/requestStop() on a brand-new stream.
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
    SB_LOG(INFO) << "AaudioAudioSink (Pull Mode) created: channels="
                 << channels_ << ", rate=" << sample_rate_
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

  // Runs on the worker thread.
  void CloseStream() {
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

  aaudio_data_callback_result_t OnAudioData(int generation,
                                            void* audio_data,
                                            int32_t num_frames) {
    float* dest = static_cast<float*>(audio_data);
    if (generation == 0 || generation != active_generation_.load()) {
      std::fill_n(dest, num_frames * channels_, 0.0f);
      return AAUDIO_CALLBACK_RESULT_STOP;
    }
    // If the lock isn't acquired (Flush(), Resume(), or the sink destructor is
    // running), output silence and don't call into the sink.
    std::unique_lock lock(callback_mutex_, std::try_to_lock);
    if (!lock.owns_lock()) {
      std::fill_n(dest, num_frames * channels_, 0.0f);
      return AAUDIO_CALLBACK_RESULT_CONTINUE;
    }
    if (!sink_) {
      std::fill_n(dest, num_frames * channels_, 0.0f);
      return AAUDIO_CALLBACK_RESULT_STOP;
    }
    return sink_->OnAudioData(audio_data, num_frames);
  }

  void ReportError(bool capability_changed, const std::string& message) {
    std::lock_guard lock(callback_mutex_);
    if (sink_) {
      sink_->ReportError(capability_changed, message);
    }
  }

  const int channels_;
  const int sample_rate_;
  const int frames_per_channel_;
  const bool is_web_audio_;
  const aaudio_performance_mode_t performance_mode_;

  // Guards |sink_| and the sink's |flushed_|. Held while calling into the
  // sink, so DetachSinkAndShutdown() waits for in-flight callbacks.
  std::mutex callback_mutex_;
  AaudioAudioSink* sink_;  // Guarded by |callback_mutex_|.

  std::atomic_bool quit_ = false;
  // Generation of the stream whose callbacks are forwarded to the sink, 0 if
  // none.
  std::atomic_int active_generation_ = 0;
  std::atomic_int open_count_ = 0;

  // Only accessed on the worker thread.
  AAudioStream* stream_ = nullptr;
  bool stream_started_ = false;
  CallbackHandle* handle_ = nullptr;
  int last_generation_ = 0;
  int64_t delay_before_close_us_ = 0;
};

// static
bool AaudioAudioSink::IsSupported(SbMediaAudioSampleType sample_type) {
  return sample_type == kSbMediaAudioSampleTypeFloat32 &&
         android_get_device_api_level() >= 28 && AAudio::Load();
}

// static
std::unique_ptr<AaudioAudioSink> AaudioAudioSink::Create(
    int channels,
    int sample_rate,
    SbMediaAudioSampleType sample_type,
    SbAudioSinkFrameBuffers frame_buffers,
    int frames_per_channel,
    Callbacks callbacks,
    bool is_web_audio,
    void* context,
    aaudio_performance_mode_t performance_mode) {
  if (sample_type != kSbMediaAudioSampleTypeFloat32) {
    SB_LOG(WARNING) << "AaudioAudioSink only supports Float32 sample type.";
    return nullptr;
  }
  if (!AAudio::Load()) {
    SB_LOG(WARNING) << "AAudio library is not available.";
    return nullptr;
  }
  if (UnsupportedFormats::GetInstance()->IsUnsupported(channels, sample_rate,
                                                       performance_mode)) {
    SB_LOG(WARNING) << "AAudio recently failed with channels=" << channels
                    << ", rate=" << sample_rate << ", requested_perf_mode="
                    << PerformanceModeToString(performance_mode) << ".";
    LogFallbackOnce(FallbackReason::kUnsupportedFormat);
    return nullptr;
  }

  auto sink = std::make_unique<AaudioAudioSink>(
      PassKey<AaudioAudioSink>(), channels, frame_buffers, frames_per_channel,
      callbacks, context);
  // Not std::make_shared(), so that the memory of the controller is freed
  // even while weak references from callback handles remain.
  sink->controller_ = std::shared_ptr<StreamController>(
      new StreamController(sink.get(), channels, sample_rate,
                           frames_per_channel, is_web_audio, performance_mode));
  sink->controller_->Start();

  SB_LOG(INFO) << "AaudioAudioSink (Pull Mode) creating asynchronously: "
               << "channels=" << channels << ", rate=" << sample_rate
               << ", sink_buffer_size=" << frames_per_channel
               << ", requested_perf_mode="
               << PerformanceModeToString(performance_mode);
  return sink;
}

AaudioAudioSink::AaudioAudioSink(PassKey<AaudioAudioSink>,
                                 int channels,
                                 SbAudioSinkFrameBuffers frame_buffers,
                                 int frames_per_channel,
                                 Callbacks callbacks,
                                 void* context)
    : channels_(channels),
      frame_buffer_(frame_buffers[0]),
      frames_per_channel_(frames_per_channel),
      callbacks_(callbacks),
      context_(context) {
  SB_CHECK(callbacks_.update_source_status);
  SB_CHECK(callbacks_.consume_frames);
  SB_CHECK(frame_buffer_);
}

AaudioAudioSink::~AaudioAudioSink() {
  if (controller_) {
    // Waits only for an in-flight callback to return. The stream is stopped
    // and closed asynchronously on the worker thread, so this doesn't block
    // on AAudio. Must run before other members are destroyed.
    controller_->DetachSinkAndShutdown();
  }
}

void AaudioAudioSink::SetPlaybackRate(double playback_rate) {
  // AaudioAudioSink only supports 0.0 (pause) and 1.0 (play). Variable playback
  // rates (e.g. 0.5x, 1.25x, 2.0x) are time-stretched upstream by
  // AudioRendererPcm using Sonic since AllowDirectPlaybackRateSetting() returns
  // false.
  SB_CHECK(playback_rate == 0.0 || playback_rate == 1.0);
  playback_rate_.store(static_cast<float>(playback_rate),
                       std::memory_order_relaxed);
}

void AaudioAudioSink::SetVolume(double volume) {
  volume_.store(static_cast<float>(volume), std::memory_order_relaxed);
}

bool AaudioAudioSink::Flush() {
  // Acquire the callback mutex to wait for any in-flight OnAudioData() call.
  std::lock_guard lock(controller_->callback_mutex());
  flushed_ = true;
  return true;
}

void AaudioAudioSink::Resume() {
  std::lock_guard lock(controller_->callback_mutex());
  flushed_ = false;
}

void AaudioAudioSink::SetStartTime(int64_t /*start_time_us*/) {
  // Unused: AaudioAudioSink does not support tunnel mode, which is the only
  // consumer of start_time_us.
}

aaudio_data_callback_result_t AaudioAudioSink::SimulateAudioDataForTesting(
    void* audio_data,
    int32_t num_frames) {
  return controller_->SimulateAudioData(audio_data, num_frames);
}

void AaudioAudioSink::SimulateErrorForTesting(aaudio_result_t error) {
  controller_->SimulateError(error);
}

int AaudioAudioSink::GetStreamOpenCountForTesting() const {
  return controller_->open_count();
}

// static
void AaudioAudioSink::SetOpenFailuresForTesting(int count) {
  g_open_failures_for_testing.store(count);
}

// static
void AaudioAudioSink::ResetUnsupportedFormatsForTesting() {
  UnsupportedFormats::GetInstance()->Reset();
}

// static
void AaudioAudioSink::WaitForPendingStreamOperationsForTesting() {
  StreamWorker::GetInstance()->WaitForTasksDueNow();
}

// TODO: b/561166288 - Add unit tests for OnAudioData() (ring buffer
// wrap-around, underrun padding, volume, and pause).
aaudio_data_callback_result_t AaudioAudioSink::OnAudioData(void* audio_data,
                                                           int32_t num_frames) {
  float* dest = static_cast<float*>(audio_data);

  // If the sink is flushed, output silence and skip update_source_status() and
  // consume_frames() until Resume() clears it so callbacks during seek never
  // consume stale pre-seek frames.
  if (flushed_) {
    WriteSilence(dest, num_frames);
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
  }

  int frames_in_buffer = 0;
  int offset_in_frames = 0;
  bool is_playing = false;
  bool is_eos_reached = false;

  callbacks_.update_source_status(&frames_in_buffer, &offset_in_frames,
                                  &is_playing, &is_eos_reached, context_);

  const bool is_paused = playback_rate_.load(std::memory_order_relaxed) == 0.0f;
  if (!is_playing || is_paused || frames_in_buffer <= 0) {
    WriteSilence(dest, num_frames);
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
  }

  // On underrun, play what's available and pad the rest with silence.
  const int frames_to_copy = std::min<int>(num_frames, frames_in_buffer);
  CopyFromFrameBuffer(offset_in_frames, frames_to_copy,
                      volume_.load(std::memory_order_relaxed), dest);
  WriteSilence(dest + frames_to_copy * channels_, num_frames - frames_to_copy);

  // TODO: b/561166288 - Frames are reported as consumed when copied, not when
  // presented, so media time leads actual output by the output latency. Report
  // presented frames via Stream_GetTimestamp(), like AudioTrackAudioSink.
  callbacks_.consume_frames(frames_to_copy, CurrentMonotonicTime(), context_);
  return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

// TODO: b/561166288 - When the output device changes (e.g. speaker to
// Bluetooth), AAudio may reroute without AAUDIO_ERROR_DISCONNECTED, so the
// stream isn't reopened and media time isn't resynced to the new latency.
// Detect it and flush, like AudioTrackAudioSink does on
// AudioDeviceChange::kResetAndContinue.
void AaudioAudioSink::ReportError(bool capability_changed,
                                  const std::string& message) {
  if (!callbacks_.error) {
    return;
  }
  callbacks_.error(capability_changed, message, context_);
}

void AaudioAudioSink::CopyFromFrameBuffer(int offset_in_frames,
                                          int num_frames,
                                          float volume,
                                          float* dest) const {
  SB_CHECK_GE(offset_in_frames, 0);
  SB_CHECK_LT(offset_in_frames, frames_per_channel_);
  SB_CHECK_LE(num_frames, frames_per_channel_);

  const float* src = static_cast<const float*>(frame_buffer_);
  const int frames_before_wrap =
      std::min(num_frames, frames_per_channel_ - offset_in_frames);
  const int frames_after_wrap = num_frames - frames_before_wrap;

  CopyWithVolume(src + offset_in_frames * channels_,
                 frames_before_wrap * channels_, volume, dest);
  if (frames_after_wrap <= 0) {
    return;
  }
  CopyWithVolume(src, frames_after_wrap * channels_, volume,
                 dest + frames_before_wrap * channels_);
}

void AaudioAudioSink::WriteSilence(float* dest, int num_frames) const {
  std::fill_n(dest, num_frames * channels_, 0.0f);
}

}  // namespace starboard
