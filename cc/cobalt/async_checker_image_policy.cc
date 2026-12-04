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
    const DrawImage& draw_image) const {
  return !force_disabled && !is_currently_locked &&
         recheckerable_images_.contains(image_id) &&
         !image_controller->HasCachedImageForDraw(draw_image);
}

void AsyncCheckerImagePolicy::ClearDecodePolicyTracking() {
  recheckerable_images_.clear();
}

}  // namespace cc::cobalt
