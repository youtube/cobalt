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

#include <unistd.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "starboard/android/shared/aaudio_loader.h"
#include "starboard/common/time.h"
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

class AaudioAudioSinkTest : public ::testing::Test {
 protected:
  void SetUp() override {
    if (!AAudio::Load()) {
      GTEST_SKIP() << "AAudio isn't supported.";
    }
    buffer_.assign(kFramesPerChannel * kChannels, 0.0f);
    frame_buffers_[0] = buffer_.data();
    FakeRenderer probe;
    auto sink = CreateSink(&probe);
    if (!sink) {
      GTEST_SKIP() << "No working AAudio output.";
    }
  }

  std::unique_ptr<AaudioAudioSink> CreateSink(
      FakeRenderer* renderer,
      aaudio_performance_mode_t performance_mode =
          AAUDIO_PERFORMANCE_MODE_LOW_LATENCY) {
    return AaudioAudioSink::Create(
        kChannels, kSampleRate, kSbMediaAudioSampleTypeFloat32, frame_buffers_,
        kFramesPerChannel,
        {&FakeRenderer::UpdateSourceStatus, &FakeRenderer::ConsumeFrames,
         &FakeRenderer::OnError},
        /*is_web_audio=*/false, renderer, performance_mode);
  }

  bool WaitForFramesConsumed(FakeRenderer* renderer,
                             int64_t min_frames = 1,
                             int64_t timeout_us = 2'000'000) {
    const int64_t deadline = CurrentMonotonicTime() + timeout_us;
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

TEST_F(AaudioAudioSinkTest, FlushStopsConsumptionUntilSetStartTime) {
  auto sink = CreateSink(&renderer_);
  ASSERT_TRUE(sink);
  ASSERT_TRUE(WaitForFramesConsumed(&renderer_));

  ASSERT_TRUE(sink->Flush());
  const int64_t consumed_at_flush = renderer_.frames_consumed.load();
  const int updates_at_flush = renderer_.update_source_status_count.load();
  // Multiple AAudio callbacks fire during this window; none may touch the
  // renderer or consume pre-seek frames until SetStartTime() is called.
  usleep(200'000);
  EXPECT_EQ(renderer_.frames_consumed.load(), consumed_at_flush);
  EXPECT_EQ(renderer_.update_source_status_count.load(), updates_at_flush);

  sink->SetStartTime(0);
  EXPECT_TRUE(WaitForFramesConsumed(&renderer_, consumed_at_flush + 1));
  EXPECT_EQ(renderer_.error_count.load(), 0);
}

TEST_F(AaudioAudioSinkTest, RepeatedFlushAndSetStartTimeResumesConsumption) {
  auto sink = CreateSink(&renderer_);
  ASSERT_TRUE(sink);
  ASSERT_TRUE(WaitForFramesConsumed(&renderer_));

  for (int i = 0; i < 3; ++i) {
    ASSERT_TRUE(sink->Flush());
    const int64_t consumed_at_flush = renderer_.frames_consumed.load();
    usleep(100'000);
    EXPECT_EQ(renderer_.frames_consumed.load(), consumed_at_flush);

    sink->SetStartTime(i * 1'000'000);
    ASSERT_TRUE(WaitForFramesConsumed(&renderer_, consumed_at_flush + 1));
  }
  EXPECT_EQ(renderer_.error_count.load(), 0);
}

}  // namespace
}  // namespace starboard
