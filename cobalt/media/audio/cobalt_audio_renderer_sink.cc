// Copyright 2025 The Cobalt Authors. All Rights Reserved.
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

#include "cobalt/media/audio/cobalt_audio_renderer_sink.h"

#include <atomic>
#include <string_view>
#include <utility>

#include "base/containers/span.h"
#include "base/functional/bind.h"
#include "base/logging.h"
#include "base/memory/scoped_refptr.h"
#include "base/metrics/histogram_functions.h"
#include "base/notimplemented.h"
#include "base/task/bind_post_task.h"
#include "base/time/time.h"
#include "base/timer/elapsed_timer.h"
#include "cobalt/media/audio/audio_helpers.h"
#include "cobalt/media/audio/starboard_audio_sink_api.h"
#include "media/base/audio_glitch_info.h"
#include "media/base/audio_sample_types.h"
#include "media/base/starboard/sbmedia_histograms.h"

namespace media {

namespace {
const int kDefaultFramesPerRenderBufferPadding = 2;
const int kDefaultFramesPerRenderBufferPaddingMax = 8;

int AlignUp(int value, int alignment) {
  int decremented_value = value - 1;
  return decremented_value + alignment - (decremented_value % alignment);
}

// Records the latency of the SbAudioSink call |function_name| to
// |histogram_name|.
void RecordSbAudioSinkLatency(std::string_view histogram_name,
                              std::string_view function_name,
                              base::TimeDelta elapsed) {
  base::UmaHistogramCustomMicrosecondsTimes(histogram_name, elapsed,
                                            /*min=*/base::Microseconds(100),
                                            /*max=*/base::Seconds(1),
                                            /*buckets=*/50);
  LOG(INFO) << function_name << " took " << elapsed.InMicroseconds() << "us";
}

// Records the latency of an SbAudioSinkCreate() call. Every call after the
// first one in the process (e.g. from another AudioContext or Flush()) is
// recorded in the Subsequent variant.
void RecordSbAudioSinkCreateLatency(base::TimeDelta elapsed) {
  static std::atomic<bool> first_call_pending{true};

  const bool is_first_call = first_call_pending.exchange(false);
  RecordSbAudioSinkLatency(is_first_call
                               ? kSbAudioSinkCreateHistogram
                               : kSbAudioSinkCreateSubsequentHistogram,
                           is_first_call ? "First SbAudioSinkCreate()"
                                         : "Subsequent SbAudioSinkCreate()",
                           elapsed);
}

// Wraps SbAudioSinkGetMinBufferSizeInFrames() and records its latency to UMA.
int GetMinBufferSizeInFramesWithUmaLatency(
    StarboardAudioSinkApi* starboard_audio_sink_api,
    int channels,
    SbMediaAudioSampleType sample_type,
    int sampling_frequency_hz) {
  base::ElapsedTimer timer;
  int min_buffer_size_in_frames =
      starboard_audio_sink_api->GetMinBufferSizeInFrames(channels, sample_type,
                                                         sampling_frequency_hz);
  RecordSbAudioSinkLatency(kSbAudioSinkGetMinBufferSizeInFramesHistogram,
                           "SbAudioSinkGetMinBufferSizeInFrames()",
                           timer.Elapsed());
  return min_buffer_size_in_frames;
}

// Wraps SbAudioSinkCreate() and records its latency to UMA.
SbAudioSink CreateSbAudioSinkWithUmaLatency(
    StarboardAudioSinkApi* starboard_audio_sink_api,
    int channels,
    int sampling_frequency_hz,
    SbMediaAudioSampleType audio_sample_type,
    SbMediaAudioFrameStorageType audio_frame_storage_type,
    SbAudioSinkFrameBuffers frame_buffers,
    int frames_per_channel,
    SbAudioSinkUpdateSourceStatusFunc update_source_status_func,
    SbAudioSinkConsumeFramesFunc consume_frames_func,
    void* context) {
  base::ElapsedTimer timer;
  SbAudioSink audio_sink = starboard_audio_sink_api->Create(
      channels, sampling_frequency_hz, audio_sample_type,
      audio_frame_storage_type, frame_buffers, frames_per_channel,
      update_source_status_func, consume_frames_func, context);
  RecordSbAudioSinkCreateLatency(timer.Elapsed());
  return audio_sink;
}
}  // namespace

void SbAudioSinkDeleter::operator()(SbAudioSink sink) const {
  base::ElapsedTimer timer;
  api->Destroy(sink);
  RecordSbAudioSinkLatency(kSbAudioSinkDestroyHistogram, "SbAudioSinkDestroy()",
                           timer.Elapsed());
}

CobaltAudioRendererSink::CobaltAudioRendererSink(
    scoped_refptr<base::SequencedTaskRunner> sink_task_runner,
    StarboardAudioSinkApi* starboard_audio_sink_api)
    : sink_task_runner_(std::move(sink_task_runner)),
      starboard_audio_sink_api_(starboard_audio_sink_api) {
  CHECK(starboard_audio_sink_api_);
}

CobaltAudioRendererSink::~CobaltAudioRendererSink() = default;

void CobaltAudioRendererSink::Initialize(const AudioParameters& params,
                                         RenderCallback* callback) {
  DCHECK_CALLED_ON_VALID_THREAD(main_thread_checker_);
  LOG(INFO) << "CobaltAudioRendererSink::Initialize - called with following "
               "parameters:"
            << params.AsHumanReadableString();
  params_ = params;
  output_sample_type_ = GetPreferredOutputStarboardSampleType();

  DCHECK(callback);
  base::AutoLock lock(callback_lock_);
  DCHECK(!callback_);
  callback_ = callback;
}

void CobaltAudioRendererSink::Start() {
  DCHECK_CALLED_ON_VALID_THREAD(main_thread_checker_);
  // |callback_| is GUARDED_BY(|callback_lock_|), so even a DCHECK must read it
  // under the lock. Compile the block out of release builds so they don't
  // take the lock just for a DCHECK that compiles away.
#if DCHECK_IS_ON()
  {
    base::AutoLock lock(callback_lock_);
    DCHECK(callback_);
  }
#endif
  Run(base::BindOnce(&CobaltAudioRendererSink::StartInternal,
                     base::WrapRefCounted(this)));
}

void CobaltAudioRendererSink::Stop() {
  DCHECK_CALLED_ON_VALID_THREAD(main_thread_checker_);
  is_eos_reached_.store(true);
  {
    // Once |callback_| is cleared, UpdateSourceStatus() never calls Render()
    // again, which is what the AudioRendererSink contract requires of Stop().
    base::AutoLock lock(callback_lock_);
    callback_ = nullptr;
  }
  Run(base::BindOnce(&CobaltAudioRendererSink::StopInternal,
                     base::WrapRefCounted(this)));
}

void CobaltAudioRendererSink::Play() {
  is_playing_.store(true);
}

void CobaltAudioRendererSink::Pause() {
  is_playing_.store(false);
}

void CobaltAudioRendererSink::Flush() {
  DCHECK_CALLED_ON_VALID_THREAD(main_thread_checker_);
  if (sink_task_runner_) {
    // The flush runs later on the sink sequence; until then, stop pulling
    // frames into the sink that is about to be destroyed.
    pending_flushes_.fetch_add(1);
  }
  Run(base::BindOnce(&CobaltAudioRendererSink::FlushInternal,
                     base::WrapRefCounted(this)));
}

void CobaltAudioRendererSink::Run(base::OnceClosure task) {
  if (sink_task_runner_) {
    sink_task_runner_->PostTask(FROM_HERE, std::move(task));
    return;
  }
  std::move(task).Run();
}

void CobaltAudioRendererSink::StartInternal() {
  DCHECK(!audio_sink_);
  int frames_per_render_buffer = params_.frames_per_buffer();

  frames_per_channel_ = std::max(
      AlignUp(
          GetMinBufferSizeInFramesWithUmaLatency(
              starboard_audio_sink_api_, params_.channels(),
              output_sample_type_, params_.sample_rate()) +
              frames_per_render_buffer * kDefaultFramesPerRenderBufferPadding,
          frames_per_render_buffer),
      frames_per_render_buffer * kDefaultFramesPerRenderBufferPaddingMax);

  input_audio_bus_ = AudioBus::Create(params_);

  output_frame_buffer_ = std::make_unique<uint8_t[]>(
      frames_per_channel_ * params_.channels() *
      GetStarboardSampleTypeSize(output_sample_type_));

  CHECK_EQ(frames_per_channel_ % frames_per_render_buffer, 0);

  int nearest_supported_sample_rate =
      SbAudioSinkGetNearestSupportedSampleFrequency(params_.sample_rate());
  if (nearest_supported_sample_rate != params_.sample_rate()) {
    resample_ratio_ = static_cast<double>(params_.sample_rate() /
                                          nearest_supported_sample_rate);
    resampler_ = std::make_unique<MultiChannelResampler>(
        params_.channels(), resample_ratio_, frames_per_render_buffer,
        base::BindRepeating(&CobaltAudioRendererSink::ResamplerReadCallback,
                            base::Unretained(this)));
    resampler_->PrimeWithSilence();
    resampled_audio_bus_ = AudioBus::Create(params_);
  }

  output_frame_buffers_[0] = output_frame_buffer_.get();
  audio_sink_ = CreateAudioSink(nearest_supported_sample_rate);
  CHECK(audio_sink_);
}

void CobaltAudioRendererSink::StopInternal() {
  audio_sink_.reset();
}

void CobaltAudioRendererSink::FlushInternal() {
  if (!audio_sink_) {
    if (sink_task_runner_) {
      pending_flushes_.fetch_sub(1);
    }
    return;
  }
  // TODO(b/390468794) consolidate this recreation as it duplicates code from
  // Stop() and Start()
  audio_sink_.reset();
  frames_rendered_ = 0;
  frames_consumed_ = 0;
  if (sink_task_runner_) {
    pending_flushes_.fetch_sub(1);
  }
  audio_sink_ = CreateAudioSink(
      SbAudioSinkGetNearestSupportedSampleFrequency(params_.sample_rate()));
  CHECK(audio_sink_);
}

CobaltAudioRendererSink::AudioSinkUniquePtr
CobaltAudioRendererSink::CreateAudioSink(int sampling_frequency_hz) {
  return AudioSinkUniquePtr(
      CreateSbAudioSinkWithUmaLatency(
          starboard_audio_sink_api_, params_.channels(), sampling_frequency_hz,
          output_sample_type_, kSbMediaAudioFrameStorageTypeInterleaved,
          &output_frame_buffers_[0], frames_per_channel_,
          &CobaltAudioRendererSink::UpdateSourceStatusFunc,
          &CobaltAudioRendererSink::ConsumeFramesFunc, /*context=*/this),
      SbAudioSinkDeleter{starboard_audio_sink_api_});
}

bool CobaltAudioRendererSink::SetVolume(double volume) {
  LOG(INFO) << "SetVolume - NOT IMPL";
  NOTIMPLEMENTED();
  return false;
}

OutputDeviceInfo CobaltAudioRendererSink::GetOutputDeviceInfo() {
  return GetPreferredOutputParameters();
}

void CobaltAudioRendererSink::GetOutputDeviceInfoAsync(
    OutputDeviceInfoCB info_cb) {
  base::BindPostTaskToCurrentDefault(
      base::BindOnce(std::move(info_cb), GetOutputDeviceInfo()))
      .Run();
}

bool CobaltAudioRendererSink::IsOptimizedForHardwareParameters() {
  LOG(INFO) << "IsOptimizedForHardwareParameters - NOT IMPL";
  NOTIMPLEMENTED();
  return false;
}

bool CobaltAudioRendererSink::CurrentThreadIsRenderingThread() {
  LOG(INFO) << "CurrentThreadIsRenderingThread - NOT IMPL";
  NOTIMPLEMENTED();
  return true;
}

// static
void CobaltAudioRendererSink::UpdateSourceStatusFunc(int* frames_in_buffer,
                                                     int* offset_in_frames,
                                                     bool* is_playing,
                                                     bool* is_eos_reached,
                                                     void* context) {
  CobaltAudioRendererSink* sink =
      static_cast<CobaltAudioRendererSink*>(context);
  DCHECK(sink);
  DCHECK(frames_in_buffer);
  DCHECK(offset_in_frames);
  DCHECK(is_playing);
  DCHECK(is_eos_reached);
  sink->UpdateSourceStatus(frames_in_buffer, offset_in_frames, is_playing,
                           is_eos_reached);
}

// static
void CobaltAudioRendererSink::ConsumeFramesFunc(int frames_consumed,
                                                void* context) {
  CobaltAudioRendererSink* sink =
      static_cast<CobaltAudioRendererSink*>(context);
  DCHECK(sink);
  sink->ConsumeFrames(frames_consumed);
}

void CobaltAudioRendererSink::UpdateSourceStatus(int* frames_in_buffer,
                                                 int* offset_in_frames,
                                                 bool* is_playing,
                                                 bool* is_eos_reached) {
  // Assert that we never consume more than we've rendered.
  DCHECK_GE(frames_rendered_, frames_consumed_);
  DCHECK(input_audio_bus_);

  *is_playing = is_playing_.load();
  *is_eos_reached = is_eos_reached_.load();

  *frames_in_buffer = static_cast<int>(frames_rendered_ - frames_consumed_);

  base::AutoLock lock(callback_lock_);
  if (!callback_ || pending_flushes_.load() != 0) {
    *offset_in_frames = frames_consumed_ % frames_per_channel_;
    return;
  }

  while ((frames_per_channel_ - *frames_in_buffer) >=
         params_.frames_per_buffer()) {
    int frames_filled =
        callback_->Render(base::TimeDelta(), base::TimeTicks(),
                          /*glitch_info=*/{}, input_audio_bus_.get());

    if (frames_filled == 0) {
      break;
    }

    DCHECK_EQ(params_.frames_per_buffer(), frames_filled);
    FillOutputAudioBuffer(frames_filled);

    frames_rendered_ += frames_filled;
    *frames_in_buffer += frames_filled;
  }
  *offset_in_frames = frames_consumed_ % frames_per_channel_;
}

void CobaltAudioRendererSink::ConsumeFrames(int frames_consumed) {
  frames_consumed_ += frames_consumed;
}

void CobaltAudioRendererSink::FillOutputAudioBuffer(int num_frames) {
  uint64_t channel_offset = frames_rendered_ % frames_per_channel_;
  AudioBus* bus = input_audio_bus_.get();

  if (resampler_) {
    bus = resampled_audio_bus_.get();
    resampler_->Resample(num_frames, bus);
  }

  if (output_sample_type_ == kSbMediaAudioSampleTypeFloat32) {
    float* output_buffer = reinterpret_cast<float*>(output_frame_buffer_.get());
    output_buffer += channel_offset * params_.channels();
    bus->ToInterleaved<Float32SampleTypeTraitsNoClip>(base::span<float>(
        output_buffer, static_cast<size_t>(num_frames * params_.channels())));
  } else {
    int16_t* output_buffer =
        reinterpret_cast<int16_t*>(output_frame_buffer_.get());
    output_buffer += channel_offset * params_.channels();
    bus->ToInterleaved<SignedInt16SampleTypeTraits>(base::span<int16_t>(
        output_buffer, static_cast<size_t>(num_frames * params_.channels())));
  }
}

void CobaltAudioRendererSink::ResamplerReadCallback(int frame_delay,
                                                    AudioBus* output) {
  input_audio_bus_->CopyTo(output);
}

}  // namespace media
