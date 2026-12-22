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

#ifndef STARBOARD_ANDROID_SHARED_AAUDIO_STREAM_CONTROLLER_H_
#define STARBOARD_ANDROID_SHARED_AAUDIO_STREAM_CONTROLLER_H_

#include <aaudio/AAudio.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>

#include "starboard/common/pass_key.h"

namespace starboard {

// Owns the AAudio stream of an AaudioAudioSink. All stream operations
// (open/start/stop/close) across all controllers run serially on a single
// process-wide "aaudio_worker" thread, and the tasks posted there keep the
// controller alive.
//
// The delegate detaches itself via DetachDelegateAndShutdown() (under
// |callback_mutex_|), after which callbacks output silence and never call into
// the delegate. AAudio callbacks hold only a weak reference to the controller
// via a CallbackHandle freed 10 s after AAudioStream_close(), so a late
// callback never touches a destroyed delegate or controller.
class AaudioStreamController final
    : public std::enable_shared_from_this<AaudioStreamController> {
 public:
  class Delegate {
   public:
    // Called with callback_mutex() held on the AAudio data callback thread
    // (or the calling thread of SimulateAudioDataForTesting()), only while the
    // delegate is still attached.
    virtual aaudio_data_callback_result_t OnAudioData(void* audio_data,
                                                      int32_t num_frames) = 0;

    // Called with callback_mutex() held on the AAudio error callback thread or
    // "aaudio_worker", only while the delegate is still attached.
    virtual void ReportError(bool capability_changed,
                             const std::string& message) = 0;

   protected:
    virtual ~Delegate() = default;
  };

  static std::shared_ptr<AaudioStreamController> Create(
      Delegate* delegate,
      int channels,
      int sample_rate,
      int frames_per_channel,
      bool is_web_audio,
      aaudio_performance_mode_t performance_mode);

  AaudioStreamController(PassKey<AaudioStreamController>,
                         Delegate* delegate,
                         int channels,
                         int sample_rate,
                         int frames_per_channel,
                         bool is_web_audio,
                         aaudio_performance_mode_t performance_mode);
  ~AaudioStreamController();

  AaudioStreamController(const AaudioStreamController&) = delete;
  AaudioStreamController& operator=(const AaudioStreamController&) = delete;

  // Posts opening and starting the AAudio stream on "aaudio_worker".
  void Start();

  // Called by the delegate destructor on the player thread. Never blocks on
  // AAudio: it only waits for an in-flight callback to return, then posts
  // stopping and closing the stream to "aaudio_worker".
  void DetachDelegateAndShutdown();

  std::mutex& callback_mutex() { return callback_mutex_; }

  int open_count_for_testing() const { return open_count_.load(); }
  aaudio_data_callback_result_t SimulateAudioDataForTesting(void* audio_data,
                                                            int32_t num_frames);
  void SimulateErrorForTesting(aaudio_result_t error);

  // Waits until stream operations due now on "aaudio_worker" (e.g. closing
  // streams of destroyed sinks) have finished. Does not wait for delayed
  // operations such as deferred callback-handle cleanup.
  static void WaitForPendingStreamOperationsForTesting();

 private:
  struct CallbackHandle;

  static aaudio_data_callback_result_t DataCallback(AAudioStream* stream,
                                                    void* user_data,
                                                    void* audio_data,
                                                    int32_t num_frames);
  static void ErrorCallback(AAudioStream* stream,
                            void* user_data,
                            aaudio_result_t error);

  void OpenAndStartStream();
  aaudio_result_t TryOpenAndStartStream();
  void CloseStream();

  aaudio_data_callback_result_t OnAudioData(int generation,
                                            void* audio_data,
                                            int32_t num_frames);
  void OnAudioError(int generation, aaudio_result_t error);
  void ReportError(bool capability_changed, const std::string& message);

  const int channels_;
  const int sample_rate_;
  const int frames_per_channel_;
  const bool is_web_audio_;
  const aaudio_performance_mode_t performance_mode_;

  // Guards |delegate_| and delegate state accessed during callbacks. Held
  // while calling into |delegate_|, so DetachDelegateAndShutdown() waits for
  // in-flight callbacks.
  std::mutex callback_mutex_;
  Delegate* delegate_;  // Guarded by |callback_mutex_|.

  std::atomic_bool quit_ = false;
  // Generation of the stream whose callbacks are forwarded to the delegate, 0
  // if none.
  std::atomic_int active_generation_ = 0;
  std::atomic_int open_count_ = 0;

  // Only accessed on "aaudio_worker".
  AAudioStream* stream_ = nullptr;
  bool stream_started_ = false;
  CallbackHandle* handle_ = nullptr;
  int last_generation_ = 0;
  int64_t delay_before_close_us_ = 0;
};

}  // namespace starboard

#endif  // STARBOARD_ANDROID_SHARED_AAUDIO_STREAM_CONTROLLER_H_
