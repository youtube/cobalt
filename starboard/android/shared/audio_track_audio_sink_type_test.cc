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

#include <atomic>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "starboard/android/shared/fake_audio_track.h"
#include "starboard/common/ref_counted.h"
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
    ++fixture->update_source_status_count_;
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
  std::atomic<int> update_source_status_count_ = 0;
  std::mutex error_mutex_;
  std::atomic<bool> error_reported_ = false;
  std::atomic<bool> capability_changed_ = false;
  std::string error_msg_;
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

  // Pause source status and trigger synchronous flush during seek reset.
  is_playing_ = false;
  EXPECT_TRUE(sink->Flush());
  EXPECT_EQ(track_ptr->pause_and_flush_count(), 1);
  EXPECT_TRUE(track_ptr->play_state() == AudioTrack::PlayState::kStopped ||
              track_ptr->play_state() == AudioTrack::PlayState::kPaused);

  // Resume playback.
  is_playing_ = true;
  sink->Resume();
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
  // Flush() synchronously pauses and parks the audio thread; Resume() then
  // restarts playback because reset_and_flush() cleared was_playing.
  EXPECT_TRUE(sink->Flush());
  EXPECT_EQ(track_ptr->pause_and_flush_count(), 1);
  EXPECT_EQ(track_ptr->play_state(), AudioTrack::PlayState::kPaused);

  sink->Resume();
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

  // Simulate a seek: Flush() synchronously resets frames_in_audio_track to 0
  // and suspends callbacks while the renderer resets its buffer to 0 and later
  // produces 256 post-seek frames (< 512).
  EXPECT_TRUE(sink->Flush());
  EXPECT_EQ(track_ptr->pause_and_flush_count(), 1);
  EXPECT_EQ(track_ptr->written_frames(), 0);

  // Confirm no source status callbacks run while parked between Flush() and
  // Resume().
  const int callbacks_after_flush = update_source_status_count_.load();
  usleep(50'000);
  EXPECT_EQ(update_source_status_count_.load(), callbacks_after_flush);

  // Reset buffer to smaller post-seek frame count and resume.
  frames_in_buffer_ = 256;
  sink->Resume();

  elapsed_ms = 0;
  while (track_ptr->written_frames() < 256 && elapsed_ms < 1000) {
    usleep(10'000);
    elapsed_ms += 10;
  }
  EXPECT_EQ(track_ptr->written_frames(), 256);
  EXPECT_FALSE(error_reported_);

  sink.reset();
}

TEST_F(AudioTrackAudioSinkTest, FlushAndResumeWithAllowAudioWritingOnPause) {
  auto fake_track = std::make_unique<FakeAudioTrack>(
      /*channels=*/2, /*sampling_frequency_hz=*/48000,
      kSbMediaAudioSampleTypeFloat32);
  FakeAudioTrack* track_ptr = fake_track.get();

  AudioTrackAudioSinkType::Callbacks callbacks{
      UpdateSourceStatusCB,
      ConsumeFramesCB,
      ErrorCB,
  };

  AudioTrackAudioSinkType::Options options;
  options.allow_audio_writing_on_pause = true;

  // Start paused with 512 pre-seek frames: allow_audio_writing_on_pause writes
  // them even while is_playing_ is false (b/549849936).
  is_playing_ = false;
  frames_in_buffer_ = 512;
  auto sink = AudioTrackAudioSink::CreateForTesting(
      /*channels=*/2, /*sampling_frequency_hz=*/48000,
      kSbMediaAudioSampleTypeFloat32, frame_buffers_,
      /*frames_per_channel=*/1024, /*preferred_buffer_size=*/512, callbacks,
      /*start_media_time=*/0,
      /*tunnel_mode_audio_session_id=*/std::nullopt, options,
      std::move(fake_track), this);

  ASSERT_NE(sink, nullptr);

  int elapsed_ms = 0;
  while (track_ptr->written_frames() < 512 && elapsed_ms < 1000) {
    usleep(10'000);
    elapsed_ms += 10;
  }
  EXPECT_EQ(track_ptr->written_frames(), 512);

  // Flush during seek while paused; verify no pre-seek frames are re-written
  // before the renderer zeros its buffer.
  EXPECT_TRUE(sink->Flush());
  EXPECT_EQ(track_ptr->pause_and_flush_count(), 1);
  EXPECT_EQ(track_ptr->written_frames(), 0);

  const int callbacks_after_flush = update_source_status_count_.load();
  usleep(50'000);
  EXPECT_EQ(update_source_status_count_.load(), callbacks_after_flush);
  EXPECT_EQ(track_ptr->written_frames(), 0);

  // Post-seek buffer arrives while still paused; Resume() should write the
  // 256 post-seek frames cleanly without negative expected_written_frames.
  frames_in_buffer_ = 256;
  sink->Resume();

  elapsed_ms = 0;
  while (track_ptr->written_frames() < 256 && elapsed_ms < 1000) {
    usleep(10'000);
    elapsed_ms += 10;
  }
  EXPECT_EQ(track_ptr->written_frames(), 256);
  EXPECT_FALSE(error_reported_);

  sink.reset();
}

TEST_F(AudioTrackAudioSinkTest, RepeatedFlushAndDestroyWhileFlushed) {
  auto fake_track = std::make_unique<FakeAudioTrack>(
      /*channels=*/2, /*sampling_frequency_hz=*/48000,
      kSbMediaAudioSampleTypeFloat32);
  FakeAudioTrack* track_ptr = fake_track.get();

  AudioTrackAudioSinkType::Callbacks callbacks{
      UpdateSourceStatusCB,
      ConsumeFramesCB,
      ErrorCB,
  };

  auto sink = AudioTrackAudioSink::CreateForTesting(
      /*channels=*/2, /*sampling_frequency_hz=*/48000,
      kSbMediaAudioSampleTypeFloat32, frame_buffers_,
      /*frames_per_channel=*/1024, /*preferred_buffer_size=*/512, callbacks,
      /*start_media_time=*/0,
      /*tunnel_mode_audio_session_id=*/std::nullopt,
      AudioTrackAudioSinkType::Options{}, std::move(fake_track), this);

  ASSERT_NE(sink, nullptr);
  EXPECT_TRUE(sink->Flush());
  EXPECT_EQ(track_ptr->pause_and_flush_count(), 1);

  // Repeated Flush() while already flushed is a no-op and succeeds immediately.
  EXPECT_TRUE(sink->Flush());
  EXPECT_EQ(track_ptr->pause_and_flush_count(), 1);

  // Destroying while parked in kFlushed wakes and joins the thread cleanly.
  sink.reset();
}

TEST_F(AudioTrackAudioSinkTest, FlushReturnsFalseAfterThreadExitsOnError) {
  auto fake_track = std::make_unique<FakeAudioTrack>(
      /*channels=*/2, /*sampling_frequency_hz=*/48000,
      kSbMediaAudioSampleTypeFloat32);
  FakeAudioTrack* track_ptr = fake_track.get();
  track_ptr->set_write_error(-1);

  AudioTrackAudioSinkType::Callbacks callbacks{
      UpdateSourceStatusCB,
      ConsumeFramesCB,
      ErrorCB,
  };

  auto sink = AudioTrackAudioSink::CreateForTesting(
      /*channels=*/2, /*sampling_frequency_hz=*/48000,
      kSbMediaAudioSampleTypeFloat32, frame_buffers_,
      /*frames_per_channel=*/1024, /*preferred_buffer_size=*/512, callbacks,
      /*start_media_time=*/0,
      /*tunnel_mode_audio_session_id=*/std::nullopt,
      AudioTrackAudioSinkType::Options{}, std::move(fake_track), this);

  ASSERT_NE(sink, nullptr);

  int elapsed_ms = 0;
  while (!error_reported_ && elapsed_ms < 1000) {
    usleep(10'000);
    elapsed_ms += 10;
  }
  ASSERT_TRUE(error_reported_);

  // Flush() must return false instead of deadlocking once the audio thread has
  // exited after reporting an error.
  EXPECT_FALSE(sink->Flush());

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

}  // namespace
}  // namespace starboard
