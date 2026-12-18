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

#include "starboard/shared/starboard/player/filter/video_renderer_impl_internal.h"

#include <unistd.h>

#include <cstdint>
#include <list>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "starboard/common/ref_counted.h"
#include "starboard/common/time.h"
#include "starboard/media.h"
#include "starboard/player.h"
#include "starboard/shared/starboard/experimental_features.h"
#include "starboard/shared/starboard/player/filter/media_time_provider.h"
#include "starboard/shared/starboard/player/filter/mock_video_decoder.h"
#include "starboard/shared/starboard/player/filter/testing/test_util.h"
#include "starboard/shared/starboard/player/filter/video_decoder_internal.h"
#include "starboard/shared/starboard/player/filter/video_frame_internal.h"
#include "starboard/shared/starboard/player/filter/video_render_algorithm.h"
#include "starboard/shared/starboard/player/filter/video_renderer_sink.h"
#include "starboard/shared/starboard/player/input_buffer_internal.h"
#include "starboard/shared/starboard/player/job_queue.h"
#include "testing/gmock/include/gmock/gmock.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace starboard {
namespace {

using ::testing::_;
using ::testing::InvokeWithoutArgs;
using ::testing::NiceMock;
using ::testing::Return;
using ::testing::SaveArg;

constexpr int64_t kSeekToTimeUs = 1'000'000;  // 1 second
constexpr int64_t kFrameDurationUs = 33'333;  // ~30 fps
constexpr size_t kMaxNumberOfCachedFrames = 12;
// Matches kFallbackPrerollTimeoutUs in video_renderer_impl_internal.cc.
constexpr int64_t kFallbackPrerollTimeoutUs = 250'000;  // 250ms
// Extra time to wait for a timeout, to make sure that it has expired.
constexpr int64_t kTimeoutMarginUs = 50'000;  // 50ms

class FakeMediaTimeProvider : public MediaTimeProvider {
 public:
  void Play() override {}
  void Pause() override {}
  void SetPlaybackRate(double playback_rate) override {}
  void Seek(int64_t seek_to_pts) override {}
  MediaTimeInfo GetCurrentMediaTime() override { return MediaTimeInfo(); }
  int64_t GetAudioWriteHead() override { return 0; }
  int64_t AdjustTimestampToAudioClock(int64_t timestamp) override {
    return timestamp;
  }
};

class FakeVideoRenderAlgorithm : public VideoRenderAlgorithm {
 public:
  void Render(MediaTimeProvider* media_time_provider,
              std::list<scoped_refptr<VideoFrame>>* frames,
              VideoRendererSink::DrawFrameCB draw_frame_cb) override {}
  void Seek(int64_t seek_to_time) override {}
  int GetDroppedFrames() override { return 0; }
};

// Returns experimental features that make the renderer complete preroll once
// |min_input_buffers| inputs are written and |min_decoded_frames| frames are
// decoded, instead of using VideoDecoder::GetPrerollFrameCount().
ExperimentalFeatures CreateMinPrerollFeatures(int min_input_buffers,
                                              int min_decoded_frames) {
  ExperimentalFeatures::Map settings;
  settings.emplace(std::string(kMediaVideoRendererMinInputBuffers.key()),
                   int64_t{min_input_buffers});
  settings.emplace(std::string(kMediaVideoRendererMinDecodedFrames.key()),
                   int64_t{min_decoded_frames});
  return ExperimentalFeatures(std::move(settings));
}

class VideoRendererImplTest : public ::testing::Test {
 protected:
  // Creates |renderer_| with a decoder that asks for |preroll_frame_count|
  // frames. When |preroll_timeout_us| is set, the preroll deadline of the
  // decoder is |preroll_timeout_us| after it's queried, i.e. after each seek.
  // Otherwise, the decoder has no preroll deadline.
  void CreateRenderer(const ExperimentalFeatures& experimental_features,
                      size_t preroll_frame_count,
                      std::optional<int64_t> preroll_timeout_us) {
    auto decoder = std::make_unique<NiceMock<MockVideoDecoder>>();
    decoder_ = decoder.get();
    ON_CALL(*decoder_, GetPrerollFrameCount())
        .WillByDefault(Return(preroll_frame_count));
    ON_CALL(*decoder_, GetPrerollDeadlineUs())
        .WillByDefault(
            InvokeWithoutArgs([preroll_timeout_us]() -> std::optional<int64_t> {
              if (!preroll_timeout_us) {
                return std::nullopt;
              }
              return CurrentMonotonicTime() + *preroll_timeout_us;
            }));
    ON_CALL(*decoder_, GetMaxNumberOfCachedFrames())
        .WillByDefault(Return(kMaxNumberOfCachedFrames));
    EXPECT_CALL(*decoder_, Initialize(_, _))
        .WillOnce(SaveArg<0>(&decoder_status_cb_));

    renderer_ = std::make_unique<VideoRendererImpl>(
        &job_queue_, std::move(decoder), &media_time_provider_,
        std::make_unique<FakeVideoRenderAlgorithm>(), /*sink=*/nullptr,
        experimental_features);
    renderer_->Initialize(
        [](SbPlayerError error, const std::string& error_message) {
          ADD_FAILURE() << "Unexpected error: " << error_message;
        },
        [this]() { prerolled_ = true; }, []() {});
  }

