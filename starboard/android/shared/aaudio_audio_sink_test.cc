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

#include <aaudio/AAudio.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "starboard/android/shared/aaudio_loader.h"
#include "starboard/common/log.h"
#include "starboard/common/time.h"
#include "starboard/media.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace starboard {
namespace {

constexpr int kChannels = 2;
constexpr int kSampleRate = 48000;
constexpr int kFramesPerChannel = 16384;
constexpr int64_t kWaitTimeoutUs = 3'000'000;

struct FakeRenderer {
  static void UpdateSourceStatus(int* frames_in_buffer,
                                 int* offset_in_frames,
                                 bool* is_playing,
                                 bool* is_eos_reached,
                                 void* context) {
    auto* renderer = static_cast<FakeRenderer*>(context);
    EXPECT_FALSE(renderer->sink_destroyed.load());
    *frames_in_buffer = kFramesPerChannel;
    *offset_in_frames = 0;
    *is_playing = true;
    *is_eos_reached = false;
    renderer->update_source_status_count.fetch_add(1);
  }

  static void ConsumeFrames(int frames_consumed,
                            int64_t /*frames_consumed_at*/,
                            void* context) {
    auto* renderer = static_cast<FakeRenderer*>(context);
    EXPECT_FALSE(renderer->sink_destroyed.load());
    renderer->frames_consumed.fetch_add(frames_consumed);
  }

  static void OnError(bool capability_changed,
                      const std::string& /*error_message*/,
                      void* context) {
    auto* renderer = static_cast<FakeRenderer*>(context);
    EXPECT_FALSE(renderer->sink_destroyed.load());
    renderer->last_error_capability_changed.store(capability_changed);
    renderer->error_count.fetch_add(1);
  }

