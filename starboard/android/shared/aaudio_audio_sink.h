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

#ifndef STARBOARD_ANDROID_SHARED_AAUDIO_AUDIO_SINK_H_
#define STARBOARD_ANDROID_SHARED_AAUDIO_AUDIO_SINK_H_

#include <aaudio/AAudio.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>

#include "starboard/android/shared/audio_sink_android.h"
#include "starboard/audio_sink.h"
#include "starboard/common/pass_key.h"
#include "starboard/media.h"

namespace starboard {

// AaudioAudioSink is a pull-based audio sink implementation using the
// Android NDK AAudio data callback API.
//
// Audio frames are pulled directly by AAudio on its real-time OS audio thread
// whenever the audio hardware is ready for new data, minimizing startup
// and switch latency.
//
// Expected lifetime / ownership:
// Instances are created via AaudioAudioSink::Create() and owned by
// AudioRendererSinkAndroid on the player worker thread. The underlying AAudio
// stream is owned by a ref-counted StreamController; all stream operations
// (open/start/stop/close) across all sinks run serially on a single
// process-wide "aaudio_worker" thread, so Create() and ~AaudioAudioSink()
// never block on AAudio and a stream is opened only after streams of
// previously destroyed sinks are closed. AAudio callbacks hold only a weak
// reference to the StreamController, so a late callback never touches a
// destroyed sink or controller.
//
// Threading model:
// - Control methods (SetVolume, SetPlaybackRate, SetStartTime, Flush, Resume)
//   are called on the Cobalt player worker thread.
// - OnAudioData() runs on the AAudio callback thread and never blocks (atomics
//   and the try-locked callback mutex of the StreamController).
// - Errors are reported to |callbacks_.error| from the AAudio error callback
//   thread or the "aaudio_worker" thread, never after the sink starts being
//   destroyed.
class AaudioAudioSink final : public AudioSinkAndroid {
 public:
  struct Callbacks {
    SbAudioSinkUpdateSourceStatusFunc update_source_status;
    SbAudioSinkPrivate::ConsumeFramesFunc consume_frames;
    SbAudioSinkPrivate::ErrorFunc error;
  };

  static bool IsSupported(SbMediaAudioSampleType sample_type);

  // Returns immediately without opening the AAudio stream; the stream is
  // opened and started asynchronously. Until the stream is running, no frames
  // are consumed. If the stream can't be opened after retries,
  // |callbacks.error| is called with |capability_changed| set to true, and for
  // a while later calls return nullptr for the same |channels|, |sample_rate|,
  // and |performance_mode|, so the caller falls back to another sink when the
  // player is recreated.
  static std::unique_ptr<AaudioAudioSink> Create(
      int channels,
      int sample_rate,
      SbMediaAudioSampleType sample_type,
      SbAudioSinkFrameBuffers frame_buffers,
      int frames_per_channel,
      Callbacks callbacks,
      bool is_web_audio,
      void* context,
      aaudio_performance_mode_t performance_mode);

  AaudioAudioSink(PassKey<AaudioAudioSink>,
                  int channels,
                  SbAudioSinkFrameBuffers frame_buffers,
                  int frames_per_channel,
                  Callbacks callbacks,
                  void* context);
  ~AaudioAudioSink() override;

  void SetPlaybackRate(double playback_rate) override;
  void SetVolume(double volume) override;
  bool Flush() override;
  void Resume() override;
  void SetStartTime(int64_t start_time_us) override;

  // Simulates an AAudio data callback for the current stream on the calling
  // thread.
  aaudio_data_callback_result_t SimulateAudioDataForTesting(void* audio_data,
                                                            int32_t num_frames);
  // Simulates an AAudio error callback for the current stream on the calling
  // thread.
  void SimulateErrorForTesting(aaudio_result_t error);
  // Returns the number of streams successfully opened and started by this
  // sink.
  int GetStreamOpenCountForTesting() const;
  // Makes the next |count| attempts to open a stream fail.
  static void SetOpenFailuresForTesting(int count);
  static void ResetUnsupportedFormatsForTesting();
  // Waits until stream operations due now on "aaudio_worker" (e.g. closing
  // streams of destroyed sinks) have finished. Does not wait for delayed
  // operations such as open retries.
  static void WaitForPendingStreamOperationsForTesting();

 private:
  class StreamController;

  // Called by StreamController with its callback mutex held and only while the
  // sink is attached to it.
  aaudio_data_callback_result_t OnAudioData(void* audio_data,
                                            int32_t num_frames);
  void ReportError(bool capability_changed, const std::string& message);

  void CopyFromFrameBuffer(int offset_in_frames,
                           int num_frames,
                           float volume,
                           float* dest) const;
  void WriteSilence(float* dest, int num_frames) const;

  const int channels_;
  void* const frame_buffer_;
  const int frames_per_channel_;
  const Callbacks callbacks_;
  void* const context_;

  std::shared_ptr<StreamController> controller_;

  // Latched true by Flush() until Resume() resumes consumption.
  // Guarded by |controller_|'s callback mutex.
  bool flushed_ = false;
  std::atomic<float> volume_ = 1.0f;
  std::atomic<float> playback_rate_ = 1.0f;
};

}  // namespace starboard

#endif  // STARBOARD_ANDROID_SHARED_AAUDIO_AUDIO_SINK_H_
