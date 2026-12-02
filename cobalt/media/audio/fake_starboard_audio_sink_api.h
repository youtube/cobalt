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

#ifndef COBALT_MEDIA_AUDIO_FAKE_STARBOARD_AUDIO_SINK_API_H_
#define COBALT_MEDIA_AUDIO_FAKE_STARBOARD_AUDIO_SINK_API_H_

#include <set>

#include "base/synchronization/lock.h"
#include "base/thread_annotations.h"
#include "cobalt/media/audio/starboard_audio_sink_api.h"

namespace media {

// StarboardAudioSinkApi for unit tests. It hands out sink handles that are not
// backed by a Starboard audio sink, never invokes the callbacks passed to
// Create(), and counts the calls made to it.
//
// Lifetime and ownership: Typically a member of a test fixture, passed to the
// CobaltAudioRendererSink under test, which it must outlive. Every sink it
// creates must be passed to Destroy() before it is destroyed.
//
// Threading model: Can be called on any thread; its state is guarded by
// |lock_|.
class FakeStarboardAudioSinkApi final : public StarboardAudioSinkApi {
 public:
  // The value GetMinBufferSizeInFrames() returns.
  static constexpr int kMinBufferSizeInFrames = 2048;

  FakeStarboardAudioSinkApi();
  ~FakeStarboardAudioSinkApi() override;

  FakeStarboardAudioSinkApi(const FakeStarboardAudioSinkApi&) = delete;
  FakeStarboardAudioSinkApi& operator=(const FakeStarboardAudioSinkApi&) =
      delete;

  // StarboardAudioSinkApi implementation.
  SbAudioSink Create(
      int channels,
      int sampling_frequency_hz,
      SbMediaAudioSampleType audio_sample_type,
      SbMediaAudioFrameStorageType audio_frame_storage_type,
      SbAudioSinkFrameBuffers frame_buffers,
      int frames_per_channel,
      SbAudioSinkUpdateSourceStatusFunc update_source_status_func,
      SbAudioSinkConsumeFramesFunc consume_frames_func,
      void* context) override;
  void Destroy(SbAudioSink audio_sink) override;
  int GetMinBufferSizeInFrames(int channels,
                               SbMediaAudioSampleType sample_type,
                               int sampling_frequency_hz) override;

  int create_count() const;
  int destroy_count() const;
  int get_min_buffer_size_in_frames_count() const;
  // The number of sinks created and not destroyed yet.
  int live_sink_count() const;

 private:
  mutable base::Lock lock_;
  int create_count_ GUARDED_BY(lock_) = 0;
  int destroy_count_ GUARDED_BY(lock_) = 0;
  int get_min_buffer_size_in_frames_count_ GUARDED_BY(lock_) = 0;
  std::set<SbAudioSink> live_sinks_ GUARDED_BY(lock_);
};

}  // namespace media

#endif  // COBALT_MEDIA_AUDIO_FAKE_STARBOARD_AUDIO_SINK_API_H_