  // Writes a sample before seeking to |seek_to_time_us|, so the decoder is
  // reset as it is for seeks during playback.
  void SeekAfterFirstInput(int64_t seek_to_time_us) {
    renderer_->Seek(0);
    WriteSamples(/*timestamp_us=*/0, /*count=*/1);
    EXPECT_CALL(*decoder_, Reset());
    renderer_->Seek(seek_to_time_us);
    job_queue_.RunUntilIdle();
  }

  // Writes |count| samples to the renderer, starting at |timestamp_us|.
  void WriteSamples(int64_t timestamp_us, int count) {
    InputBuffers input_buffers;
    for (int i = 0; i < count; ++i) {
      input_buffers.push_back(
          CreateInputBuffer(timestamp_us + i * kFrameDurationUs));
    }
    renderer_->WriteSamples(input_buffers);
    job_queue_.RunUntilIdle();
  }

  // Sends a decoded frame at |timestamp_us| to the renderer, as the decoder
  // does.
  void OutputFrame(int64_t timestamp_us) {
    ASSERT_TRUE(decoder_status_cb_);
    scoped_refptr<VideoFrame> frame = new VideoFrame(timestamp_us);
    decoder_status_cb_(VideoDecoder::kNeedMoreInput, frame);
    job_queue_.RunUntilIdle();
  }

  // Waits for |duration_us|, then runs the jobs that are due.
  void WaitAndRunJobs(int64_t duration_us) {
    usleep(duration_us);
    job_queue_.RunUntilIdle();
  }

  JobQueue job_queue_;
  FakeMediaTimeProvider media_time_provider_;
  // Owned by |renderer_|.
  MockVideoDecoder* decoder_ = nullptr;
  VideoDecoder::DecoderStatusCB decoder_status_cb_;
  bool prerolled_ = false;
  std::unique_ptr<VideoRendererImpl> renderer_;

 private:
  static constexpr int kSampleSize = 16;
  static constexpr uint8_t kSampleData[kSampleSize] = {};

