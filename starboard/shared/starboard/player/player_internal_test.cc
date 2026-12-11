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

#include "starboard/shared/starboard/player/player_internal.h"

#include <cstdint>
#include <memory>
#include <string>

#include "starboard/common/result.h"
#include "starboard/decode_target.h"
#include "starboard/extension/experimental/player_metrics.h"
#include "starboard/media.h"
#include "starboard/shared/starboard/experimental_features.h"
#include "starboard/shared/starboard/player/player_metrics_state.h"
#include "starboard/shared/starboard/player/player_worker.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace starboard {
namespace {

class FakePlayerWorkerHandler final : public PlayerWorker::Handler {
 public:
  explicit FakePlayerWorkerHandler(PlayerMetricsState** captured_metrics_state)
      : captured_metrics_state_(captured_metrics_state) {}

  Result<void> Init(JobQueue* job_queue,
                    SbPlayer player,
                    UpdateMediaInfoCB update_media_info_cb,
                    GetPlayerStateCB get_player_state_cb,
                    UpdatePlayerStateCB update_player_state_cb,
                    UpdatePlayerErrorCB update_player_error_cb) override {
    return Success();
  }
  Result<void> Seek(int64_t seek_to_time, int ticket) override {
    return Success();
  }
  Result<void> WriteSamples(const InputBuffers& input_buffers,
                            int* samples_written) override {
    if (samples_written) {
      *samples_written = static_cast<int>(input_buffers.size());
    }
    return Success();
  }
  Result<void> WriteEndOfStream(SbMediaType sample_type) override {
    return Success();
  }
  Result<void> SetPause(bool pause) override { return Success(); }
  Result<void> SetPlaybackRate(double playback_rate) override {
    return Success();
  }
  void SetVolume(double volume) override {}
  Result<void> SetBounds(const Bounds& bounds) override { return Success(); }
  void Stop() override {}
  SbDecodeTarget GetCurrentDecodeTarget() override {
    return kSbDecodeTargetInvalid;
  }
  void SetMaxVideoInputSize(int max_video_input_size) override {}
  void SetMaxVideoResolution(const std::string& max_video_resolution) override {
  }
  void SetVideoSurfaceView(void* surface_view) override {}
  void SetExperimentalFeatures(
      const ExperimentalFeatures& experimental_features) override {}
  void SetPlayerMetricsState(PlayerMetricsState* metrics_state) override {
    if (captured_metrics_state_) {
      *captured_metrics_state_ = metrics_state;
    }
  }

 private:
  PlayerMetricsState** const captured_metrics_state_;
};

std::unique_ptr<SbPlayerPrivateImpl> CreateTestPlayer(
    SbMediaVideoCodec video_codec,
    PlayerMetricsState** out_metrics_state) {
  auto deallocate_func = [](SbPlayer, void*, const void*) {};
  auto decoder_status_func = [](SbPlayer, void*, SbMediaType,
                                SbPlayerDecoderState, int) {};
  auto player_status_func = [](SbPlayer, void*, SbPlayerState, int) {};
  auto player_error_func = [](SbPlayer, void*, SbPlayerError, const char*) {};

  return std::make_unique<SbPlayerPrivateImpl>(
      kSbMediaAudioCodecAac, video_codec, deallocate_func, decoder_status_func,
      player_status_func, player_error_func, /*context=*/nullptr,
      std::make_unique<FakePlayerWorkerHandler>(out_metrics_state));
}

TEST(SbPlayerPrivateImplPlayerMetricsTest,
     ReturnsNulloptWhenNoCountersEnabled) {
  PlayerMetricsState* metrics_state = nullptr;
  auto player = CreateTestPlayer(kSbMediaVideoCodecH264, &metrics_state);
  ASSERT_NE(metrics_state, nullptr);

  EXPECT_FALSE(player->GetVideoFrameMetrics().has_value());
}

TEST(SbPlayerPrivateImplPlayerMetricsTest,
     ReturnsMetricsWhenDecodedOrPresentedCounterEnabled) {
  PlayerMetricsState* metrics_state = nullptr;
  auto player = CreateTestPlayer(kSbMediaVideoCodecH264, &metrics_state);
  ASSERT_NE(metrics_state, nullptr);

  metrics_state->SetHasDecodedVideoFrames(true);
  metrics_state->AddDecodedVideoFrames(7);

  auto metrics = player->GetVideoFrameMetrics();
  ASSERT_TRUE(metrics.has_value());
  EXPECT_TRUE(metrics->has_decoded_video_frames);
  EXPECT_EQ(metrics->decoded_video_frames, 7u);
  EXPECT_FALSE(metrics->has_presented_video_frames);
  EXPECT_EQ(metrics->presented_video_frames, 0u);
  EXPECT_EQ(metrics->presented_video_frames_accuracy,
            kStarboardExtensionPresentedFramesAccuracyUnknown);

  metrics_state->SetPresentedFramesAccuracy(
      kStarboardExtensionPresentedFramesAccuracyExact);
  metrics_state->SetHasPresentedVideoFrames(true);
  metrics_state->AddPresentedVideoFrames(5);

  metrics = player->GetVideoFrameMetrics();
  ASSERT_TRUE(metrics.has_value());
  EXPECT_TRUE(metrics->has_decoded_video_frames);
  EXPECT_EQ(metrics->decoded_video_frames, 7u);
  EXPECT_TRUE(metrics->has_presented_video_frames);
  EXPECT_EQ(metrics->presented_video_frames, 5u);
  EXPECT_EQ(metrics->presented_video_frames_accuracy,
            kStarboardExtensionPresentedFramesAccuracyExact);
}

TEST(SbPlayerPrivateImplPlayerMetricsTest,
     ReturnsPresentedOnlyTunnelModeMetrics) {
  PlayerMetricsState* metrics_state = nullptr;
  auto player = CreateTestPlayer(kSbMediaVideoCodecH264, &metrics_state);
  ASSERT_NE(metrics_state, nullptr);

  metrics_state->SetPresentedFramesAccuracy(
      kStarboardExtensionPresentedFramesAccuracyExact);
  metrics_state->SetHasPresentedVideoFrames(true);
  metrics_state->AddPresentedVideoFrames(12);

  auto metrics = player->GetVideoFrameMetrics();
  ASSERT_TRUE(metrics.has_value());
  EXPECT_FALSE(metrics->has_decoded_video_frames);
  EXPECT_EQ(metrics->decoded_video_frames, 0u);
  EXPECT_TRUE(metrics->has_presented_video_frames);
  EXPECT_EQ(metrics->presented_video_frames, 12u);
  EXPECT_EQ(metrics->presented_video_frames_accuracy,
            kStarboardExtensionPresentedFramesAccuracyExact);
}

TEST(SbPlayerPrivateImplPlayerMetricsTest, ReturnsNulloptForAudioOnlyPlayer) {
  PlayerMetricsState* audio_metrics_state = nullptr;
  auto audio_player =
      CreateTestPlayer(kSbMediaVideoCodecNone, &audio_metrics_state);
  ASSERT_NE(audio_metrics_state, nullptr);
  audio_metrics_state->SetHasDecodedVideoFrames(true);
  audio_metrics_state->AddDecodedVideoFrames(3);

  EXPECT_FALSE(audio_player->GetVideoFrameMetrics().has_value());
}

}  // namespace
}  // namespace starboard
