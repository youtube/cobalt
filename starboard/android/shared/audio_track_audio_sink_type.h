// Copyright 2017 The Cobalt Authors. All Rights Reserved.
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

#ifndef STARBOARD_ANDROID_SHARED_AUDIO_TRACK_AUDIO_SINK_TYPE_H_
#define STARBOARD_ANDROID_SHARED_AUDIO_TRACK_AUDIO_SINK_TYPE_H_

#include <atomic>
#include <condition_variable>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <ostream>
#include <string>
#include <thread>
#include <vector>

#include "base/memory/raw_ptr.h"
#include "starboard/android/shared/audio_sink_android.h"
#include "starboard/android/shared/audio_sink_min_required_frames_tester.h"
#include "starboard/android/shared/audio_track.h"
#include "starboard/audio_sink.h"
#include "starboard/common/pass_key.h"
#include "starboard/common/thread.h"
#include "starboard/configuration.h"
#include "starboard/shared/internal_only.h"
#include "starboard/shared/starboard/audio_sink/audio_sink_internal.h"

namespace starboard {

class AudioTrackAudioSinkType : public SbAudioSinkPrivate::Type {
 public:
  static int GetMinBufferSizeInFrames(int channels,
                                      SbMediaAudioSampleType sample_type,
                                      int sampling_frequency_hz);

  AudioTrackAudioSinkType();

  struct Callbacks {
    SbAudioSinkUpdateSourceStatusFunc update_source_status;
    SbAudioSinkPrivate::ConsumeFramesFunc consume_frames;
    SbAudioSinkPrivate::ErrorFunc error;
  };

  struct Options {
    bool allow_audio_writing_on_pause = false;
    bool pause_using_audio_track_state = false;
    bool restart_on_audio_threshold_growth = false;
  };

  SbAudioSink Create(
      int channels,
      int sampling_frequency_hz,
      SbMediaAudioSampleType audio_sample_type,
      SbAudioSinkFrameBuffers frame_buffers,
      int frames_per_channel,
      SbAudioSinkUpdateSourceStatusFunc update_source_status_func,
      SbAudioSinkPrivate::ConsumeFramesFunc consume_frames_func,
      SbAudioSinkPrivate::ErrorFunc error_func,
      void* context) override;
  SbAudioSink Create(int channels,
                     int sampling_frequency_hz,
                     SbMediaAudioSampleType audio_sample_type,
                     SbAudioSinkFrameBuffers frame_buffers,
                     int frames_per_channel,
                     Callbacks callbacks,
                     int64_t start_time,
                     std::optional<int> tunnel_mode_audio_session_id,
                     bool is_web_audio,
                     const Options& options,
                     void* context);

  void TestMinRequiredFrames();

 private:
  int GetMinBufferSizeInFramesInternal(int channels,
                                       SbMediaAudioSampleType sample_type,
                                       int sampling_frequency_hz);

  std::mutex min_required_frames_map_mutex_;
  // The minimum frames required to avoid underruns of different frequencies.
  std::map<int, int> min_required_frames_map_;
  AudioSinkMinRequiredFramesTester min_required_frames_tester_;
  bool has_remote_audio_output_ = false;
};

std::ostream& operator<<(std::ostream& os,
                         const AudioTrackAudioSinkType::Options& options);

class AudioTrackAudioSink : public AudioSinkAndroid {
 public:
  static std::unique_ptr<AudioTrackAudioSink> Create(
      int channels,
      int sampling_frequency_hz,
      SbMediaAudioSampleType sample_type,
      SbAudioSinkFrameBuffers frame_buffers,
      int frames_per_channel,
      int preferred_buffer_size,
      AudioTrackAudioSinkType::Callbacks callbacks,
      int64_t start_media_time,
      std::optional<int> tunnel_mode_audio_session_id,
      bool is_web_audio,
      const AudioTrackAudioSinkType::Options& options,
      void* context);
  static std::unique_ptr<AudioTrackAudioSink> CreateForTesting(
      int channels,
      int sampling_frequency_hz,
      SbMediaAudioSampleType sample_type,
      SbAudioSinkFrameBuffers frame_buffers,
      int frames_per_channel,
      int preferred_buffer_size,
      AudioTrackAudioSinkType::Callbacks callbacks,
      int64_t start_media_time,
      std::optional<int> tunnel_mode_audio_session_id,
      const AudioTrackAudioSinkType::Options& options,
      std::unique_ptr<AudioTrack> fake_audio_track,
      void* context);

