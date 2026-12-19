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

#include <android/api-level.h>

#include <algorithm>
#include <cstring>
#include <mutex>

#include "starboard/android/shared/aaudio_loader.h"
#include "starboard/common/check_op.h"
#include "starboard/common/log.h"
#include "starboard/common/time.h"

namespace starboard {
namespace {

void CopyWithVolume(const float* src,
                    int num_samples,
                    float volume,
                    float* dest) {
  if (volume == 1.0f) {
    std::memcpy(dest, src, num_samples * sizeof(float));
    return;
  }
  for (int i = 0; i < num_samples; ++i) {
    dest[i] = src[i] * volume;
  }
}

}  // namespace

// static
bool AaudioAudioSink::IsSupported(SbMediaAudioSampleType sample_type) {
  return sample_type == kSbMediaAudioSampleTypeFloat32 &&
         android_get_device_api_level() >= 28 && AAudio::Load();
}

// static
std::unique_ptr<AaudioAudioSink> AaudioAudioSink::Create(
    int channels,
    int sample_rate,
    SbMediaAudioSampleType sample_type,
    SbAudioSinkFrameBuffers frame_buffers,
    int frames_per_channel,
    Callbacks callbacks,
    bool is_web_audio,
    void* context,
    aaudio_performance_mode_t performance_mode) {
  if (sample_type != kSbMediaAudioSampleTypeFloat32) {
    SB_LOG(WARNING) << "AaudioAudioSink only supports Float32 sample type.";
    return nullptr;
  }
  if (!AAudio::Load()) {
    SB_LOG(WARNING) << "AAudio library is not available.";
    return nullptr;
  }

  auto sink = std::make_unique<AaudioAudioSink>(
      PassKey<AaudioAudioSink>(), channels, frame_buffers, frames_per_channel,
      callbacks, context);
  sink->controller_ = AaudioStreamController::Create(
      sink.get(), channels, sample_rate, frames_per_channel, is_web_audio,
      performance_mode);
  sink->controller_->Start();
  return sink;
}

AaudioAudioSink::AaudioAudioSink(PassKey<AaudioAudioSink>,
                                 int channels,
                                 SbAudioSinkFrameBuffers frame_buffers,
                                 int frames_per_channel,
                                 Callbacks callbacks,
                                 void* context)
    : channels_(channels),
      frame_buffer_(frame_buffers[0]),
      frames_per_channel_(frames_per_channel),
      callbacks_(callbacks),
      context_(context) {
  SB_CHECK(callbacks_.update_source_status);
  SB_CHECK(callbacks_.consume_frames);
  SB_CHECK(frame_buffer_);
}

AaudioAudioSink::~AaudioAudioSink() {
  if (controller_) {
    // Waits only for an in-flight callback to return. The stream is stopped
    // and closed asynchronously on the worker thread, so this doesn't block
    // on AAudio. Must run before other members are destroyed.
    controller_->DetachDelegateAndShutdown();
  }
}

void AaudioAudioSink::SetPlaybackRate(double playback_rate) {
  // AaudioAudioSink only supports 0.0 (pause) and 1.0 (play). Variable playback
  // rates (e.g. 0.5x, 1.25x, 2.0x) are time-stretched upstream by
  // AudioRendererPcm using Sonic since AllowDirectPlaybackRateSetting() returns
  // false.
  SB_CHECK(playback_rate == 0.0 || playback_rate == 1.0);
  playback_rate_.store(static_cast<float>(playback_rate),
                       std::memory_order_relaxed);
}

void AaudioAudioSink::SetVolume(double volume) {
  volume_.store(static_cast<float>(volume), std::memory_order_relaxed);
}

bool AaudioAudioSink::Flush() {
  // Acquire the callback mutex to wait for any in-flight OnAudioData() call.
  std::lock_guard lock(controller_->callback_mutex());
  flushed_ = true;
  return true;
}

void AaudioAudioSink::Resume() {
  std::lock_guard lock(controller_->callback_mutex());
  flushed_ = false;
}

void AaudioAudioSink::SetStartTime(int64_t /*start_time_us*/) {
  // Unused: AaudioAudioSink does not support tunnel mode, which is the only
  // consumer of start_time_us.
}

aaudio_data_callback_result_t AaudioAudioSink::SimulateAudioDataForTesting(
    void* audio_data,
    int32_t num_frames) {
  return controller_->SimulateAudioDataForTesting(audio_data, num_frames);
}

void AaudioAudioSink::SimulateErrorForTesting(aaudio_result_t error) {
  controller_->SimulateErrorForTesting(error);
}

int AaudioAudioSink::GetStreamOpenCountForTesting() const {
  return controller_->open_count_for_testing();
}

// static
void AaudioAudioSink::WaitForPendingStreamOperationsForTesting() {
  AaudioStreamController::WaitForPendingStreamOperationsForTesting();
}

// TODO: b/561166288 - Add unit tests for OnAudioData() (ring buffer
// wrap-around, underrun padding, volume, and pause).
aaudio_data_callback_result_t AaudioAudioSink::OnAudioData(void* audio_data,
                                                           int32_t num_frames) {
  float* dest = static_cast<float*>(audio_data);

  // If the sink is flushed, output silence and skip update_source_status() and
  // consume_frames() until Resume() clears it so callbacks during seek never
  // consume stale pre-seek frames.
  if (flushed_) {
    WriteSilence(dest, num_frames);
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
  }

  int frames_in_buffer = 0;
  int offset_in_frames = 0;
  bool is_playing = false;
  bool is_eos_reached = false;

  callbacks_.update_source_status(&frames_in_buffer, &offset_in_frames,
                                  &is_playing, &is_eos_reached, context_);

  const bool is_paused = playback_rate_.load(std::memory_order_relaxed) == 0.0f;
  if (!is_playing || is_paused || frames_in_buffer <= 0) {
    WriteSilence(dest, num_frames);
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
  }

  // On underrun, play what's available and pad the rest with silence.
  const int frames_to_copy = std::min<int>(num_frames, frames_in_buffer);
  CopyFromFrameBuffer(offset_in_frames, frames_to_copy,
                      volume_.load(std::memory_order_relaxed), dest);
  WriteSilence(dest + frames_to_copy * channels_, num_frames - frames_to_copy);

  // TODO: b/561166288 - Frames are reported as consumed when copied, not when
  // presented, so media time leads actual output by the output latency. Report
  // presented frames via Stream_GetTimestamp(), like AudioTrackAudioSink.
  callbacks_.consume_frames(frames_to_copy, CurrentMonotonicTime(), context_);
  return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

// TODO: b/561166288 - When the output device changes (e.g. speaker to
// Bluetooth), AAudio may reroute without AAUDIO_ERROR_DISCONNECTED, so the
// stream isn't reopened and media time isn't resynced to the new latency.
// Detect it and flush, like AudioTrackAudioSink does on
// AudioDeviceChange::kResetAndContinue.
void AaudioAudioSink::ReportError(bool capability_changed,
                                  const std::string& message) {
  if (!callbacks_.error) {
    return;
  }
  callbacks_.error(capability_changed, message, context_);
}

void AaudioAudioSink::CopyFromFrameBuffer(int offset_in_frames,
                                          int num_frames,
                                          float volume,
                                          float* dest) const {
  SB_CHECK_GE(offset_in_frames, 0);
  SB_CHECK_LT(offset_in_frames, frames_per_channel_);
  SB_CHECK_LE(num_frames, frames_per_channel_);

  const float* src = static_cast<const float*>(frame_buffer_);
  const int frames_before_wrap =
      std::min(num_frames, frames_per_channel_ - offset_in_frames);
  const int frames_after_wrap = num_frames - frames_before_wrap;

  CopyWithVolume(src + offset_in_frames * channels_,
                 frames_before_wrap * channels_, volume, dest);
  if (frames_after_wrap <= 0) {
    return;
  }
  CopyWithVolume(src, frames_after_wrap * channels_, volume,
                 dest + frames_before_wrap * channels_);
}

void AaudioAudioSink::WriteSilence(float* dest, int num_frames) const {
  std::fill_n(dest, num_frames * channels_, 0.0f);
}

}  // namespace starboard
