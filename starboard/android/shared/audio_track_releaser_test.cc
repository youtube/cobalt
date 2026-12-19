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

#include <pthread.h>
#include <unistd.h>

#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>

#include "starboard/android/shared/fake_audio_track.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace starboard {
namespace {

// Shared between the test and the AudioTracks it creates, and outlives them.
struct ReleaseLog {
  // Blocks the destructor of the AudioTracks until Unblock() is called.
  void Block() {
    std::lock_guard lock(mutex);
    blocked = true;
  }
  void Unblock() {
    {
      std::lock_guard lock(mutex);
      blocked = false;
    }
    condition_variable.notify_all();
  }
  bool WaitForStartedCount(int count) {
    std::unique_lock lock(mutex);
    return condition_variable.wait_for(lock, std::chrono::seconds(5),
                                       [&] { return started_count >= count; });
  }
  bool WaitForReleasedCount(int count) {
    std::unique_lock lock(mutex);
    return condition_variable.wait_for(lock, std::chrono::seconds(5),
                                       [&] { return released_count >= count; });
  }

  std::mutex mutex;
  std::condition_variable condition_variable;
  bool blocked = false;
  int started_count = 0;
  int released_count = 0;
  int released_on_test_thread_count = 0;
  pthread_t test_thread = pthread_self();
};

class TrackedAudioTrack : public FakeAudioTrack {
 public:
  explicit TrackedAudioTrack(ReleaseLog* log)
      : FakeAudioTrack(2, 48000, kSbMediaAudioSampleTypeFloat32), log_(log) {}

  ~TrackedAudioTrack() override {
    std::unique_lock lock(log_->mutex);
    ++log_->started_count;
    log_->condition_variable.notify_all();
    if (!pthread_equal(pthread_self(), log_->test_thread)) {
      // Only block on the background thread, so that a release that falls
      // back to the calling thread doesn't deadlock the test.
      log_->condition_variable.wait(lock, [&] { return !log_->blocked; });
    } else {
      ++log_->released_on_test_thread_count;
    }
    ++log_->released_count;
    log_->condition_variable.notify_all();
  }

 private:
  ReleaseLog* const log_;
};

TEST(AudioTrackReleaserTest, DestroyWithoutRelease) {
  AudioTrackReleaser releaser;
}

TEST(AudioTrackReleaserTest, ReleasesOnBackgroundThread) {
  ReleaseLog log;
  AudioTrackReleaser releaser;

  log.Block();
  EXPECT_TRUE(releaser.Release(std::make_unique<TrackedAudioTrack>(&log)));
  // Release() returned while the AudioTrack is still being destroyed.
  ASSERT_TRUE(log.WaitForStartedCount(1));
  {
    std::lock_guard lock(log.mutex);
    EXPECT_EQ(log.released_count, 0);
  }

  log.Unblock();
  ASSERT_TRUE(log.WaitForReleasedCount(1));
  EXPECT_EQ(log.released_on_test_thread_count, 0);
}

TEST(AudioTrackReleaserTest, ReleasesOnCallingThreadWhileBusy) {
  ReleaseLog log;
  AudioTrackReleaser releaser;

  log.Block();
  EXPECT_TRUE(releaser.Release(std::make_unique<TrackedAudioTrack>(&log)));
  ASSERT_TRUE(log.WaitForStartedCount(1));

  // The background thread is busy: the next two AudioTracks are destroyed
  // right away on this thread instead of being queued.
  EXPECT_FALSE(releaser.Release(std::make_unique<TrackedAudioTrack>(&log)));
  EXPECT_FALSE(releaser.Release(std::make_unique<TrackedAudioTrack>(&log)));
  {
    std::lock_guard lock(log.mutex);
    EXPECT_EQ(log.released_on_test_thread_count, 2);
    EXPECT_EQ(log.released_count, 2);
  }

  log.Unblock();
  ASSERT_TRUE(log.WaitForReleasedCount(3));

  // Once the background thread is idle again, it takes the next one. It
  // becomes idle shortly after the release above is counted.
  bool released_async = false;
  for (int i = 0; i < 1000 && !released_async; ++i) {
    released_async =
        releaser.Release(std::make_unique<TrackedAudioTrack>(&log));
    if (!released_async) {
      usleep(1'000);
    }
  }
  EXPECT_TRUE(released_async);
}

TEST(AudioTrackReleaserTest, DestructorWaitsForReleaseInFlight) {
  ReleaseLog log;
  {
    AudioTrackReleaser releaser;
    EXPECT_TRUE(releaser.Release(std::make_unique<TrackedAudioTrack>(&log)));
  }
  std::lock_guard lock(log.mutex);
  EXPECT_EQ(log.released_count, 1);
  EXPECT_EQ(log.released_on_test_thread_count, 0);
}

}  // namespace
}  // namespace starboard