  AudioTrackAudioSink(PassKey<AudioTrackAudioSink>,
                      int channels,
                      int sampling_frequency_hz,
                      SbMediaAudioSampleType sample_type,
                      SbAudioSinkFrameBuffers frame_buffers,
                      int frames_per_channel,
                      int preferred_buffer_size,
                      AudioTrackAudioSinkType::Callbacks callbacks,
                      int64_t start_media_time,
                      std::optional<int> tunnel_mode_audio_session_id,
                      const AudioTrackAudioSinkType::Options& options,
                      std::unique_ptr<AudioTrack> audio_track,
                      void* context);
  ~AudioTrackAudioSink() override;

  void SetPlaybackRate(double playback_rate) override;

  void SetVolume(double volume) override;
  bool Flush() override;
  void Resume() override;
  void SetStartTime(int64_t start_time_us) override {
    start_time_.store(start_time_us);
  }

  int GetUnderrunCount();
  int GetStartThresholdInFrames();

 private:
  class AudioTrackOutThread;

  void AudioThreadFunc();
  // Called on the audio thread after it has flushed for a Flush() request.
  // Unblocks Flush() and waits until Resume() is called or the sink is
  // destroyed. Returns false if the sink is being destroyed.
  bool NotifyFlushedAndWaitForResume();
  void SpawnThread();

  int WriteData(const void* buffer, int size, int64_t sync_time);

  void ReportError(bool capability_changed, const std::string& error_message);

  enum class StartThresholdAction {
    kNone,
    kResetAndFlush,
    kRestartPlayer,
  };

  // Called while the playback head is stalled. Checks, at most once every
  // |kStartThresholdCheckIntervalUs| and only after the playback head has been
  // stalled for at least that long, whether the start threshold of
  // |audio_track_| has grown (e.g. after the platform recreated the track for
  // a higher latency route, b/573043984). Returns |kResetAndFlush| if the new
  // threshold still fits in the sink buffer so unconsumed frames can be re-fed
  // to the recreated track, or reports a capability changed error and returns
  // |kRestartPlayer| if the new threshold exceeds what the sink can provide.
  StartThresholdAction CheckStartThresholdOnStall(int64_t stalled_duration_us,
                                                  int64_t now_us);

  int64_t GetFramesDurationUs(int64_t frames) const;

  const int channels_;
  const int sampling_frequency_hz_;
  const SbMediaAudioSampleType sample_type_;
  const raw_ptr<void> frame_buffer_;
  const int frames_per_channel_;
  const AudioTrackAudioSinkType::Callbacks callbacks_;
  std::atomic<int64_t> start_time_;  // microseconds
  const int max_frames_per_request_;
  const raw_ptr<void> context_;

  const bool allow_audio_writing_on_pause_;
  const bool pause_using_audio_track_state_;
  const bool restart_on_audio_threshold_growth_;

  // Guaranteed to be non-null.
  const std::unique_ptr<AudioTrack> audio_track_;
  // The start threshold of |audio_track_| when it was last queried. Only
  // accessed on the audio out thread after construction.
  int last_start_threshold_;
  std::optional<int64_t> last_start_threshold_check_at_us_;

  std::atomic_bool quit_{false};
  std::atomic_bool flush_requested_{false};
  // Tracks whether AudioTrack has entered PLAYSTATE_PLAYING since the last
  // PauseAndFlush() (used only when |pause_using_audio_track_state_| is true).
  std::atomic_bool is_flushed_{false};
  // Guaranteed to be non-null.
  const std::unique_ptr<Thread> audio_out_thread_;

  std::mutex mutex_;
  std::condition_variable cv_;
  std::thread::id audio_thread_id_;
  // Set by the audio thread once it has flushed for a Flush() request, and
  // cleared by Resume(). While set, the audio thread waits on |cv_|.
  bool waiting_for_resume_ = false;  // Guarded by |mutex_|.
  bool thread_exited_ = false;       // Guarded by |mutex_|.
  double playback_rate_ = 1.0;
};

}  // namespace starboard

#endif  // STARBOARD_ANDROID_SHARED_AUDIO_TRACK_AUDIO_SINK_TYPE_H_
