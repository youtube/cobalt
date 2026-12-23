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

#ifndef CC_COBALT_ASYNC_CHECKER_IMAGE_POLICY_H_
#define CC_COBALT_ASYNC_CHECKER_IMAGE_POLICY_H_

#include <stddef.h>
#include <stdint.h>

#include "base/containers/flat_map.h"
#include "base/containers/flat_set.h"
#include "base/memory/raw_ptr.h"
#include "base/time/default_tick_clock.h"
#include "base/time/tick_clock.h"
#include "base/time/time.h"
#include "cc/cc_export.h"
#include "cc/paint/draw_image.h"
#include "cc/paint/paint_image.h"

namespace cc {

class ImageController;

namespace cobalt {

// Encapsulates Cobalt's opt-in asynchronous checkering policy for eligible lazy
// images lacking a kAsync decoding hint: concurrent outstanding decode
// tracking, bounded eviction-triggered re-checkering (with eviction-generation
// caching to avoid redundant decode-cache lock acquisition), and
// pending-invalidation age tracking for animation-settle deferral.
//
// Ownership and threading model: Owned by CheckerImageTracker (allocated only
// when checker_images_without_async_hint is enabled). Not thread-safe; all
// methods must be called on CheckerImageTracker's compositor thread.
class CC_EXPORT AsyncCheckerImagePolicy {
 public:
  // Bounds repeated eviction/incompatibility re-checkering per image so tight
  // GPU budgets or incompatible multi-tile DrawImage parameters cannot loop
  // indefinitely.
  static constexpr size_t kMaxRecheckersPerImage = 4;
  static constexpr base::TimeDelta kRecheckerCooldown = base::Seconds(1);
  // Caps how long active animations can pause new async image decode dispatch
  // so sustained animations never starve checkering indefinitely.
  static constexpr base::TimeDelta kMaxAsyncDecodePauseDuration =
      base::Milliseconds(750);
  // Caps decoded images awaiting invalidation so bursts pause further dispatch
  // until the queue drains, bounding ScopedDecodeHolder retention.
  static constexpr size_t kMaxPendingCheckerInvalidations = 8u;
  explicit AsyncCheckerImagePolicy(size_t max_concurrent_image_decodes);
  AsyncCheckerImagePolicy(const AsyncCheckerImagePolicy&) = delete;
  AsyncCheckerImagePolicy& operator=(const AsyncCheckerImagePolicy&) = delete;
  ~AsyncCheckerImagePolicy();

  size_t max_concurrent_image_decodes() const {
    return max_concurrent_image_decodes_;
  }
  base::TimeTicks oldest_pending_invalidation_time() const {
    return oldest_pending_invalidation_time_;
  }

  void RecordPendingInvalidationStart(base::TimeTicks now);
  void ResetPendingInvalidationStart();
  base::TimeTicks NowTicks() const { return tick_clock_->NowTicks(); }
  void SetTickClockForTesting(const base::TickClock* tick_clock) {
    tick_clock_ =
        tick_clock ? tick_clock : base::DefaultTickClock::GetInstance();
  }

  bool CanScheduleMoreDecodes(size_t pending_invalidation_count) const;
  void SetAsyncDecodesPaused(bool paused);
  bool IsAsyncDecodePauseActive() const;
  base::TimeDelta RemainingAsyncDecodePause() const;
  bool IsDecodeInFlight(PaintImage::Id image_id) const;
  void MarkDecodeStarted(PaintImage::Id image_id, PaintImage image);
  void MarkDecodeFinished(PaintImage::Id image_id);

  void SetRecheckerableOnEviction(PaintImage::Id image_id, bool can_rechecker);
  bool ShouldRecheckerOnEviction(PaintImage::Id image_id,
                                 bool force_disabled,
                                 bool is_currently_locked,
                                 const ImageController* image_controller,
                                 const DrawImage& draw_image);

  // Drops cached positive residency verdicts (e.g. on memory-pressure reset
  // when decode policy tracking is retained).
  void InvalidateVerifiedResidentCache();

  // Clears re-checkering policy state on navigation/reset while intentionally
  // preserving |outstanding_image_decodes_| so in-flight ImageController
  // callbacks still complete cleanly.
  void ClearDecodePolicyTracking();

 private:
  struct RecheckerRecord {
    size_t count = 0;
    base::TimeTicks last_rechecker_time;
  };

  const size_t max_concurrent_image_decodes_;
  raw_ptr<const base::TickClock> tick_clock_ =
      base::DefaultTickClock::GetInstance();
  base::TimeTicks oldest_pending_invalidation_time_;
  bool async_decodes_paused_ = false;
  base::TimeTicks async_decode_pause_start_;
  base::flat_map<PaintImage::Id, PaintImage> outstanding_image_decodes_;
  base::flat_set<PaintImage::Id> recheckerable_images_;
  base::flat_map<PaintImage::Id, RecheckerRecord> rechecker_history_;
  uint64_t verified_resident_generation_ = 0;
  base::flat_set<PaintImage::Id> verified_resident_images_;
  int total_rechecker_count_ = 0;
};

}  // namespace cobalt
}  // namespace cc

#endif  // CC_COBALT_ASYNC_CHECKER_IMAGE_POLICY_H_
