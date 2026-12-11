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
     ReturnsFalseAndZeroesOutputsWhenNoCountersEnabled) {
  PlayerMetricsState* metrics_state = nullptr;
  auto player = CreateTestPlayer(kSbMediaVideoCodecH264, &metrics_state);
  ASSERT_NE(metrics_state, nullptr);

  uint64_t decoded = 111;
  bool has_decoded = true;
  uint64_t presented = 222;
  bool has_presented = true;
  uint8_t accuracy = kStarboardExtensionPresentedFramesAccuracyLowerBound;

  EXPECT_FALSE(player->GetVideoFrameMetrics(&decoded, &has_decoded, &presented,
                                            &has_presented, &accuracy));
  EXPECT_EQ(decoded, 0u);
  EXPECT_FALSE(has_decoded);
  EXPECT_EQ(presented, 0u);
  EXPECT_FALSE(has_presented);
  EXPECT_EQ(accuracy, kStarboardExtensionPresentedFramesAccuracyUnknown);
}

TEST(SbPlayerPrivateImplPlayerMetricsTest,
     ReturnsTrueWhenDecodedOrPresentedCounterEnabled) {
  PlayerMetricsState* metrics_state = nullptr;
  auto player = CreateTestPlayer(kSbMediaVideoCodecH264, &metrics_state);
  ASSERT_NE(metrics_state, nullptr);

  metrics_state->SetHasDecodedVideoFrames(true);
  metrics_state->AddDecodedVideoFrames(7);

  uint64_t decoded = 0;
  bool has_decoded = false;
  uint64_t presented = 99;
  bool has_presented = true;
  uint8_t accuracy = kStarboardExtensionPresentedFramesAccuracyLowerBound;

  EXPECT_TRUE(player->GetVideoFrameMetrics(&decoded, &has_decoded, &presented,
                                           &has_presented, &accuracy));
  EXPECT_TRUE(has_decoded);
  EXPECT_EQ(decoded, 7u);
  EXPECT_FALSE(has_presented);
  EXPECT_EQ(presented, 0u);
  EXPECT_EQ(accuracy, kStarboardExtensionPresentedFramesAccuracyUnknown);

  metrics_state->SetPresentedFramesAccuracy(
      kStarboardExtensionPresentedFramesAccuracyExact);
  metrics_state->SetHasPresentedVideoFrames(true);
  metrics_state->AddPresentedVideoFrames(5);

  EXPECT_TRUE(player->GetVideoFrameMetrics(&decoded, &has_decoded, &presented,
                                           &has_presented, &accuracy));
  EXPECT_TRUE(has_decoded);
  EXPECT_EQ(decoded, 7u);
  EXPECT_TRUE(has_presented);
  EXPECT_EQ(presented, 5u);
  EXPECT_EQ(accuracy, kStarboardExtensionPresentedFramesAccuracyExact);
}

TEST(SbPlayerPrivateImplPlayerMetricsTest,
     ReturnsTrueForPresentedOnlyTunnelModeMetrics) {
  PlayerMetricsState* metrics_state = nullptr;
  auto player = CreateTestPlayer(kSbMediaVideoCodecH264, &metrics_state);
  ASSERT_NE(metrics_state, nullptr);

  metrics_state->SetPresentedFramesAccuracy(
      kStarboardExtensionPresentedFramesAccuracyExact);
  metrics_state->SetHasPresentedVideoFrames(true);
  metrics_state->AddPresentedVideoFrames(12);

  uint64_t decoded = 99;
  bool has_decoded = true;
  uint64_t presented = 0;
  bool has_presented = false;
  uint8_t accuracy = kStarboardExtensionPresentedFramesAccuracyUnknown;

  EXPECT_TRUE(player->GetVideoFrameMetrics(&decoded, &has_decoded, &presented,
                                           &has_presented, &accuracy));
  EXPECT_FALSE(has_decoded);
  EXPECT_EQ(decoded, 0u);
  EXPECT_TRUE(has_presented);
  EXPECT_EQ(presented, 12u);
  EXPECT_EQ(accuracy, kStarboardExtensionPresentedFramesAccuracyExact);
}

TEST(SbPlayerPrivateImplPlayerMetricsTest,
     ReturnsFalseAndZeroesOutputsForAudioOnlyAndNullPointers) {
  PlayerMetricsState* audio_metrics_state = nullptr;
  auto audio_player =
      CreateTestPlayer(kSbMediaVideoCodecNone, &audio_metrics_state);
  ASSERT_NE(audio_metrics_state, nullptr);
  audio_metrics_state->SetHasDecodedVideoFrames(true);
  audio_metrics_state->AddDecodedVideoFrames(3);

  uint64_t decoded = 111;
  bool has_decoded = true;
  uint64_t presented = 222;
  bool has_presented = true;
  uint8_t accuracy = kStarboardExtensionPresentedFramesAccuracyLowerBound;

  EXPECT_FALSE(audio_player->GetVideoFrameMetrics(
      &decoded, &has_decoded, &presented, &has_presented, &accuracy));
  EXPECT_EQ(decoded, 0u);
  EXPECT_FALSE(has_decoded);
  EXPECT_EQ(presented, 0u);
  EXPECT_FALSE(has_presented);
  EXPECT_EQ(accuracy, kStarboardExtensionPresentedFramesAccuracyUnknown);

  PlayerMetricsState* video_metrics_state = nullptr;
  auto video_player =
      CreateTestPlayer(kSbMediaVideoCodecH264, &video_metrics_state);
  ASSERT_NE(video_metrics_state, nullptr);
  video_metrics_state->SetHasDecodedVideoFrames(true);
  video_metrics_state->AddDecodedVideoFrames(4);

  decoded = 111;
  has_decoded = true;
  presented = 222;
  has_presented = true;
  accuracy = kStarboardExtensionPresentedFramesAccuracyLowerBound;
  EXPECT_FALSE(video_player->GetVideoFrameMetrics(
      nullptr, &has_decoded, &presented, &has_presented, &accuracy));
  EXPECT_FALSE(has_decoded);
  EXPECT_EQ(presented, 0u);
  EXPECT_FALSE(has_presented);
  EXPECT_EQ(accuracy, kStarboardExtensionPresentedFramesAccuracyUnknown);
}

}  // namespace
}  // namespace starboard
