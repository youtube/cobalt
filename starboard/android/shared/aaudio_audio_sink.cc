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
#include <unistd.h>

#include <algorithm>
#include <cstring>
#include <optional>
#include <utility>

#include "starboard/android/shared/aaudio_loader.h"
#include "starboard/android/shared/device_quirks.h"
#include "starboard/common/check_op.h"
#include "starboard/common/log.h"
#include "starboard/common/time.h"
#include "starboard/shared/starboard/audio_sink/audio_sink_internal.h"

namespace starboard {
namespace {

aaudio_data_callback_result_t AudioDataCallback(AAudioStream* /*stream*/,
                                                void* user_data,
                                                void* audio_data,
                                                int32_t num_frames) {
  auto* sink = static_cast<AaudioAudioSink*>(user_data);
  return sink->OnAudioData(audio_data, num_frames);
}

void AudioErrorCallback(AAudioStream* /*stream*/,
                        void* user_data,
                        aaudio_result_t error) {
  auto* sink = static_cast<AaudioAudioSink*>(user_data);
  sink->OnAudioError(error);
}

struct AAudioStreamBuilderDeleter {
  void operator()(AAudioStreamBuilder* builder) const {
    if (!builder) {
      return;
    }
    AAudio::StreamBuilder_Delete(builder);
  }
};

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

// Same as Oboe's AudioStream::calculateDefaultDelayBeforeCloseMillis(): one
// burst plus 1 ms of margin, clamped to [10, 100] ms.
int64_t GetDelayBeforeCloseUs(int burst_frames, int sample_rate) {
  constexpr int64_t kMinDelayBeforeCloseMs = 10;
  constexpr int64_t kMaxDelayBeforeCloseMs = 100;
  const int64_t burst_ms =
      sample_rate > 0 ? burst_frames * 1'000LL / sample_rate : 0;
  const int64_t delay_ms =
      std::clamp(1 + burst_ms, kMinDelayBeforeCloseMs, kMaxDelayBeforeCloseMs);
  return delay_ms * 1'000;
}

const char* PerformanceModeToString(aaudio_performance_mode_t mode) {
  switch (mode) {
    case AAUDIO_PERFORMANCE_MODE_NONE:
      return "NONE";
    case AAUDIO_PERFORMANCE_MODE_POWER_SAVING:
      return "POWER_SAVING";
    case AAUDIO_PERFORMANCE_MODE_LOW_LATENCY:
      return "LOW_LATENCY";
    default:
      SB_NOTREACHED();
      return "UNKNOWN";
  }
}

const char* SharingModeToString(aaudio_sharing_mode_t mode) {
  switch (mode) {
    case AAUDIO_SHARING_MODE_EXCLUSIVE:
      return "EXCLUSIVE";
    case AAUDIO_SHARING_MODE_SHARED:
      return "SHARED";
    default:
      SB_NOTREACHED();
      return "UNKNOWN";
  }
}

// Only shrink the buffer to 2 bursts when Android actually granted LOW_LATENCY
// (e.g. MMAP / FastMixer). When Android uses NONE (legacy AudioStreamTrack,
// e.g. 44.1 kHz fallback or explicit NONE mode; see b/565474970), leave
// Android's default buffer size untouched: legacy AudioStreamTrack already
// defaults to capacity, and shrinking it to 2 bursts causes continuous
// underruns and slow playback.
std::optional<int32_t> GetTargetBufferFrames(
    aaudio_performance_mode_t negotiated_perf_mode,
    int32_t burst_frames) {
  if (negotiated_perf_mode == AAUDIO_PERFORMANCE_MODE_LOW_LATENCY &&
      burst_frames > 0) {
    return burst_frames * 2;
  }
  return std::nullopt;
}
}  // namespace

void AaudioAudioSink::AAudioStreamDeleter::operator()(
    AAudioStream* stream) const {
  if (!stream) {
    return;
  }

  AAudio::Stream_RequestStop(stream);
  // Before Android 12 (S, API level 31), AAudioStream_close() doesn't wait
  // for the callback thread, so callbacks may still run after requestStop()
  // and even after close() returns (crbug.com/1183255). Like Oboe's
  // sleepBeforeClose(), give them time to finish.
  if (DeviceQuirks::ForCurrentDevice().needs_aaudio_close_delay) {
    usleep(delay_before_close_us);
  }
  AAudio::Stream_Close(stream);
}

// static
bool AaudioAudioSink::IsSupported(SbMediaAudioSampleType sample_type) {
  return sample_type == kSbMediaAudioSampleTypeFloat32 &&
         DeviceQuirks::ForCurrentDevice().supports_aaudio && AAudio::Load();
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

  AAudioStreamBuilder* raw_builder = nullptr;
  if (aaudio_result_t result = AAudio::CreateStreamBuilder(&raw_builder);
      result != AAUDIO_OK || !raw_builder) {
    SB_LOG(ERROR) << "Failed to create AAudioStreamBuilder: "
                  << AAudio::ConvertResultToText(result);
    return nullptr;
  }
  std::unique_ptr<AAudioStreamBuilder, AAudioStreamBuilderDeleter> builder(
      raw_builder);

  AAudio::StreamBuilder_SetDirection(builder.get(), AAUDIO_DIRECTION_OUTPUT);
  AAudio::StreamBuilder_SetSampleRate(builder.get(), sample_rate);
  AAudio::StreamBuilder_SetChannelCount(builder.get(), channels);
  AAudio::StreamBuilder_SetFormat(builder.get(), AAUDIO_FORMAT_PCM_FLOAT);
  AAudio::StreamBuilder_SetSharingMode(builder.get(),
                                       AAUDIO_SHARING_MODE_SHARED);
  AAudio::StreamBuilder_SetPerformanceMode(builder.get(), performance_mode);
  AAudio::StreamBuilder_SetUsage(builder.get(), is_web_audio
                                                    ? AAUDIO_USAGE_NOTIFICATION
                                                    : AAUDIO_USAGE_MEDIA);
  AAudio::StreamBuilder_SetContentType(
      builder.get(),
      is_web_audio ? AAUDIO_CONTENT_TYPE_MUSIC : AAUDIO_CONTENT_TYPE_MOVIE);

  auto sink = std::make_unique<AaudioAudioSink>(
      PassKey<AaudioAudioSink>(), channels, frame_buffers, frames_per_channel,
      callbacks, context);

  AAudio::StreamBuilder_SetDataCallback(builder.get(), AudioDataCallback,
                                        sink.get());
  AAudio::StreamBuilder_SetErrorCallback(builder.get(), AudioErrorCallback,
                                         sink.get());

  AAudioStream* raw_stream = nullptr;
  if (aaudio_result_t result =
          AAudio::StreamBuilder_OpenStream(builder.get(), &raw_stream);
      result != AAUDIO_OK || !raw_stream) {
    SB_LOG(ERROR) << "Failed to open AAudioStream: "
                  << AAudio::ConvertResultToText(result);
    return nullptr;
  }
  const int32_t burst_frames = AAudio::Stream_GetFramesPerBurst(raw_stream);
  const aaudio_performance_mode_t negotiated_perf_mode =
      AAudio::Stream_GetPerformanceMode(raw_stream);
  const int32_t capacity_frames =
      AAudio::Stream_GetBufferCapacityInFrames(raw_stream);
  std::unique_ptr<AAudioStream, AAudioStreamDeleter> stream(
      raw_stream,
      AAudioStreamDeleter{GetDelayBeforeCloseUs(burst_frames, sample_rate)});
  if (std::optional<int32_t> frames =
          GetTargetBufferFrames(negotiated_perf_mode, burst_frames)) {
    if (aaudio_result_t result =
            AAudio::Stream_SetBufferSizeInFrames(stream.get(), *frames);
        result < 0) {
      SB_LOG(WARNING) << "Failed to set AAudio buffer size to " << *frames
                      << " frames: " << AAudio::ConvertResultToText(result);
    }
  }

  if (aaudio_result_t result = AAudio::Stream_RequestStart(stream.get());
      result != AAUDIO_OK) {
    SB_LOG(ERROR) << "Failed to start AAudioStream: "
                  << AAudio::ConvertResultToText(result);
    return nullptr;
  }

  SB_LOG(INFO)
      << "AaudioAudioSink (Pull Mode) created: channels=" << channels
      << ", rate=" << sample_rate << ", sink_buffer_size=" << frames_per_channel
      << ", burst=" << burst_frames
      << ", requested_perf_mode=" << PerformanceModeToString(performance_mode)
      << ", perf_mode=" << PerformanceModeToString(negotiated_perf_mode)
      << ", sharing_mode="
      << SharingModeToString(AAudio::Stream_GetSharingMode(stream.get()))
      << ", capacity=" << capacity_frames << ", stream_buffer_size="
      << AAudio::Stream_GetBufferSizeInFrames(stream.get());
  sink->stream_ = std::move(stream);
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
  quit_.store(true, std::memory_order_release);
  if (stream_) {
    // Blocks until the AAudio callback thread exits (best effort before
    // Android 12, see AAudioStreamDeleter). Must run before other members are
    // destroyed.
    stream_.reset();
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
  // Acquire |flush_mutex_| to wait for any in-flight OnAudioData() callback.
  std::lock_guard lock(flush_mutex_);
  flushed_ = true;
  return true;
}

void AaudioAudioSink::Resume() {
  std::lock_guard lock(flush_mutex_);
  flushed_ = false;
}

void AaudioAudioSink::SetStartTime(int64_t /*start_time_us*/) {
  // Unused: AaudioAudioSink does not support tunnel mode, which is the only
  // consumer of start_time_us.
}

// TODO: b/561166288 - Add unit tests for OnAudioData() (ring buffer
// wrap-around, underrun padding, volume, and pause).
aaudio_data_callback_result_t AaudioAudioSink::OnAudioData(void* audio_data,
                                                           int32_t num_frames) {
  if (quit_.load(std::memory_order_acquire)) {
    return AAUDIO_CALLBACK_RESULT_STOP;
  }

  float* dest = static_cast<float*>(audio_data);

  // If we don't acquire |flush_mutex_| (Flush() or Resume() is running) or the
  // sink is flushed, output silence and skip update_source_status() and
  // consume_frames() until Resume() clears it so callbacks during seek never
  // consume stale pre-seek frames.
  std::unique_lock lock(flush_mutex_, std::try_to_lock);
  if (!lock.owns_lock() || flushed_) {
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
// Bluetooth), AAudio may reroute without AAUDIO_ERROR_DISCONNECTED, so this is
// never called and media time isn't resynced to the new latency. Detect it and
// flush, like AudioTrackAudioSink does on AudioDeviceChange::kResetAndContinue.
void AaudioAudioSink::OnAudioError(aaudio_result_t error) {
  SB_LOG(WARNING) << "AAudio pull stream error: "
                  << AAudio::ConvertResultToText(error);
  if (!callbacks_.error) {
    return;
  }

  const bool capability_changed = (error == AAUDIO_ERROR_DISCONNECTED);
  callbacks_.error(capability_changed, "AAudio stream error", context_);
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
