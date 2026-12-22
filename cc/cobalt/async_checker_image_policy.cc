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

#include "cc/cobalt/async_checker_image_policy.h"

#include <algorithm>
#include <utility>

#include "base/check_op.h"
#include "base/trace_event/trace_event.h"
#include "cc/tiles/image_controller.h"

namespace cc::cobalt {

AsyncCheckerImagePolicy::AsyncCheckerImagePolicy(
    size_t max_concurrent_image_decodes)
    : max_concurrent_image_decodes_(
          std::max<size_t>(1u, max_concurrent_image_decodes)) {}

AsyncCheckerImagePolicy::~AsyncCheckerImagePolicy() = default;

void AsyncCheckerImagePolicy::RecordPendingInvalidationStart(
    base::TimeTicks now) {
  if (oldest_pending_invalidation_time_.is_null()) {
    oldest_pending_invalidation_time_ = now;
  }
}

void AsyncCheckerImagePolicy::ResetPendingInvalidationStart() {
  oldest_pending_invalidation_time_ = base::TimeTicks();
}

bool AsyncCheckerImagePolicy::CanScheduleMoreDecodes() const {
  return outstanding_image_decodes_.size() < max_concurrent_image_decodes_;
}

bool AsyncCheckerImagePolicy::IsDecodeInFlight(PaintImage::Id image_id) const {
  return outstanding_image_decodes_.contains(image_id);
}

void AsyncCheckerImagePolicy::MarkDecodeStarted(PaintImage::Id image_id,
                                                PaintImage image) {
  outstanding_image_decodes_.emplace(image_id, std::move(image));
}

void AsyncCheckerImagePolicy::MarkDecodeFinished(PaintImage::Id image_id) {
  const size_t erased = outstanding_image_decodes_.erase(image_id);
  DCHECK_EQ(erased, 1u);
}

void AsyncCheckerImagePolicy::SetRecheckerableOnEviction(
    PaintImage::Id image_id,
    bool can_rechecker) {
  verified_resident_images_.erase(image_id);
  if (can_rechecker) {
    recheckerable_images_.insert(image_id);
  } else {
    recheckerable_images_.erase(image_id);
  }
}

bool AsyncCheckerImagePolicy::ShouldRecheckerOnEviction(
    PaintImage::Id image_id,
    bool force_disabled,
    bool is_currently_locked,
    const ImageController* image_controller,
    const DrawImage& draw_image) {
  if (force_disabled || is_currently_locked ||
      !recheckerable_images_.contains(image_id)) {
    return false;
  }

  const uint64_t generation = image_controller->GetCacheEvictionGeneration();
  if (generation != 0) {
    if (generation != verified_resident_generation_) {
      verified_resident_images_.clear();
      verified_resident_generation_ = generation;
    } else if (verified_resident_images_.contains(image_id)) {
      return false;
    }
  }

  // Check cap and cooldown before querying the decode cache so suppressed
  // images do not acquire its lock on every schedule pass.
  const base::TimeTicks now = NowTicks();
  auto history_it = rechecker_history_.find(image_id);
  if (history_it != rechecker_history_.end()) {
    if (history_it->second.count >= kMaxRecheckersPerImage ||
        (now - history_it->second.last_rechecker_time) < kRecheckerCooldown) {
      return false;
    }
  }

  if (image_controller->HasCachedImageForDraw(draw_image)) {
    if (generation != 0) {
      // Keyed only on PaintImage::Id, so a scale/filter/frame change on an
      // already-SYNC image stays synchronous until the next eviction bump.
      verified_resident_images_.insert(image_id);
    }
    return false;
  }

  RecheckerRecord& record = rechecker_history_[image_id];
  ++record.count;
  record.last_rechecker_time = now;
  ++total_rechecker_count_;
  TRACE_COUNTER1("cc", "CheckerImageTracker::RecheckerCount",
                 total_rechecker_count_);
  TRACE_EVENT_INSTANT1("cc", "CheckerImageTracker::RecheckerEvictedImage",
                       TRACE_EVENT_SCOPE_THREAD, "image_id", image_id);
  return true;
}

void AsyncCheckerImagePolicy::InvalidateVerifiedResidentCache() {
  verified_resident_images_.clear();
  verified_resident_generation_ = 0;
}

void AsyncCheckerImagePolicy::ClearDecodePolicyTracking() {
  recheckerable_images_.clear();
  rechecker_history_.clear();
  InvalidateVerifiedResidentCache();
}

}  // namespace cc::cobalt
