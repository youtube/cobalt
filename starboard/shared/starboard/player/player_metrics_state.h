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

#ifndef STARBOARD_SHARED_STARBOARD_PLAYER_PLAYER_METRICS_STATE_H_
#define STARBOARD_SHARED_STARBOARD_PLAYER_PLAYER_METRICS_STATE_H_

#include <atomic>
#include <cstdint>

namespace starboard {

// Lock-free per-SbPlayer video frame counter state shared between
// SbPlayerPrivateImpl (owner and reader) and platform video decoders (writers).
//
// Lifetime: Owned inline by SbPlayerPrivateImpl and declared strictly before
// |worker_| so all worker/decoder threads and callbacks stop before this object
// is destroyed.
//
// Threading: All methods are lock-free and safe to call concurrently from
// decoder threads, frame-rendered callback threads, and media-service pollers.
class PlayerMetricsState {
 public:
  static_assert(
      std::atomic<uint64_t>::is_always_lock_free,
      "64-bit atomics must be lock-free on armeabi-v7a and arm64-v8a");

  void AddDecodedVideoFrames(uint64_t delta) {
    decoded_video_frames_.fetch_add(delta, std::memory_order_relaxed);
  }

  void AddPresentedVideoFrames(uint64_t delta) {
    presented_video_frames_.fetch_add(delta, std::memory_order_relaxed);
  }

  // Release-store pairs with acquire-load in Read() so capability bits publish
  // after decoder setup. Latched monotonically once true so codec recreation
  // on Seek() never flickers number -> null.
  void SetHasDecodedVideoFrames(bool enabled) {
    if (enabled) {
      has_decoded_video_frames_.store(true, std::memory_order_release);
    }
  }

  void SetHasPresentedVideoFrames(bool enabled) {
    if (enabled) {
      has_presented_video_frames_.store(true, std::memory_order_release);
    }
  }

  // Upper bound matching kStarboardExtensionPresentedFramesAccuracyLowerBound
  // (static_asserted in player_metrics.cc to keep this header standalone).
  static constexpr uint8_t kMaxPresentedFramesAccuracy = 2;

  // Latched toward the least-trusted valid value seen for this player
  // (Unknown=0 < Exact=1 < LowerBound=2), so a codec re-created on Seek()
  // or a software fallback can never upgrade a lower-bound player to exact.
  // Rejects values > kMaxPresentedFramesAccuracy so corrupt inputs cannot
  // poison the CAS latch. Callers must invoke this strictly before
  // SetHasPresentedVideoFrames(true).
  void SetPresentedFramesAccuracy(uint8_t accuracy) {
    if (accuracy > kMaxPresentedFramesAccuracy) {
      return;
    }
    uint8_t current =
        presented_frames_accuracy_.load(std::memory_order_relaxed);
    while (accuracy > current &&
           !presented_frames_accuracy_.compare_exchange_weak(
               current, accuracy, std::memory_order_release,
               std::memory_order_relaxed)) {
    }
  }

  // A point-in-time copy of the counters. Each counter (and the accuracy) is
  // only meaningful when its has_* flag is true; it is 0 otherwise.
  struct Snapshot {
    uint64_t decoded_video_frames = 0;
    uint64_t presented_video_frames = 0;
    bool has_decoded_video_frames = false;
    bool has_presented_video_frames = false;
    uint8_t presented_video_frames_accuracy = 0;
  };

  Snapshot Read() const {
    Snapshot snapshot;
    snapshot.has_decoded_video_frames =
        has_decoded_video_frames_.load(std::memory_order_acquire);
    snapshot.has_presented_video_frames =
        has_presented_video_frames_.load(std::memory_order_acquire);
    if (snapshot.has_decoded_video_frames) {
      snapshot.decoded_video_frames =
          decoded_video_frames_.load(std::memory_order_relaxed);
    }
    if (snapshot.has_presented_video_frames) {
      snapshot.presented_video_frames =
          presented_video_frames_.load(std::memory_order_relaxed);
      snapshot.presented_video_frames_accuracy =
          presented_frames_accuracy_.load(std::memory_order_acquire);
    }
    return snapshot;
  }

 private:
  std::atomic<uint64_t> decoded_video_frames_{0};
  std::atomic<uint64_t> presented_video_frames_{0};
  std::atomic<bool> has_decoded_video_frames_{false};
  std::atomic<bool> has_presented_video_frames_{false};
  std::atomic<uint8_t> presented_frames_accuracy_{0};
};

}  // namespace starboard

#endif  // STARBOARD_SHARED_STARBOARD_PLAYER_PLAYER_METRICS_STATE_H_
