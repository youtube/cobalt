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

#ifndef STARBOARD_ANDROID_SHARED_AUDIO_TRACK_RELEASER_H_
#define STARBOARD_ANDROID_SHARED_AUDIO_TRACK_RELEASER_H_

#include <condition_variable>
#include <memory>
#include <mutex>

#include "starboard/android/shared/audio_track.h"
#include "starboard/common/thread.h"

namespace starboard {

// Destroys AudioTrack objects (i.e. releases the platform audio tracks) on a
// background thread, so that the caller doesn't have to wait for the release.
// See |kMediaAsyncAudioTrackRelease|.
//
// At most one AudioTrack is owned by the releaser at any time: when a release
// is still in flight, the next AudioTrack is destroyed on the calling thread
// as if there was no releaser. So tearing down and creating players quickly
// cannot pile up AudioTracks waiting for their release.
//
// Lifetime and Ownership:
// Owned by AudioTrackAudioSinkType. The destructor waits for the release in
// flight and joins the background thread, which is only created by the first
// call of Release().
//
// Threading Model:
// Release() can be called on any thread. The AudioTrack passed in must not be
// in use by any other thread.
class AudioTrackReleaser {
 public:
  AudioTrackReleaser();
  ~AudioTrackReleaser();

  AudioTrackReleaser(const AudioTrackReleaser&) = delete;
  AudioTrackReleaser& operator=(const AudioTrackReleaser&) = delete;

  // Destroys |audio_track|. Returns true if it's handed over to the background
  // thread, or false if it has been destroyed on the calling thread because
  // the background thread is still busy.
  bool Release(std::unique_ptr<AudioTrack> audio_track);

 private:
  class ReleaseThread;

  void ThreadFunc();

  std::mutex mutex_;
  std::condition_variable condition_variable_;
  // The members below are guarded by |mutex_|.
  // The AudioTrack waiting to be picked up by the background thread.
  std::unique_ptr<AudioTrack> pending_audio_track_;
  // True while the background thread is destroying an AudioTrack.
  bool is_releasing_ = false;
  bool quit_ = false;
  // Created by the first call of Release().
  std::unique_ptr<Thread> thread_;
};

}  // namespace starboard

#endif  // STARBOARD_ANDROID_SHARED_AUDIO_TRACK_RELEASER_H_