  scoped_refptr<InputBuffer> CreateInputBuffer(int64_t timestamp_us) {
    SbPlayerSampleInfo sample_info = {};
    sample_info.type = kSbMediaTypeVideo;
    sample_info.buffer = kSampleData;
    sample_info.buffer_size = kSampleSize;
    sample_info.timestamp = timestamp_us;
    sample_info.video_sample_info.is_key_frame = true;
    return new InputBuffer(StubDeallocateSampleFunc, nullptr, nullptr,
                           sample_info);
  }
};

// When the decoder has no preroll deadline but the renderer needs more frames
// than VideoDecoder::GetPrerollFrameCount(), the decoder may not be able to
// output enough frames, e.g. when the frames held by the renderer use up all
// of its output buffers. Preroll should complete after a timeout instead of
// waiting forever.
TEST_F(VideoRendererImplTest, PrerollTimesOutWithoutEnoughDecodedFrames) {
  CreateRenderer(CreateMinPrerollFeatures(/*min_input_buffers=*/1,
                                          /*min_decoded_frames=*/8),
                 /*preroll_frame_count=*/1,
                 /*preroll_timeout_us=*/std::nullopt);
  SeekAfterFirstInput(kSeekToTimeUs);

  WriteSamples(kSeekToTimeUs, /*count=*/1);
  OutputFrame(kSeekToTimeUs);
  EXPECT_FALSE(prerolled_);

  WaitAndRunJobs(kFallbackPrerollTimeoutUs + kTimeoutMarginUs);
  EXPECT_TRUE(prerolled_);
}

TEST_F(VideoRendererImplTest, PrerollCompletesWithPrerollFrameCountByDefault) {
  CreateRenderer(ExperimentalFeatures(), /*preroll_frame_count=*/1,
                 /*preroll_timeout_us=*/std::nullopt);
  SeekAfterFirstInput(kSeekToTimeUs);

  WriteSamples(kSeekToTimeUs, /*count=*/1);
  OutputFrame(kSeekToTimeUs);
  EXPECT_TRUE(prerolled_);
}

TEST_F(VideoRendererImplTest, PrerollWaitsForMinInputBuffersWithoutTimeout) {
  CreateRenderer(CreateMinPrerollFeatures(/*min_input_buffers=*/4,
                                          /*min_decoded_frames=*/2),
                 /*preroll_frame_count=*/2,
                 /*preroll_timeout_us=*/std::nullopt);
  SeekAfterFirstInput(kSeekToTimeUs);

  WriteSamples(kSeekToTimeUs, /*count=*/2);
  OutputFrame(kSeekToTimeUs);
  OutputFrame(kSeekToTimeUs + kFrameDurationUs);
  // There are enough decoded frames, but not enough inputs.
  EXPECT_FALSE(prerolled_);

  WaitAndRunJobs(kFallbackPrerollTimeoutUs + kTimeoutMarginUs);
  EXPECT_FALSE(prerolled_);

  WriteSamples(kSeekToTimeUs + 2 * kFrameDurationUs, /*count=*/2);
  OutputFrame(kSeekToTimeUs + 2 * kFrameDurationUs);
  EXPECT_TRUE(prerolled_);
}

TEST_F(VideoRendererImplTest, PrerollTimesOutAtDecoderPrerollDeadline) {
  // Much longer than kFallbackPrerollTimeoutUs, so it's clear which timeout
  // completes the preroll, even on a loaded machine.
  constexpr int64_t kDecoderPrerollTimeoutUs = 1'000'000;  // 1s
  // The first wait is past the fallback timeout but well before the decoder
  // preroll deadline.
  constexpr int64_t kFirstWaitUs = kFallbackPrerollTimeoutUs + kTimeoutMarginUs;
  CreateRenderer(CreateMinPrerollFeatures(/*min_input_buffers=*/1,
                                          /*min_decoded_frames=*/8),
                 /*preroll_frame_count=*/1, kDecoderPrerollTimeoutUs);
  SeekAfterFirstInput(kSeekToTimeUs);

  WriteSamples(kSeekToTimeUs, /*count=*/1);
  OutputFrame(kSeekToTimeUs);
  EXPECT_FALSE(prerolled_);

  WaitAndRunJobs(kFirstWaitUs);
  EXPECT_FALSE(prerolled_);

  // Wait for the rest of the decoder preroll deadline, plus a margin.
  WaitAndRunJobs(kDecoderPrerollTimeoutUs - kFirstWaitUs + kTimeoutMarginUs);
  EXPECT_TRUE(prerolled_);
}

}  // namespace
}  // namespace starboard
