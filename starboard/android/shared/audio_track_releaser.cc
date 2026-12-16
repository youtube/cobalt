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

#include "starboard/android/shared/audio_track_releaser.h"

#include <utility>

#include "base/memory/raw_ptr.h"
#include "starboard/common/check_op.h"
#include "starboard/common/log.h"

namespace starboard {

class AudioTrackReleaser::ReleaseThread : public Thread {
 public:
  explicit ReleaseThread(AudioTrackReleaser* releaser)
      : Thread("audio_trk_rel"), releaser_(releaser) {}

  void Run() override { releaser_->ThreadFunc(); }

 private:
  const raw_ptr<AudioTrackReleaser> releaser_;
};

AudioTrackReleaser::AudioTrackReleaser() = default;

AudioTrackReleaser::~AudioTrackReleaser() {
  {
    std::lock_guard lock(mutex_);
    quit_ = true;
  }
  condition_variable_.notify_one();
  if (thread_) {
    // The thread destroys |pending_audio_track_| (if any) before it exits.
    thread_->Join();
  }
  SB_DCHECK(!pending_audio_track_);
}

bool AudioTrackReleaser::Release(std::unique_ptr<AudioTrack> audio_track) {
  SB_DCHECK(audio_track);
  {
    std::lock_guard lock(mutex_);
    SB_DCHECK(!quit_);
    if (!pending_audio_track_ && !is_releasing_) {
      if (!thread_) {
        thread_ = std::make_unique<ReleaseThread>(this);
        thread_->Start();
      }
      pending_audio_track_ = std::move(audio_track);
      condition_variable_.notify_one();
      return true;
    }
  }
  // The background thread is busy, don't queue up another AudioTrack.
  audio_track.reset();
  return false;
}

void AudioTrackReleaser::ThreadFunc() {
  std::unique_lock lock(mutex_);
  while (true) {
    condition_variable_.wait(
        lock, [this] { return quit_ || pending_audio_track_ != nullptr; });
    if (!pending_audio_track_) {
      SB_DCHECK(quit_);
      return;
    }
    std::unique_ptr<AudioTrack> audio_track = std::move(pending_audio_track_);
    is_releasing_ = true;
    lock.unlock();
    audio_track.reset();
    lock.lock();
    is_releasing_ = false;
  }
}

}  // namespace starboard
