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

#include "starboard/android/shared/audio_track_audio_sink_type.h"

#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "starboard/android/shared/fake_audio_track.h"
#include "starboard/common/ref_counted.h"
#include "starboard/common/time.h"
#include "testing/gmock/include/gmock/gmock.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace starboard {
namespace {

using ::testing::_;
using ::testing::DoAll;
using ::testing::InSequence;
using ::testing::Return;
using ::testing::SetArgPointee;

AudioTrackAudioSinkType::Options ThresholdGrowthOptions() {
  AudioTrackAudioSinkType::Options options;
  options.restart_on_audio_threshold_growth = true;
  return options;
}

AudioTrackAudioSinkType::Options WakeOnStopOptions() {
  AudioTrackAudioSinkType::Options options;
  options.wake_audio_thread_on_stop = true;
  return options;
}

// A FakeAudioTrack that counts PauseAndFlush() calls in a counter that outlives
// the track, so that tests can check the calls made while the sink is
// destroyed.
class CountingFakeAudioTrack : public FakeAudioTrack {
 public:
  CountingFakeAudioTrack(std::atomic<int>* pause_and_flush_count,
                         std::atomic<int>* play_count)
      : FakeAudioTrack(/*channels=*/2,
                       /*sampling_frequency_hz=*/48'000,
                       kSbMediaAudioSampleTypeFloat32),
        pause_and_flush_count_(pause_and_flush_count),
        play_count_(play_count) {}

  void Play() override {
    ++*play_count_;
    FakeAudioTrack::Play();
  }
  void PauseAndFlush() override {
    ++*pause_and_flush_count_;
    FakeAudioTrack::PauseAndFlush();
  }

 private:
  std::atomic<int>* const pause_and_flush_count_;
  std::atomic<int>* const play_count_;
};

class AudioTrackAudioSinkTest : public ::testing::Test {
 protected:
  void SetUp() override {
    frame_buffer_.resize(1024 * 2 * sizeof(float), 0);
    frame_buffers_[0] = frame_buffer_.data();
  }

  static void UpdateSourceStatusCB(int* frames_in_buffer,
                                   int* offset_in_frames,
                                   bool* is_playing,
                                   bool* is_eos_reached,
                                   void* context) {
    auto* fixture = static_cast<AudioTrackAudioSinkTest*>(context);
    if (fixture->on_update_source_status_) {
      fixture->on_update_source_status_();
    }
    *frames_in_buffer = fixture->frames_in_buffer_;
    *offset_in_frames = fixture->offset_in_frames_;
    *is_playing = fixture->is_playing_;
    *is_eos_reached = fixture->is_eos_reached_;
  }

  static void ConsumeFramesCB(int frames_consumed,
                              int64_t frames_consumed_at,
                              void* context) {
    auto* fixture = static_cast<AudioTrackAudioSinkTest*>(context);
    fixture->total_frames_consumed_ += frames_consumed;
  }

  static void ErrorCB(bool capability_changed,
                      const std::string& error_message,
                      void* context) {
    auto* fixture = static_cast<AudioTrackAudioSinkTest*>(context);
    std::lock_guard<std::mutex> lock(fixture->error_mutex_);
    fixture->error_reported_ = true;
    fixture->capability_changed_ = capability_changed;
    fixture->error_msg_ = error_message;
  }

