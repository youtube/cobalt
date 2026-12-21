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
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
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

struct FakeRenderer {
  static void UpdateSourceStatus(int* frames_in_buffer,
                                 int* offset_in_frames,
                                 bool* is_playing,
                                 bool* is_eos_reached,
                                 void* context) {
    auto* renderer = static_cast<FakeRenderer*>(context);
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
    renderer->frames_consumed.fetch_add(frames_consumed);
  }

  static void OnError(bool /*capability_changed*/,
                      const std::string& /*error_message*/,
                      void* context) {
    auto* renderer = static_cast<FakeRenderer*>(context);
    renderer->error_count.fetch_add(1);
  }

  std::atomic_int update_source_status_count = 0;
  std::atomic<int64_t> frames_consumed = 0;
  std::atomic_int error_count = 0;
};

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
    AAudio::Stream_GetPerformanceMode = orig_get_perf_mode_;
    AAudio::Stream_SetBufferSizeInFrames = orig_set_buf_size_;
    s_instance_ = nullptr;
  }

  int32_t last_burst_frames() const { return last_burst_frames_; }
  std::optional<int32_t> last_requested_buf_size() const {
    return last_requested_buf_size_;
  }

 private:
  static aaudio_performance_mode_t GetPerformanceMode(AAudioStream* stream) {
    s_instance_->last_burst_frames_ = AAudio::Stream_GetFramesPerBurst(stream);
    return s_instance_->forced_mode_;
  }

  static aaudio_result_t SetBufferSizeInFrames(AAudioStream* stream,
                                               int32_t num_frames) {
    s_instance_->last_requested_buf_size_ = num_frames;
    return s_instance_->orig_set_buf_size_(stream, num_frames);
  }

  static ScopedBufferSizeInterceptor* s_instance_;

  aaudio_performance_mode_t (*orig_get_perf_mode_)(AAudioStream*);
  aaudio_result_t (*orig_set_buf_size_)(AAudioStream*, int32_t);
  const aaudio_performance_mode_t forced_mode_;
  int32_t last_burst_frames_ = 0;
  std::optional<int32_t> last_requested_buf_size_;
};

ScopedBufferSizeInterceptor* ScopedBufferSizeInterceptor::s_instance_ = nullptr;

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
    if (!sink) {
      GTEST_SKIP() << "No working AAudio output.";
    }
    if (!WaitForFramesConsumed(&probe, /*min_frames=*/1)) {
      GTEST_SKIP() << "AAudio output doesn't request data.";
    }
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

  bool WaitForFramesConsumed(FakeRenderer* renderer, int64_t min_frames) {
    constexpr int64_t kTimeoutUs = 2'000'000;
    const int64_t deadline = CurrentMonotonicTime() + kTimeoutUs;
    while (CurrentMonotonicTime() < deadline) {
      if (renderer->frames_consumed.load() >= min_frames) {
        return true;
      }
      usleep(10'000);
    }
    return false;
  }

  std::vector<float> buffer_;
  void* frame_buffers_[1] = {};
  FakeRenderer renderer_;
};

TEST_F(AaudioAudioSinkTest, SetsTwoBurstsWhenLowLatencyIsNegotiated) {
  ScopedBufferSizeInterceptor interceptor(AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
  auto sink = CreateSink(&renderer_, kSampleRate);
  ASSERT_TRUE(sink);
  ASSERT_GT(interceptor.last_burst_frames(), 0);
  EXPECT_EQ(interceptor.last_requested_buf_size(),
            interceptor.last_burst_frames() * 2);
}

TEST_F(AaudioAudioSinkTest, KeepsDefaultBufferSizeWhenNoneIsNegotiated) {
  ScopedBufferSizeInterceptor interceptor(AAUDIO_PERFORMANCE_MODE_NONE);
  auto sink = CreateSink(&renderer_, kSampleRate);
  ASSERT_TRUE(sink);
  EXPECT_EQ(interceptor.last_requested_buf_size(), std::nullopt);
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
    EXPECT_EQ(sink->OnAudioData(output.data(), kFramesPerCallback),
              AAUDIO_CALLBACK_RESULT_CONTINUE);
    EXPECT_EQ(std::count(output.begin(), output.end(), 0.0f),
              static_cast<std::ptrdiff_t>(output.size()))
        << "callback " << i;
  }
  EXPECT_EQ(renderer_.frames_consumed.load(), consumed_at_flush);
  EXPECT_EQ(renderer_.update_source_status_count.load(), updates_at_flush);
}

TEST_F(AaudioAudioSinkTest, RepeatedFlushAndResumeResumesConsumption) {
  auto sink = CreateSink(&renderer_, kSampleRate);
  ASSERT_TRUE(sink);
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
  EXPECT_EQ(renderer_.error_count.load(), 0);
}

}  // namespace
}  // namespace starboard
