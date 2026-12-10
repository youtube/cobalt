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

#include "cobalt/media/audio/fake_starboard_audio_sink_api.h"

#include "base/check_op.h"

namespace media {

namespace {

// What a handle returned by FakeStarboardAudioSinkApi::Create() points to. It
// only makes every live handle distinct; it is never read.
struct FakeSbAudioSink {};

}  // namespace

FakeStarboardAudioSinkApi::FakeStarboardAudioSinkApi() = default;

FakeStarboardAudioSinkApi::~FakeStarboardAudioSinkApi() {
  base::AutoLock lock(lock_);
  CHECK(live_sinks_.empty());
}

SbAudioSink FakeStarboardAudioSinkApi::Create(
    int channels,
    int sampling_frequency_hz,
    SbMediaAudioSampleType audio_sample_type,
    SbMediaAudioFrameStorageType audio_frame_storage_type,
    SbAudioSinkFrameBuffers frame_buffers,
    int frames_per_channel,
    SbAudioSinkUpdateSourceStatusFunc update_source_status_func,
    SbAudioSinkConsumeFramesFunc consume_frames_func,
    void* context) {
  SbAudioSink audio_sink = reinterpret_cast<SbAudioSink>(new FakeSbAudioSink());
  base::AutoLock lock(lock_);
  ++create_count_;
  live_sinks_.insert(audio_sink);
  return audio_sink;
}

void FakeStarboardAudioSinkApi::Destroy(SbAudioSink audio_sink) {
  {
    base::AutoLock lock(lock_);
    // Fails for a sink this object did not create, or already destroyed.
    CHECK_EQ(live_sinks_.erase(audio_sink), 1u);
    ++destroy_count_;
  }
  delete reinterpret_cast<FakeSbAudioSink*>(audio_sink);
}

int FakeStarboardAudioSinkApi::GetMinBufferSizeInFrames(
    int channels,
    SbMediaAudioSampleType sample_type,
    int sampling_frequency_hz) {
  base::AutoLock lock(lock_);
  ++get_min_buffer_size_in_frames_count_;
  return kMinBufferSizeInFrames;
}

int FakeStarboardAudioSinkApi::create_count() const {
  base::AutoLock lock(lock_);
  return create_count_;
}

int FakeStarboardAudioSinkApi::destroy_count() const {
  base::AutoLock lock(lock_);
  return destroy_count_;
}

int FakeStarboardAudioSinkApi::get_min_buffer_size_in_frames_count() const {
  base::AutoLock lock(lock_);
  return get_min_buffer_size_in_frames_count_;
}

int FakeStarboardAudioSinkApi::live_sink_count() const {
  base::AutoLock lock(lock_);
  return static_cast<int>(live_sinks_.size());
}

}  // namespace media