  std::vector<uint8_t> frame_buffer_;
  void* frame_buffers_[1];
  std::atomic<int> frames_in_buffer_ = 512;
  std::atomic<int> offset_in_frames_ = 0;
  std::atomic<bool> is_playing_ = true;
  std::atomic<bool> is_eos_reached_ = false;
  std::atomic<int> total_frames_consumed_ = 0;
  std::mutex error_mutex_;
  std::atomic<bool> error_reported_ = false;
  std::atomic<bool> capability_changed_ = false;
  std::string error_msg_;
  std::function<void()> on_update_source_status_;
};

TEST_F(AudioTrackAudioSinkTest, CreateAndDestroy) {
  auto fake_track = std::make_unique<FakeAudioTrack>(
      2, 48000, kSbMediaAudioSampleTypeFloat32);
  FakeAudioTrack* track_ptr = fake_track.get();

  AudioTrackAudioSinkType::Callbacks callbacks{
      UpdateSourceStatusCB,
      ConsumeFramesCB,
      /*error=*/nullptr,
  };

  auto sink = AudioTrackAudioSink::CreateForTesting(
      2, 48000, kSbMediaAudioSampleTypeFloat32, frame_buffers_, 1024, 512,
      callbacks, 0,
      /*tunnel_mode_audio_session_id=*/std::nullopt,
      AudioTrackAudioSinkType::Options{}, std::move(fake_track), this);

  ASSERT_NE(sink, nullptr);

  // Let the sink thread run and process frames.
  int elapsed_ms = 0;
  while (track_ptr->written_frames() == 0 && elapsed_ms < 1000) {
    usleep(10'000);
    elapsed_ms += 10;
  }
  EXPECT_GT(track_ptr->written_frames(), 0);

  sink.reset();
}

TEST_F(AudioTrackAudioSinkTest, PauseAndResumePlayback) {
  auto fake_track = std::make_unique<FakeAudioTrack>(
      2, 48000, kSbMediaAudioSampleTypeFloat32);
  FakeAudioTrack* track_ptr = fake_track.get();

  AudioTrackAudioSinkType::Callbacks callbacks{
      UpdateSourceStatusCB,
      ConsumeFramesCB,
      /*error=*/nullptr,
  };

  auto sink = AudioTrackAudioSink::CreateForTesting(
      2, 48000, kSbMediaAudioSampleTypeFloat32, frame_buffers_, 1024, 512,
      callbacks, 0,
      /*tunnel_mode_audio_session_id=*/std::nullopt,
      AudioTrackAudioSinkType::Options{}, std::move(fake_track), this);

  ASSERT_NE(sink, nullptr);
  int elapsed_ms = 0;
  while (track_ptr->play_state() != AudioTrack::PlayState::kPlaying &&
         elapsed_ms < 1000) {
    usleep(10'000);
    elapsed_ms += 10;
  }
  EXPECT_EQ(track_ptr->play_state(), AudioTrack::PlayState::kPlaying);

  is_playing_ = false;
  elapsed_ms = 0;
  while (track_ptr->play_state() != AudioTrack::PlayState::kPaused &&
         elapsed_ms < 1000) {
    usleep(10'000);
    elapsed_ms += 10;
  }
  EXPECT_EQ(track_ptr->play_state(), AudioTrack::PlayState::kPaused);

  is_playing_ = true;
  elapsed_ms = 0;
  while (track_ptr->play_state() != AudioTrack::PlayState::kPlaying &&
         elapsed_ms < 1000) {
    usleep(10'000);
    elapsed_ms += 10;
  }
  EXPECT_EQ(track_ptr->play_state(), AudioTrack::PlayState::kPlaying);
}

TEST_F(AudioTrackAudioSinkTest, FlushAndResumePlayback) {
  auto fake_track = std::make_unique<FakeAudioTrack>(
      2, 48000, kSbMediaAudioSampleTypeFloat32);
  FakeAudioTrack* track_ptr = fake_track.get();

  AudioTrackAudioSinkType::Callbacks callbacks{
      UpdateSourceStatusCB,
      ConsumeFramesCB,
      /*error=*/nullptr,
  };

  auto sink = AudioTrackAudioSink::CreateForTesting(
      2, 48000, kSbMediaAudioSampleTypeFloat32, frame_buffers_, 1024, 512,
      callbacks, 0,
      /*tunnel_mode_audio_session_id=*/std::nullopt,
      AudioTrackAudioSinkType::Options{}, std::move(fake_track), this);

  ASSERT_NE(sink, nullptr);
  int elapsed_ms = 0;
  while (track_ptr->play_state() != AudioTrack::PlayState::kPlaying &&
         elapsed_ms < 1000) {
    usleep(10'000);
    elapsed_ms += 10;
  }
  EXPECT_EQ(track_ptr->play_state(), AudioTrack::PlayState::kPlaying);

  // Pause source status and trigger flush during seek reset.
  is_playing_ = false;
  EXPECT_TRUE(sink->Flush());

  // Wait for sink thread to process flush and transition to paused state.
  elapsed_ms = 0;
  while (track_ptr->play_state() != AudioTrack::PlayState::kStopped &&
         track_ptr->play_state() != AudioTrack::PlayState::kPaused &&
         elapsed_ms < 1000) {
    usleep(10'000);
    elapsed_ms += 10;
  }
  EXPECT_TRUE(track_ptr->play_state() == AudioTrack::PlayState::kStopped ||
              track_ptr->play_state() == AudioTrack::PlayState::kPaused);

  // Resume playback.
  is_playing_ = true;
  elapsed_ms = 0;
  while (track_ptr->play_state() != AudioTrack::PlayState::kPlaying &&
         elapsed_ms < 1000) {
    usleep(10'000);
    elapsed_ms += 10;
  }
  EXPECT_EQ(track_ptr->play_state(), AudioTrack::PlayState::kPlaying);
}

TEST_F(AudioTrackAudioSinkTest, FlushWhilePlayingResumesPlayback) {
  auto fake_track = std::make_unique<FakeAudioTrack>(
      /*channels=*/2, /*sampling_frequency_hz=*/48000,
      kSbMediaAudioSampleTypeFloat32);
  FakeAudioTrack* track_ptr = fake_track.get();

  AudioTrackAudioSinkType::Callbacks callbacks{
      UpdateSourceStatusCB,
      ConsumeFramesCB,
      /*error=*/nullptr,
  };

  auto sink = AudioTrackAudioSink::CreateForTesting(
      /*channels=*/2, /*sampling_frequency_hz=*/48000,
      kSbMediaAudioSampleTypeFloat32, frame_buffers_,
      /*frames_per_channel=*/1024, /*preferred_buffer_size=*/512, callbacks,
      /*start_media_time=*/0,
      /*tunnel_mode_audio_session_id=*/std::nullopt,
      AudioTrackAudioSinkType::Options{}, std::move(fake_track),
      /*context=*/this);

  ASSERT_NE(sink, nullptr);
  int elapsed_ms = 0;
  while (track_ptr->play_state() != AudioTrack::PlayState::kPlaying &&
         elapsed_ms < 1000) {
    usleep(10'000);
    elapsed_ms += 10;
  }
  EXPECT_EQ(track_ptr->play_state(), AudioTrack::PlayState::kPlaying);

  // Trigger flush while source status remains playing (is_playing_ == true).
  // Without setting was_playing = false inside reset_and_flush(), AudioTrack
  // would remain stuck in kPaused after PauseAndFlush().
  EXPECT_TRUE(sink->Flush());

  elapsed_ms = 0;
  while (track_ptr->pause_and_flush_count() == 0 && elapsed_ms < 1000) {
    usleep(10'000);
    elapsed_ms += 10;
  }
  EXPECT_EQ(track_ptr->pause_and_flush_count(), 1);

  elapsed_ms = 0;
  while (track_ptr->play_state() != AudioTrack::PlayState::kPlaying &&
         elapsed_ms < 1000) {
    usleep(10'000);
    elapsed_ms += 10;
  }
  EXPECT_EQ(track_ptr->play_state(), AudioTrack::PlayState::kPlaying);
}

TEST_F(AudioTrackAudioSinkTest,
       HandlesFramesInBufferLessThanFramesInAudioTrack) {
  auto fake_track = std::make_unique<FakeAudioTrack>(
      2, 48000, kSbMediaAudioSampleTypeFloat32);
  FakeAudioTrack* track_ptr = fake_track.get();

  AudioTrackAudioSinkType::Callbacks callbacks{
      UpdateSourceStatusCB,
      ConsumeFramesCB,
      ErrorCB,
  };

  // Start with 512 frames in buffer.
  frames_in_buffer_ = 512;
  auto sink = AudioTrackAudioSink::CreateForTesting(
      2, 48000, kSbMediaAudioSampleTypeFloat32, frame_buffers_, 1024, 512,
      callbacks, 0,
      /*tunnel_mode_audio_session_id=*/std::nullopt,
      AudioTrackAudioSinkType::Options{}, std::move(fake_track), this);

  ASSERT_NE(sink, nullptr);

  // Wait until the initial 512 frames are written to the audio track.
  int elapsed_ms = 0;
  while (track_ptr->written_frames() < 512 && elapsed_ms < 1000) {
    usleep(10'000);
    elapsed_ms += 10;
  }
  EXPECT_GE(track_ptr->written_frames(), 512);

  // Simulate source buffer underrun/drain where frames_in_buffer drops to 256,
  // meaning frames_in_buffer (256) < frames_in_audio_track (512).
  frames_in_buffer_ = 256;

  // Wait for ReportError to be triggered.
  elapsed_ms = 0;
  while (!error_reported_ && elapsed_ms < 1000) {
    usleep(10'000);
    elapsed_ms += 10;
  }

  EXPECT_TRUE(error_reported_);
  {
    std::lock_guard<std::mutex> lock(error_mutex_);
    EXPECT_EQ(error_msg_, "AudioTrack expected written frames is negative.");
  }

  sink.reset();
}

TEST_F(AudioTrackAudioSinkTest,
       FlushDuringSeekAvoidsNegativeExpectedWrittenFrames) {
  auto fake_track = std::make_unique<FakeAudioTrack>(
      /*channels=*/2, /*sampling_frequency_hz=*/48000,
      kSbMediaAudioSampleTypeFloat32);
  FakeAudioTrack* track_ptr = fake_track.get();

  AudioTrackAudioSinkType::Callbacks callbacks{
      UpdateSourceStatusCB,
      ConsumeFramesCB,
      ErrorCB,
  };

  // Start with 512 frames in buffer.
  frames_in_buffer_ = 512;
  auto sink = AudioTrackAudioSink::CreateForTesting(
      /*channels=*/2, /*sampling_frequency_hz=*/48000,
      kSbMediaAudioSampleTypeFloat32, frame_buffers_,
      /*frames_per_channel=*/1024, /*preferred_buffer_size=*/512, callbacks,
      /*start_media_time=*/0,
      /*tunnel_mode_audio_session_id=*/std::nullopt,
      AudioTrackAudioSinkType::Options{}, std::move(fake_track), this);

  ASSERT_NE(sink, nullptr);

  // Wait until the initial 512 frames are written to the audio track.
  int elapsed_ms = 0;
  while (track_ptr->written_frames() < 512 && elapsed_ms < 1000) {
    usleep(10'000);
    elapsed_ms += 10;
  }
  EXPECT_GE(track_ptr->written_frames(), 512);

  // Simulate a seek race: Flush() is requested while frames_in_audio_track is
  // 512, and the new post-seek stream produces 256 frames (< 512).
  bool flush_triggered = false;
  on_update_source_status_ = [&]() {
    if (!flush_triggered) {
      flush_triggered = true;
      sink->Flush();
      frames_in_buffer_ = 256;
    }
  };

  // Wait for the sink thread to process the flush and reset without reporting
  // an error.
  elapsed_ms = 0;
  while (track_ptr->pause_and_flush_count() == 0 && elapsed_ms < 1000) {
    usleep(10'000);
    elapsed_ms += 10;
  }
  EXPECT_GE(track_ptr->pause_and_flush_count(), 1);

  // Verify that flush was handled properly and no negative frame error was
  // reported.
  EXPECT_FALSE(error_reported_);

  sink.reset();
}

TEST_F(AudioTrackAudioSinkTest, AudioDeviceChangeResetAndContinue) {
  auto fake_track = std::make_unique<FakeAudioTrack>(
      2, 48000, kSbMediaAudioSampleTypeFloat32);
  FakeAudioTrack* track_ptr = fake_track.get();

  AudioTrackAudioSinkType::Callbacks callbacks{
      UpdateSourceStatusCB,
      ConsumeFramesCB,
      ErrorCB,
  };

  frames_in_buffer_ = 512;
  auto sink = AudioTrackAudioSink::CreateForTesting(
      2, 48000, kSbMediaAudioSampleTypeFloat32, frame_buffers_, 1024, 512,
      callbacks, 0,
      /*tunnel_mode_audio_session_id=*/std::nullopt,
      AudioTrackAudioSinkType::Options{}, std::move(fake_track), this);

  ASSERT_NE(sink, nullptr);

  // Wait until the initial frames are written to the audio track.
  int elapsed_ms = 0;
  while (track_ptr->written_frames() == 0 && elapsed_ms < 1000) {
    usleep(10'000);
    elapsed_ms += 10;
  }
  EXPECT_GT(track_ptr->written_frames(), 0);
  EXPECT_EQ(track_ptr->pause_and_flush_count(), 0);

  // Simulate seamless audio device change.
  track_ptr->simulate_device_change(AudioDeviceChange::kResetAndContinue);

  // Wait for PauseAndFlush() to be called on device change.
  elapsed_ms = 0;
  while (track_ptr->pause_and_flush_count() == 0 && elapsed_ms < 1000) {
    usleep(10'000);
    elapsed_ms += 10;
  }
  EXPECT_GE(track_ptr->pause_and_flush_count(), 1);

  // Verify that playback resumes and frames are re-fed to the track after
  // flush.
  elapsed_ms = 0;
  while ((track_ptr->written_frames() == 0 ||
          track_ptr->play_state() != AudioTrack::PlayState::kPlaying) &&
         elapsed_ms < 1000) {
    usleep(10'000);
    elapsed_ms += 10;
  }
  EXPECT_GT(track_ptr->written_frames(), 0);
  EXPECT_EQ(track_ptr->play_state(), AudioTrack::PlayState::kPlaying);

  // Verify playback continues seamlessly without error.
  EXPECT_FALSE(error_reported_);

  sink.reset();
}

TEST_F(AudioTrackAudioSinkTest, AudioDeviceChangeRestartPlayer) {
  auto fake_track = std::make_unique<FakeAudioTrack>(
      2, 48000, kSbMediaAudioSampleTypeFloat32);
  FakeAudioTrack* track_ptr = fake_track.get();

  AudioTrackAudioSinkType::Callbacks callbacks{
      UpdateSourceStatusCB,
      ConsumeFramesCB,
      ErrorCB,
  };

  frames_in_buffer_ = 512;
  auto sink = AudioTrackAudioSink::CreateForTesting(
      2, 48000, kSbMediaAudioSampleTypeFloat32, frame_buffers_, 1024, 512,
      callbacks, 0,
      /*tunnel_mode_audio_session_id=*/std::nullopt,
      AudioTrackAudioSinkType::Options{}, std::move(fake_track), this);

  ASSERT_NE(sink, nullptr);

  // Wait until initial frames are written.
  int elapsed_ms = 0;
  while (track_ptr->written_frames() == 0 && elapsed_ms < 1000) {
    usleep(10'000);
    elapsed_ms += 10;
  }
  EXPECT_GT(track_ptr->written_frames(), 0);

  // Simulate audio device change requiring player restart.
  track_ptr->simulate_device_change(AudioDeviceChange::kRestartPlayer);

  // Wait for ErrorCB to be triggered.
  elapsed_ms = 0;
  while (!error_reported_ && elapsed_ms < 1000) {
    usleep(10'000);
    elapsed_ms += 10;
  }

  EXPECT_TRUE(error_reported_);
  EXPECT_TRUE(capability_changed_);
  {
    std::lock_guard<std::mutex> lock(error_mutex_);
    EXPECT_EQ(error_msg_, "Audio device capability changed");
  }

  sink.reset();
}

TEST_F(AudioTrackAudioSinkTest, DoesNotWriteWhilePausedByDefault) {
  auto fake_track = std::make_unique<FakeAudioTrack>(
      2, 48000, kSbMediaAudioSampleTypeFloat32);
  FakeAudioTrack* track_ptr = fake_track.get();

  AudioTrackAudioSinkType::Callbacks callbacks{
      UpdateSourceStatusCB,
      ConsumeFramesCB,
      /*error=*/nullptr,
  };

  is_playing_ = false;
  auto sink = AudioTrackAudioSink::CreateForTesting(
      2, 48000, kSbMediaAudioSampleTypeFloat32, frame_buffers_, 1024, 512,
      callbacks, 0,
      /*tunnel_mode_audio_session_id=*/std::nullopt,
      AudioTrackAudioSinkType::Options{}, std::move(fake_track), this);
  ASSERT_NE(sink, nullptr);

  // Give the sink thread time to run several iterations.
  usleep(200'000);

  EXPECT_EQ(track_ptr->written_frames(), 0);
}

TEST_F(AudioTrackAudioSinkTest, WritesWhilePausedWhenAllowAudioWritingOnPause) {
  auto fake_track = std::make_unique<FakeAudioTrack>(
      2, 48000, kSbMediaAudioSampleTypeFloat32);
  FakeAudioTrack* track_ptr = fake_track.get();

  AudioTrackAudioSinkType::Callbacks callbacks{
      UpdateSourceStatusCB,
      ConsumeFramesCB,
      /*error=*/nullptr,
  };

  is_playing_ = false;
  AudioTrackAudioSinkType::Options options;
  options.allow_audio_writing_on_pause = true;
  auto sink = AudioTrackAudioSink::CreateForTesting(
      2, 48000, kSbMediaAudioSampleTypeFloat32, frame_buffers_, 1024, 512,
      callbacks, 0,
      /*tunnel_mode_audio_session_id=*/std::nullopt, options,
      std::move(fake_track), this);
  ASSERT_NE(sink, nullptr);

  int elapsed_ms = 0;
  while (track_ptr->written_frames() == 0 && elapsed_ms < 1000) {
    usleep(10'000);
    elapsed_ms += 10;
  }

  EXPECT_GT(track_ptr->written_frames(), 0);
}

// Simulates the platform recreating the AudioTrack with a start threshold that
// the sink buffer can never fill (b/573043984), e.g. after an audio route
// switch to a Cast speaker group.
TEST_F(AudioTrackAudioSinkTest, StartThresholdGrowsBeyondSinkBufferRestarts) {
  constexpr int kFramesPerChannel = 8192;
  frame_buffer_.resize(kFramesPerChannel * 2 * sizeof(float), 0);
  frame_buffers_[0] = frame_buffer_.data();

  auto fake_track = std::make_unique<FakeAudioTrack>(
      2, 48000, kSbMediaAudioSampleTypeFloat32);
  FakeAudioTrack* track_ptr = fake_track.get();
  // The initial start threshold fits in the sink buffer.
  track_ptr->set_start_threshold(1024);

  AudioTrackAudioSinkType::Callbacks callbacks{
      UpdateSourceStatusCB,
      ConsumeFramesCB,
      ErrorCB,
  };

  frames_in_buffer_ = 512;
  auto sink = AudioTrackAudioSink::CreateForTesting(
      2, 48000, kSbMediaAudioSampleTypeFloat32, frame_buffers_,
      kFramesPerChannel, 512, callbacks, 0,
      /*tunnel_mode_audio_session_id=*/std::nullopt, ThresholdGrowthOptions(),
      std::move(fake_track), /*context=*/this);

  ASSERT_NE(sink, nullptr);

  int elapsed_ms = 0;
  while (track_ptr->written_frames() == 0 && elapsed_ms < 1000) {
    usleep(10'000);
    elapsed_ms += 10;
  }
  EXPECT_GT(track_ptr->written_frames(), 0);

  // The playback head of the fake track doesn't move, and the recreated track
  // requires more frames than the sink buffer can hold.
  track_ptr->set_start_threshold(kFramesPerChannel);

  elapsed_ms = 0;
  while (!error_reported_ && elapsed_ms < 3000) {
    usleep(10'000);
    elapsed_ms += 10;
  }

  EXPECT_TRUE(error_reported_);
  EXPECT_TRUE(capability_changed_);
  {
    std::lock_guard<std::mutex> lock(error_mutex_);
    EXPECT_EQ(error_msg_, "AudioTrack start threshold exceeds sink buffer");
  }
}

// A start threshold that is already too large at creation is not acted on, so
// that a recreated player can't restart repeatedly.
TEST_F(AudioTrackAudioSinkTest, InitialStartThresholdBeyondSinkBufferIgnored) {
  auto fake_track = std::make_unique<FakeAudioTrack>(
      2, 48000, kSbMediaAudioSampleTypeFloat32);
  FakeAudioTrack* track_ptr = fake_track.get();
  track_ptr->set_start_threshold(4096);

  AudioTrackAudioSinkType::Callbacks callbacks{
      UpdateSourceStatusCB,
      ConsumeFramesCB,
      ErrorCB,
  };

  frames_in_buffer_ = 512;
  auto sink = AudioTrackAudioSink::CreateForTesting(
      2, 48000, kSbMediaAudioSampleTypeFloat32, frame_buffers_, 1024, 512,
      callbacks, 0,
      /*tunnel_mode_audio_session_id=*/std::nullopt, ThresholdGrowthOptions(),
      std::move(fake_track), /*context=*/this);

  ASSERT_NE(sink, nullptr);

  // Wait for several start threshold checks.
  usleep(1'500'000);

  EXPECT_GT(track_ptr->written_frames(), 0);
  EXPECT_FALSE(error_reported_);
}

// A start threshold that grows after track recreation (dropping previously
// written frames) but still fits in the sink buffer flushes and re-feeds the
// unconsumed sink buffer without restarting playback.
TEST_F(AudioTrackAudioSinkTest, StartThresholdGrowsWithinSinkBufferContinues) {
  constexpr int kFramesPerChannel = 8192;
  frame_buffer_.resize(kFramesPerChannel * 2 * sizeof(float), 0);
  frame_buffers_[0] = frame_buffer_.data();

  auto fake_track = std::make_unique<FakeAudioTrack>(
      2, 48000, kSbMediaAudioSampleTypeFloat32);
  FakeAudioTrack* track_ptr = fake_track.get();
  track_ptr->set_start_threshold(2048);

  AudioTrackAudioSinkType::Callbacks callbacks{
      UpdateSourceStatusCB,
      ConsumeFramesCB,
      ErrorCB,
  };

  // Fill the sink buffer up to max_frames_in_audio_track (8192 - 1024 = 7168).
  constexpr int kFramesInBuffer = kFramesPerChannel - 1024;
  frames_in_buffer_ = kFramesInBuffer;
  auto sink = AudioTrackAudioSink::CreateForTesting(
      2, 48000, kSbMediaAudioSampleTypeFloat32, frame_buffers_,
      kFramesPerChannel, 512, callbacks, 0,
      /*tunnel_mode_audio_session_id=*/std::nullopt, ThresholdGrowthOptions(),
      std::move(fake_track), /*context=*/this);

  ASSERT_NE(sink, nullptr);

  int elapsed_ms = 0;
  while (track_ptr->written_frames() < kFramesInBuffer && elapsed_ms < 1000) {
    usleep(10'000);
    elapsed_ms += 10;
  }
  EXPECT_EQ(track_ptr->written_frames(), kFramesInBuffer);

  // Simulate restoreTrack_l() recreating the track with a larger threshold
  // (4096 <= 7168) and dropping queued frames while frames_in_audio_track in
  // the sink is already at kFramesInBuffer.
  track_ptr->simulate_track_recreation(4096);

  elapsed_ms = 0;
  while (track_ptr->written_frames() < 4096 && elapsed_ms < 3000) {
    usleep(10'000);
    elapsed_ms += 10;
  }

  EXPECT_GE(track_ptr->pause_and_flush_count(), 1);
  EXPECT_GE(track_ptr->written_frames(), 4096);
  EXPECT_FALSE(error_reported_);
}

// Sinks created without an error callback (e.g. Web Audio via
// SbAudioSinkCreate) do not exit the audio thread when the start threshold
// grows beyond the sink buffer.
TEST_F(AudioTrackAudioSinkTest,
       StartThresholdGrowsBeyondSinkBufferWithoutErrorCallbackContinues) {
  constexpr int kFramesPerChannel = 8192;
  frame_buffer_.resize(kFramesPerChannel * 2 * sizeof(float), 0);
  frame_buffers_[0] = frame_buffer_.data();

  auto fake_track = std::make_unique<FakeAudioTrack>(
      2, 48000, kSbMediaAudioSampleTypeFloat32);
  FakeAudioTrack* track_ptr = fake_track.get();
  track_ptr->set_start_threshold(1024);

  AudioTrackAudioSinkType::Callbacks callbacks{
      UpdateSourceStatusCB,
      ConsumeFramesCB,
      /*error=*/nullptr,
  };

  frames_in_buffer_ = 512;
  auto sink = AudioTrackAudioSink::CreateForTesting(
      2, 48000, kSbMediaAudioSampleTypeFloat32, frame_buffers_,
      kFramesPerChannel, 512, callbacks, 0,
      /*tunnel_mode_audio_session_id=*/std::nullopt, ThresholdGrowthOptions(),
      std::move(fake_track), /*context=*/this);

  ASSERT_NE(sink, nullptr);

  int elapsed_ms = 0;
  while (track_ptr->written_frames() == 0 && elapsed_ms < 1000) {
    usleep(10'000);
    elapsed_ms += 10;
  }
  EXPECT_GT(track_ptr->written_frames(), 0);

  track_ptr->set_start_threshold(kFramesPerChannel);

  // Wait past the 500ms stall check interval, then supply more frames and
  // verify the audio thread is still alive and writing.
  usleep(700'000);
  const int64_t written_before = track_ptr->written_frames();
  frames_in_buffer_ = 1024;
  elapsed_ms = 0;
  while (track_ptr->written_frames() <= written_before && elapsed_ms < 1000) {
    usleep(10'000);
    elapsed_ms += 10;
  }
  EXPECT_GT(track_ptr->written_frames(), written_before);
}

TEST_F(AudioTrackAudioSinkTest,
       StartThresholdGrowsBeyondSinkBufferOptionDisabledIgnored) {
  constexpr int kFramesPerChannel = 8192;
  frame_buffer_.resize(kFramesPerChannel * 2 * sizeof(float), 0);
  frame_buffers_[0] = frame_buffer_.data();

  auto fake_track = std::make_unique<FakeAudioTrack>(
      2, 48000, kSbMediaAudioSampleTypeFloat32);
  FakeAudioTrack* track_ptr = fake_track.get();
  track_ptr->set_start_threshold(1024);

  AudioTrackAudioSinkType::Callbacks callbacks{
      UpdateSourceStatusCB,
      ConsumeFramesCB,
      ErrorCB,
  };

  frames_in_buffer_ = 512;
  auto sink = AudioTrackAudioSink::CreateForTesting(
      2, 48000, kSbMediaAudioSampleTypeFloat32, frame_buffers_,
      kFramesPerChannel, 512, callbacks, 0,
      /*tunnel_mode_audio_session_id=*/std::nullopt,
      AudioTrackAudioSinkType::Options{}, std::move(fake_track),
      /*context=*/this);

  ASSERT_NE(sink, nullptr);

  int elapsed_ms = 0;
  while (track_ptr->written_frames() == 0 && elapsed_ms < 1000) {
    usleep(10'000);
    elapsed_ms += 10;
  }
  EXPECT_GT(track_ptr->written_frames(), 0);

  track_ptr->set_start_threshold(kFramesPerChannel);

  usleep(1'500'000);

  EXPECT_FALSE(error_reported_);
}

// Tests of |Options::wake_audio_thread_on_stop|.
class AudioTrackAudioSinkWakeOnStopTest
    : public AudioTrackAudioSinkTest,
      public ::testing::WithParamInterface<bool> {
 protected:
  std::unique_ptr<AudioTrackAudioSink> CreateSink(
      AudioTrackAudioSinkType::Options options = {},
      FakeAudioTrack** out_track = nullptr) {
    options.wake_audio_thread_on_stop = GetParam();
    AudioTrackAudioSinkType::Callbacks callbacks{
        UpdateSourceStatusCB,
        ConsumeFramesCB,
        /*error=*/nullptr,
    };
    auto track = std::make_unique<CountingFakeAudioTrack>(
        &pause_and_flush_count_, &play_count_);
    if (out_track) {
      *out_track = track.get();
    }
    return AudioTrackAudioSink::CreateForTesting(
        /*channels=*/2, /*sampling_frequency_hz=*/48'000,
        kSbMediaAudioSampleTypeFloat32, frame_buffers_,
        /*frames_per_channel=*/1024, /*preferred_buffer_size=*/512, callbacks,
        /*start_media_time=*/0,
        /*tunnel_mode_audio_session_id=*/std::nullopt, options,
        std::move(track), /*context=*/this);
  }

  void WaitForUpdateSourceStatusCalls(int count) {
    for (int elapsed_ms = 0;
         update_source_status_count_ < count && elapsed_ms < 1000;
         elapsed_ms += 1) {
      usleep(1'000);
    }
    ASSERT_GE(update_source_status_count_, count);
  }

  std::atomic<int> pause_and_flush_count_ = 0;
  std::atomic<int> play_count_ = 0;
  std::atomic<int> update_source_status_count_ = 0;
};

// A sink that never played and never wrote has nothing to pause and flush when
// it is destroyed.
TEST_P(AudioTrackAudioSinkWakeOnStopTest, DestroyUnusedSink) {
  is_playing_ = false;
  frames_in_buffer_ = 0;
  on_update_source_status_ = [this] { ++update_source_status_count_; };

  auto sink = CreateSink();
  ASSERT_NE(sink, nullptr);
  ASSERT_NO_FATAL_FAILURE(WaitForUpdateSourceStatusCalls(2));

  sink.reset();

  EXPECT_EQ(play_count_, 0);
  EXPECT_EQ(pause_and_flush_count_, GetParam() ? 0 : 1);
}

// A sink that played is still paused and flushed exactly once on destruction.
TEST_P(AudioTrackAudioSinkWakeOnStopTest, DestroyPlayingSink) {
  on_update_source_status_ = [this] { ++update_source_status_count_; };

  auto sink = CreateSink();
  ASSERT_NE(sink, nullptr);
  for (int elapsed_ms = 0; play_count_ == 0 && elapsed_ms < 1000;
       elapsed_ms += 1) {
    usleep(1'000);
  }
  ASSERT_EQ(play_count_, 1);
  ASSERT_NO_FATAL_FAILURE(WaitForUpdateSourceStatusCalls(3));

  sink.reset();

  EXPECT_EQ(play_count_, 1);
  EXPECT_EQ(pause_and_flush_count_, 1);
}

// Flush() is handled while the audio out thread is idle, and a sink destroyed
// right after a flush isn't paused and flushed a second time.
TEST_P(AudioTrackAudioSinkWakeOnStopTest, FlushThenDestroy) {
  on_update_source_status_ = [this] { ++update_source_status_count_; };

  auto sink = CreateSink();
  ASSERT_NE(sink, nullptr);
  for (int elapsed_ms = 0; play_count_ == 0 && elapsed_ms < 1000;
       elapsed_ms += 1) {
    usleep(1'000);
  }
  ASSERT_EQ(play_count_, 1);

  // Stop the source before the flush, so that the track isn't played or
  // written to again after it.
  is_playing_ = false;
  frames_in_buffer_ = 0;
  ASSERT_NO_FATAL_FAILURE(
      WaitForUpdateSourceStatusCalls(update_source_status_count_ + 2));
  EXPECT_TRUE(sink->Flush());
  for (int elapsed_ms = 0; pause_and_flush_count_ == 0 && elapsed_ms < 1000;
       elapsed_ms += 1) {
    usleep(1'000);
  }
  ASSERT_EQ(pause_and_flush_count_, 1);
  ASSERT_NO_FATAL_FAILURE(
      WaitForUpdateSourceStatusCalls(update_source_status_count_ + 2));

  sink.reset();

  EXPECT_EQ(play_count_, 1);
  EXPECT_EQ(pause_and_flush_count_, GetParam() ? 1 : 2);
}

// A paused sink that received frames (without ever calling Play()) is still
// paused and flushed on destruction so queued data is discarded.
TEST_P(AudioTrackAudioSinkWakeOnStopTest, DestroyPausedSinkThatWrote) {
  is_playing_ = false;
  frames_in_buffer_ = 512;
  AudioTrackAudioSinkType::Options options;
  options.allow_audio_writing_on_pause = true;

  FakeAudioTrack* track = nullptr;
  auto sink = CreateSink(options, &track);
  ASSERT_NE(sink, nullptr);
  ASSERT_NE(track, nullptr);
  for (int elapsed_ms = 0; track->written_frames() == 0 && elapsed_ms < 1000;
       elapsed_ms += 1) {
    usleep(1'000);
  }
  ASSERT_GT(track->written_frames(), 0);

  sink.reset();

  EXPECT_EQ(play_count_, 0);
  EXPECT_EQ(pause_and_flush_count_, 1);
}

// Destroying an idle sink doesn't wait for the audio out thread to finish its
// sleep.
TEST_F(AudioTrackAudioSinkTest, WakeOnStopDestroysIdleSinkPromptly) {
  is_playing_ = false;
  frames_in_buffer_ = 0;
  std::atomic<int> update_source_status_count = 0;
  on_update_source_status_ = [&] { ++update_source_status_count; };
  AudioTrackAudioSinkType::Callbacks callbacks{
      UpdateSourceStatusCB,
      ConsumeFramesCB,
      /*error=*/nullptr,
  };

  // The audio out thread of an idle sink sleeps 10 ms right after it updates
  // the source status. Every sink is destroyed just after such an update, so
  // that without the wakeup each destruction waits for most of the 10 ms. The
  // median is checked rather than the mean, so that a few destructions delayed
  // by the scheduler don't fail the test.
  constexpr int kSinks = 21;
  std::vector<int64_t> destroy_times_us;
  for (int i = 0; i < kSinks; ++i) {
    update_source_status_count = 0;
    auto sink = AudioTrackAudioSink::CreateForTesting(
        /*channels=*/2, /*sampling_frequency_hz=*/48'000,
        kSbMediaAudioSampleTypeFloat32, frame_buffers_,
        /*frames_per_channel=*/1024, /*preferred_buffer_size=*/512, callbacks,
        /*start_media_time=*/0,
        /*tunnel_mode_audio_session_id=*/std::nullopt, WakeOnStopOptions(),
        std::make_unique<FakeAudioTrack>(/*channels=*/2,
                                         /*sampling_frequency_hz=*/48'000,
                                         kSbMediaAudioSampleTypeFloat32),
        /*context=*/this);
    ASSERT_NE(sink, nullptr);
    const int64_t deadline_us = CurrentMonotonicTime() + 1'000'000;
    while (update_source_status_count == 0 &&
           CurrentMonotonicTime() < deadline_us) {
      usleep(100);
    }
    ASSERT_GT(update_source_status_count, 0);

    const int64_t start_us = CurrentMonotonicTime();
    sink.reset();
    destroy_times_us.push_back(CurrentMonotonicTime() - start_us);
  }
  const auto median = destroy_times_us.begin() + kSinks / 2;
  std::nth_element(destroy_times_us.begin(), median, destroy_times_us.end());
  EXPECT_LT(*median, 5'000);
}

INSTANTIATE_TEST_SUITE_P(All,
                         AudioTrackAudioSinkWakeOnStopTest,
                         ::testing::Bool());

}  // namespace
}  // namespace starboard
