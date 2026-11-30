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

#ifndef COBALT_MEDIA_AUDIO_SB_AUDIO_SINK_INTERFACE_H_
#define COBALT_MEDIA_AUDIO_SB_AUDIO_SINK_INTERFACE_H_

#include "media/base/media_export.h"
#include "starboard/audio_sink.h"
#include "starboard/media.h"

namespace media {

// The Starboard audio sink calls made by CobaltAudioRendererSink that need a
// running Starboard audio implementation. They are behind an interface so that
// unit tests, where there is none, can replace them.
//
// Lifetime and ownership: GetSbAudioSinkInterface() returns the instance to
// use. The default one, which forwards to Starboard, is created on first use
// and never destroyed. A test owns its own implementation and installs it with
// ScopedSbAudioSinkInterfaceForTesting.
//
// Threading model: The methods are called on whichever thread
// CobaltAudioRendererSink creates and destroys its Starboard audio sink on, so
// implementations must be callable from any thread.
class MEDIA_EXPORT SbAudioSinkInterface {
 public:
  virtual ~SbAudioSinkInterface() = default;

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

// Returns the interface set by ScopedSbAudioSinkInterfaceForTesting if there
// is one, and otherwise one that forwards every call to Starboard. Can be
// called on any thread.
MEDIA_EXPORT SbAudioSinkInterface* GetSbAudioSinkInterface();

// Makes GetSbAudioSinkInterface() return |interface| for as long as this
// object exists, and restores the previous interface afterwards.
//
// Lifetime and ownership: Typically a member of a test fixture. It does not
// own |interface|, which must outlive it. Every Starboard audio sink created
// through |interface| must be destroyed before this object is, as a sink must
// be destroyed by the interface that created it.
//
// Threading model: Create and destroy it on the test's main thread, while no
// other thread is calling GetSbAudioSinkInterface().
class MEDIA_EXPORT ScopedSbAudioSinkInterfaceForTesting {
 public:
  explicit ScopedSbAudioSinkInterfaceForTesting(
      SbAudioSinkInterface* interface);
  ~ScopedSbAudioSinkInterfaceForTesting();

  ScopedSbAudioSinkInterfaceForTesting(
      const ScopedSbAudioSinkInterfaceForTesting&) = delete;
  ScopedSbAudioSinkInterfaceForTesting& operator=(
      const ScopedSbAudioSinkInterfaceForTesting&) = delete;

 private:
  SbAudioSinkInterface* const previous_interface_;
};

}  // namespace media

#endif  // COBALT_MEDIA_AUDIO_SB_AUDIO_SINK_INTERFACE_H_
