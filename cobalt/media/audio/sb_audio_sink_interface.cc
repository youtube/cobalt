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

#include "cobalt/media/audio/sb_audio_sink_interface.h"

#include <atomic>

#include "base/check.h"
#include "base/no_destructor.h"

namespace media {

namespace {

std::atomic<SbAudioSinkInterface*> g_sb_audio_sink_interface_for_testing{
    nullptr};

// Forwards every call to Starboard. It has no state, so one instance is shared
// by all threads.
class DefaultSbAudioSinkInterface final : public SbAudioSinkInterface {
 public:
  SbAudioSink Create(
      int channels,
      int sampling_frequency_hz,
      SbMediaAudioSampleType audio_sample_type,
      SbMediaAudioFrameStorageType audio_frame_storage_type,
      SbAudioSinkFrameBuffers frame_buffers,
      int frames_per_channel,
      SbAudioSinkUpdateSourceStatusFunc update_source_status_func,
      SbAudioSinkConsumeFramesFunc consume_frames_func,
      void* context) override {
    return SbAudioSinkCreate(channels, sampling_frequency_hz, audio_sample_type,
                             audio_frame_storage_type, frame_buffers,
                             frames_per_channel, update_source_status_func,
                             consume_frames_func, context);
  }

  void Destroy(SbAudioSink audio_sink) override {
    SbAudioSinkDestroy(audio_sink);
  }

  int GetMinBufferSizeInFrames(int channels,
                               SbMediaAudioSampleType sample_type,
                               int sampling_frequency_hz) override {
    return SbAudioSinkGetMinBufferSizeInFrames(channels, sample_type,
                                               sampling_frequency_hz);
  }
};

}  // namespace

SbAudioSinkInterface* GetSbAudioSinkInterface() {
  SbAudioSinkInterface* interface_for_testing =
      g_sb_audio_sink_interface_for_testing.load(std::memory_order_acquire);
  if (interface_for_testing) {
    return interface_for_testing;
  }
  static base::NoDestructor<DefaultSbAudioSinkInterface> default_interface;
  return default_interface.get();
}

ScopedSbAudioSinkInterfaceForTesting::ScopedSbAudioSinkInterfaceForTesting(
    SbAudioSinkInterface* interface)
    : previous_interface_(g_sb_audio_sink_interface_for_testing.exchange(
          interface,
          std::memory_order_acq_rel)) {
  // A null |interface| would make the test call Starboard.
  CHECK(interface);
}

ScopedSbAudioSinkInterfaceForTesting::~ScopedSbAudioSinkInterfaceForTesting() {
  g_sb_audio_sink_interface_for_testing.store(previous_interface_,
                                              std::memory_order_release);
}

}  // namespace media