  std::atomic_bool sink_destroyed = false;
  std::atomic_int update_source_status_count = 0;
  std::atomic<int64_t> frames_consumed = 0;
  std::atomic_int error_count = 0;
  std::atomic_bool last_error_capability_changed = false;
};

bool WaitFor(const std::function<bool()>& condition) {
  const int64_t deadline = CurrentMonotonicTime() + kWaitTimeoutUs;
  while (CurrentMonotonicTime() < deadline) {
    if (condition()) {
      return true;
    }
    usleep(5'000);
  }
  return condition();
}

class ScopedBufferSizeInterceptor {
 public:
  explicit ScopedBufferSizeInterceptor(aaudio_performance_mode_t forced_mode)
      : orig_get_perf_mode_(AAudio::Stream_GetPerformanceMode),
        orig_set_buf_size_(AAudio::Stream_SetBufferSizeInFrames),
        forced_mode_(forced_mode) {
    SB_CHECK(!s_instance_);
    s_instance_ = this;
    AAudio::Stream_GetPerformanceMode = &GetPerformanceMode;
    AAudio::Stream_SetBufferSizeInFrames = &SetBufferSizeInFrames;
  }

  ScopedBufferSizeInterceptor(const ScopedBufferSizeInterceptor&) = delete;
  ScopedBufferSizeInterceptor& operator=(const ScopedBufferSizeInterceptor&) =
      delete;
  ScopedBufferSizeInterceptor(ScopedBufferSizeInterceptor&&) = delete;
  ScopedBufferSizeInterceptor& operator=(ScopedBufferSizeInterceptor&&) =
      delete;

  ~ScopedBufferSizeInterceptor() {
    // Drain any in-flight async stream open/close before restoring globals.
    AaudioAudioSink::WaitForPendingStreamOperationsForTesting();
    AAudio::Stream_GetPerformanceMode = orig_get_perf_mode_;
    AAudio::Stream_SetBufferSizeInFrames = orig_set_buf_size_;
    s_instance_ = nullptr;
  }

  int32_t last_burst_frames() const { return last_burst_frames_.load(); }
  std::optional<int32_t> last_requested_buf_size() const {
    return last_requested_buf_size_.load();
  }

 private:
  static aaudio_performance_mode_t GetPerformanceMode(AAudioStream* stream) {
    s_instance_->last_burst_frames_.store(
        AAudio::Stream_GetFramesPerBurst(stream));
    return s_instance_->forced_mode_;
  }

  static aaudio_result_t SetBufferSizeInFrames(AAudioStream* stream,
                                               int32_t num_frames) {
    s_instance_->last_requested_buf_size_.store(num_frames);
    return s_instance_->orig_set_buf_size_(stream, num_frames);
  }

  static ScopedBufferSizeInterceptor* s_instance_;

  aaudio_performance_mode_t (*orig_get_perf_mode_)(AAudioStream*);
  aaudio_result_t (*orig_set_buf_size_)(AAudioStream*, int32_t);
  const aaudio_performance_mode_t forced_mode_;
  std::atomic<int32_t> last_burst_frames_ = 0;
  std::atomic<std::optional<int32_t>> last_requested_buf_size_;
};

ScopedBufferSizeInterceptor* ScopedBufferSizeInterceptor::s_instance_ = nullptr;

class ScopedStreamLifecycleInterceptor {
 public:
  ScopedStreamLifecycleInterceptor(aaudio_result_t open_result,
                                   aaudio_result_t start_result,
                                   bool block_in_open)
      : orig_open_(AAudio::StreamBuilder_OpenStream),
        orig_start_(AAudio::Stream_RequestStart),
        orig_stop_(AAudio::Stream_RequestStop),
        orig_close_(AAudio::Stream_Close),
        open_result_(open_result),
        start_result_(start_result),
        block_in_open_(block_in_open) {
    SB_CHECK(!s_instance_);
    s_instance_ = this;
    AAudio::StreamBuilder_OpenStream = &OpenStream;
    AAudio::Stream_RequestStart = &RequestStart;
    AAudio::Stream_RequestStop = &RequestStop;
    AAudio::Stream_Close = &Close;
  }

  ScopedStreamLifecycleInterceptor(const ScopedStreamLifecycleInterceptor&) =
      delete;
  ScopedStreamLifecycleInterceptor& operator=(
      const ScopedStreamLifecycleInterceptor&) = delete;
  ScopedStreamLifecycleInterceptor(ScopedStreamLifecycleInterceptor&&) = delete;
  ScopedStreamLifecycleInterceptor& operator=(
      ScopedStreamLifecycleInterceptor&&) = delete;

  ~ScopedStreamLifecycleInterceptor() {
    Release();
    AaudioAudioSink::WaitForPendingStreamOperationsForTesting();
    AAudio::StreamBuilder_OpenStream = orig_open_;
    AAudio::Stream_RequestStart = orig_start_;
    AAudio::Stream_RequestStop = orig_stop_;
    AAudio::Stream_Close = orig_close_;
    s_instance_ = nullptr;
  }

  bool WaitUntilOpened() {
    std::unique_lock lock(mutex_);
    return cv_.wait_for(lock, std::chrono::seconds(3),
                        [this] { return opened_; });
  }

  void Release() {
    {
      std::lock_guard lock(mutex_);
      released_ = true;
    }
    cv_.notify_all();
  }

  int start_calls() const { return start_calls_.load(); }
  int stop_calls() const { return stop_calls_.load(); }
  int close_calls() const { return close_calls_.load(); }

 private:
  static aaudio_result_t OpenStream(AAudioStreamBuilder* builder,
                                    AAudioStream** stream) {
    if (s_instance_->open_result_ != AAUDIO_OK) {
      return s_instance_->open_result_;
    }
    const aaudio_result_t result = s_instance_->orig_open_(builder, stream);
    std::unique_lock lock(s_instance_->mutex_);
    s_instance_->opened_ = true;
    s_instance_->cv_.notify_all();
    if (s_instance_->block_in_open_) {
      s_instance_->cv_.wait_for(lock, std::chrono::seconds(3),
                                [] { return s_instance_->released_; });
    }
    return result;
  }

  static aaudio_result_t RequestStart(AAudioStream* stream) {
    s_instance_->start_calls_.fetch_add(1);
    if (s_instance_->start_result_ != AAUDIO_OK) {
      return s_instance_->start_result_;
    }
    return s_instance_->orig_start_(stream);
  }

  static aaudio_result_t RequestStop(AAudioStream* stream) {
    s_instance_->stop_calls_.fetch_add(1);
    return s_instance_->orig_stop_(stream);
  }

  static aaudio_result_t Close(AAudioStream* stream) {
    s_instance_->close_calls_.fetch_add(1);
    return s_instance_->orig_close_(stream);
  }

  static ScopedStreamLifecycleInterceptor* s_instance_;

  aaudio_result_t (*orig_open_)(AAudioStreamBuilder*, AAudioStream**);
  aaudio_result_t (*orig_start_)(AAudioStream*);
  aaudio_result_t (*orig_stop_)(AAudioStream*);
  aaudio_result_t (*orig_close_)(AAudioStream*);
  const aaudio_result_t open_result_;
  const aaudio_result_t start_result_;
  const bool block_in_open_;
  std::mutex mutex_;
  std::condition_variable cv_;
  bool opened_ = false;
  bool released_ = false;
  std::atomic_int start_calls_ = 0;
  std::atomic_int stop_calls_ = 0;
  std::atomic_int close_calls_ = 0;
};

ScopedStreamLifecycleInterceptor*
    ScopedStreamLifecycleInterceptor::s_instance_ = nullptr;

class AaudioAudioSinkTest : public ::testing::Test {
 protected:
  void SetUp() override {
    if (!AaudioAudioSink::IsSupported(kSbMediaAudioSampleTypeFloat32)) {
      GTEST_SKIP() << "AAudio isn't supported.";
    }
    buffer_.assign(kFramesPerChannel * kChannels, 0.0f);
    frame_buffers_[0] = buffer_.data();
    // Skip on emulators or devices without a working AAudio output: either
    // the stream can't be opened, or it opens but never requests data.
    FakeRenderer probe;
    auto sink = CreateSink(&probe, kSampleRate);
    const bool has_output =
        sink && WaitForFramesConsumed(&probe, /*min_frames=*/1);
    sink.reset();
    probe.sink_destroyed.store(true);
    AaudioAudioSink::WaitForPendingStreamOperationsForTesting();
    if (!has_output) {
      GTEST_SKIP() << "No working AAudio output.";
    }
  }

  void TearDown() override {
    // Don't leave stream operations running into the next test.
    AaudioAudioSink::WaitForPendingStreamOperationsForTesting();
  }

  std::unique_ptr<AaudioAudioSink> CreateSink(FakeRenderer* renderer,
                                              int sample_rate) {
    return AaudioAudioSink::Create(
        kChannels, sample_rate, kSbMediaAudioSampleTypeFloat32, frame_buffers_,
        kFramesPerChannel,
        {&FakeRenderer::UpdateSourceStatus, &FakeRenderer::ConsumeFrames,
         &FakeRenderer::OnError},
        /*is_web_audio=*/false, renderer, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
  }

  void DestroySink(std::unique_ptr<AaudioAudioSink> sink) {
    sink.reset();
    renderer_.sink_destroyed.store(true);
  }

  bool WaitForFramesConsumed(FakeRenderer* renderer, int64_t min_frames) {
    return WaitFor(
        [&] { return renderer->frames_consumed.load() >= min_frames; });
  }

  bool WaitForOpenCount(const AaudioAudioSink& sink, int count) {
    return WaitFor(
        [&] { return sink.GetStreamOpenCountForTesting() >= count; });
  }

  FakeRenderer renderer_;
  std::vector<float> buffer_;
  void* frame_buffers_[1] = {};
};

TEST_F(AaudioAudioSinkTest, SetsTwoBurstsWhenLowLatencyIsNegotiated) {
  ScopedBufferSizeInterceptor interceptor(AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
  auto sink = CreateSink(&renderer_, kSampleRate);
  ASSERT_TRUE(sink);
  ASSERT_TRUE(WaitForOpenCount(*sink, /*count=*/1));
  ASSERT_GT(interceptor.last_burst_frames(), 0);
  EXPECT_EQ(interceptor.last_requested_buf_size(),
            interceptor.last_burst_frames() * 2);
  DestroySink(std::move(sink));
}

TEST_F(AaudioAudioSinkTest, KeepsDefaultBufferSizeWhenNoneIsNegotiated) {
  ScopedBufferSizeInterceptor interceptor(AAUDIO_PERFORMANCE_MODE_NONE);
  auto sink = CreateSink(&renderer_, kSampleRate);
  ASSERT_TRUE(sink);
  ASSERT_TRUE(WaitForOpenCount(*sink, /*count=*/1));
  EXPECT_EQ(interceptor.last_requested_buf_size(), std::nullopt);
  DestroySink(std::move(sink));
}

TEST_F(AaudioAudioSinkTest, LowLatencyFallback44100HzPlaysAtSampleRate) {
  constexpr int kSampleRate44100 = 44100;
  auto sink = CreateSink(&renderer_, kSampleRate44100);
  ASSERT_TRUE(sink);
  ASSERT_TRUE(WaitForFramesConsumed(&renderer_, /*min_frames=*/1));
  usleep(300'000);

  const int64_t start_frames = renderer_.frames_consumed.load();
  const int64_t start_us = CurrentMonotonicTime();
  usleep(2'000'000);
  const int64_t elapsed_us = CurrentMonotonicTime() - start_us;
  const int64_t rate = (renderer_.frames_consumed.load() - start_frames) *
                       1'000'000 / elapsed_us;
  SB_LOG(INFO) << "44.1 kHz frames consumed per second: " << rate;
  EXPECT_GT(rate, kSampleRate44100 * 95 / 100);
  EXPECT_LT(rate, kSampleRate44100 * 107 / 100);
  EXPECT_EQ(renderer_.error_count.load(), 0);
  DestroySink(std::move(sink));
}

TEST_F(AaudioAudioSinkTest, FlushStopsConsumptionUntilResume) {
  auto sink = CreateSink(&renderer_, kSampleRate);
  ASSERT_TRUE(sink);
  ASSERT_TRUE(WaitForFramesConsumed(&renderer_, /*min_frames=*/1));

  ASSERT_TRUE(sink->Flush());
  const int64_t consumed_at_flush = renderer_.frames_consumed.load();
  const int updates_at_flush = renderer_.update_source_status_count.load();
  // Multiple AAudio callbacks fire during this window; none may touch the
  // renderer or consume pre-seek frames until Resume() is called.
  usleep(200'000);
  EXPECT_EQ(renderer_.frames_consumed.load(), consumed_at_flush);
  EXPECT_EQ(renderer_.update_source_status_count.load(), updates_at_flush);

  sink->Resume();
  EXPECT_TRUE(WaitForFramesConsumed(&renderer_, consumed_at_flush + 1));
  EXPECT_EQ(renderer_.error_count.load(), 0);
  DestroySink(std::move(sink));
}

TEST_F(AaudioAudioSinkTest, OutputsSilenceWhileFlushed) {
  constexpr int kFramesPerCallback = 256;
  // Non-zero frames, so that frames copied from the buffer aren't silence.
  std::fill(buffer_.begin(), buffer_.end(), 0.01f);
  auto sink = CreateSink(&renderer_, kSampleRate);
  ASSERT_TRUE(sink);
  ASSERT_TRUE(WaitForFramesConsumed(&renderer_, /*min_frames=*/1));

  ASSERT_TRUE(sink->Flush());
  const int64_t consumed_at_flush = renderer_.frames_consumed.load();
  const int updates_at_flush = renderer_.update_source_status_count.load();

  // Every callback while flushed outputs silence, not only the first one.
  for (int i = 0; i < 5; ++i) {
    std::vector<float> output(kFramesPerCallback * kChannels, 1.0f);
    EXPECT_EQ(
        sink->SimulateAudioDataForTesting(output.data(), kFramesPerCallback),
        AAUDIO_CALLBACK_RESULT_CONTINUE);
    EXPECT_EQ(std::count(output.begin(), output.end(), 0.0f),
              static_cast<std::ptrdiff_t>(output.size()))
        << "callback " << i;
  }
  EXPECT_EQ(renderer_.frames_consumed.load(), consumed_at_flush);
  EXPECT_EQ(renderer_.update_source_status_count.load(), updates_at_flush);
  DestroySink(std::move(sink));
}

TEST_F(AaudioAudioSinkTest, RepeatedFlushAndResumeResumesConsumption) {
  auto sink = CreateSink(&renderer_, kSampleRate);
  ASSERT_TRUE(sink);
  // Flushed before the stream finishes opening; must stay silent once opened.
  ASSERT_TRUE(sink->Flush());
  ASSERT_TRUE(WaitForOpenCount(*sink, /*count=*/1));
  usleep(100'000);
  EXPECT_EQ(renderer_.frames_consumed.load(), 0);
  sink->Resume();
  ASSERT_TRUE(WaitForFramesConsumed(&renderer_, /*min_frames=*/1));

  for (int i = 0; i < 3; ++i) {
    SCOPED_TRACE(i);
    ASSERT_TRUE(sink->Flush());
    const int64_t consumed_at_flush = renderer_.frames_consumed.load();
    const int updates_at_flush = renderer_.update_source_status_count.load();
    usleep(100'000);
    EXPECT_EQ(renderer_.frames_consumed.load(), consumed_at_flush);
    EXPECT_EQ(renderer_.update_source_status_count.load(), updates_at_flush);

    sink->Resume();
    ASSERT_TRUE(WaitForFramesConsumed(&renderer_, consumed_at_flush + 1));
  }
  EXPECT_EQ(sink->GetStreamOpenCountForTesting(), 1);
  EXPECT_EQ(renderer_.error_count.load(), 0);
  DestroySink(std::move(sink));
}

TEST_F(AaudioAudioSinkTest, CreateAndDestroyDontBlock) {
  const int64_t create_start_us = CurrentMonotonicTime();
  auto sink = CreateSink(&renderer_, kSampleRate);
  const int64_t create_duration_us = CurrentMonotonicTime() - create_start_us;
  ASSERT_TRUE(sink);
  // Opening and starting an AAudio stream takes tens to hundreds of ms, which
  // must not happen in Create(). Use a loose bound to avoid flakiness.
  EXPECT_LT(create_duration_us, 20'000);

  ASSERT_TRUE(WaitForFramesConsumed(&renderer_, /*min_frames=*/1));

  const int64_t destroy_start_us = CurrentMonotonicTime();
  DestroySink(std::move(sink));
  EXPECT_LT(CurrentMonotonicTime() - destroy_start_us, 20'000);

  // No callbacks after destruction (checked in FakeRenderer).
  const int update_count = renderer_.update_source_status_count.load();
  AaudioAudioSink::WaitForPendingStreamOperationsForTesting();
  usleep(100'000);
  EXPECT_EQ(renderer_.update_source_status_count.load(), update_count);
  EXPECT_EQ(renderer_.error_count.load(), 0);
}

TEST_F(AaudioAudioSinkTest, DestroyImmediatelyAfterCreate) {
  for (int i = 0; i < 5; ++i) {
    auto sink = CreateSink(&renderer_, kSampleRate);
    ASSERT_TRUE(sink);
    sink.reset();
  }
  renderer_.sink_destroyed.store(true);
  // No callbacks may reach the renderer while the streams are opened (if at
  // all) and closed.
  AaudioAudioSink::WaitForPendingStreamOperationsForTesting();
  EXPECT_EQ(renderer_.error_count.load(), 0);
}

TEST_F(AaudioAudioSinkTest, NonDisconnectErrorIsReported) {
  auto sink = CreateSink(&renderer_, kSampleRate);
  ASSERT_TRUE(sink);
  ASSERT_TRUE(WaitForFramesConsumed(&renderer_, /*min_frames=*/1));

  sink->SimulateErrorForTesting(AAUDIO_ERROR_INTERNAL);
  EXPECT_EQ(renderer_.error_count.load(), 1);
  EXPECT_FALSE(renderer_.last_error_capability_changed.load());

  DestroySink(std::move(sink));
}

TEST_F(AaudioAudioSinkTest, OpenFailureReportsCapabilityChanged) {
  ScopedStreamLifecycleInterceptor interceptor(
      /*open_result=*/AAUDIO_ERROR_UNAVAILABLE,
      /*start_result=*/AAUDIO_OK, /*block_in_open=*/false);
  auto sink = CreateSink(&renderer_, kSampleRate);
  ASSERT_TRUE(sink);
  ASSERT_TRUE(WaitFor([&] { return renderer_.error_count.load() == 1; }));
  EXPECT_TRUE(renderer_.last_error_capability_changed.load());
  EXPECT_EQ(interceptor.start_calls(), 0);
  EXPECT_EQ(interceptor.stop_calls(), 0);
  EXPECT_EQ(interceptor.close_calls(), 0);
  DestroySink(std::move(sink));
}

TEST_F(AaudioAudioSinkTest, StartFailureClosesWithoutStopAndReportsError) {
  ScopedStreamLifecycleInterceptor interceptor(
      /*open_result=*/AAUDIO_OK,
      /*start_result=*/AAUDIO_ERROR_UNAVAILABLE, /*block_in_open=*/false);
  auto sink = CreateSink(&renderer_, kSampleRate);
  ASSERT_TRUE(sink);
  ASSERT_TRUE(WaitFor([&] { return renderer_.error_count.load() == 1; }));
  EXPECT_TRUE(renderer_.last_error_capability_changed.load());
  EXPECT_EQ(interceptor.start_calls(), 1);
  EXPECT_EQ(interceptor.stop_calls(), 0);
  EXPECT_EQ(interceptor.close_calls(), 1);
  EXPECT_EQ(sink->GetStreamOpenCountForTesting(), 0);
  DestroySink(std::move(sink));
}

TEST_F(AaudioAudioSinkTest, DestroyDuringOpenSkipsStartAndStop) {
  ScopedStreamLifecycleInterceptor gate(/*open_result=*/AAUDIO_OK,
                                        /*start_result=*/AAUDIO_OK,
                                        /*block_in_open=*/true);
  auto sink = CreateSink(&renderer_, kSampleRate);
  ASSERT_TRUE(sink);
  ASSERT_TRUE(gate.WaitUntilOpened());

  // Destroy the sink while OpenStream() is still in flight on aaudio_worker.
  DestroySink(std::move(sink));
  gate.Release();
  AaudioAudioSink::WaitForPendingStreamOperationsForTesting();

  EXPECT_EQ(gate.start_calls(), 0);
  EXPECT_EQ(gate.stop_calls(), 0);
  EXPECT_EQ(gate.close_calls(), 1);
  EXPECT_EQ(renderer_.error_count.load(), 0);
}

}  // namespace
}  // namespace starboard
