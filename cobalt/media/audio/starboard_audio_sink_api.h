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

#ifndef COBALT_MEDIA_AUDIO_STARBOARD_AUDIO_SINK_API_H_
#define COBALT_MEDIA_AUDIO_STARBOARD_AUDIO_SINK_API_H_

#include "starboard/audio_sink.h"
#include "starboard/media.h"

namespace media {

// The Starboard audio sink calls made by CobaltAudioRendererSink that need a
// running Starboard audio implementation. They are behind an interface so that
// unit tests, where there is none, can replace them.
//
// Lifetime and ownership: CobaltAudioRendererSink is given an implementation
// when it is constructed and does not own it, so an implementation must outlive
// every sink it is given. That includes sinks whose last reference is released
// on the sink task runner. GetDefaultStarboardAudioSinkApi() returns one that
// forwards to Starboard and is never destroyed; a test can pass its own.
//
// Threading model: The methods are called on whichever thread
// CobaltAudioRendererSink creates and destroys its Starboard audio sink on, so
// implementations must be callable from any thread.
class StarboardAudioSinkApi {
 public:
  virtual ~StarboardAudioSinkApi() = default;

  // See SbAudioSinkCreate().
  virtual SbAudioSink Create(
      int channels,
      int sampling_frequency_hz,
      SbMediaAudioSampleType audio_sample_type,
      SbMediaAudioFrameStorageType audio_frame_storage_type,
      SbAudioSinkFrameBuffers frame_buffers,
      int frames_per_channel,
      SbAudioSinkUpdateSourceStatusFunc update_source_status_func,
      SbAudioSinkConsumeFramesFunc consume_frames_func,
      void* context) = 0;

  // See SbAudioSinkDestroy().
  virtual void Destroy(SbAudioSink audio_sink) = 0;

  // See SbAudioSinkGetMinBufferSizeInFrames().
  virtual int GetMinBufferSizeInFrames(int channels,
                                       SbMediaAudioSampleType sample_type,
                                       int sampling_frequency_hz) = 0;
};

// Returns the implementation that forwards every call to Starboard. It has no
// state, so a single instance is shared by every caller; it is created on first
// use and never destroyed. Can be called on any thread.
StarboardAudioSinkApi* GetDefaultStarboardAudioSinkApi();

}  // namespace media

#endif  // COBALT_MEDIA_AUDIO_STARBOARD_AUDIO_SINK_API_H_
