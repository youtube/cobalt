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

#ifndef CC_COBALT_DIRECT_TILING_CONTROLLER_H_
#define CC_COBALT_DIRECT_TILING_CONTROLLER_H_

#include <stddef.h>

#include <optional>

#include "base/cancelable_callback.h"
#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/stack_allocated.h"
#include "base/memory/weak_ptr.h"
#include "base/time/default_tick_clock.h"
#include "base/time/tick_clock.h"
#include "base/time/time.h"
#include "cc/cc_export.h"
#include "cc/paint/image_id.h"

namespace base {
class SingleThreadTaskRunner;
}  // namespace base

namespace cc {

class LayerTreeHostImpl;
class LayerTreeImpl;

namespace cobalt {

// Owns Cobalt's configurable direct-tiling burst holdoff timer
// (LayerTreeSettings::direct_picture_quad_cache_holdoff, suppressed once
// stationary while an unoccluded video layer is visible), direct-settled
// checker-image invalidation fast path (bounded by a holdoff-aware max deferral
// cap), commit-pending deferral of compositor-only redraws and holdoff expiry,
// and worker-raster GPU SyncToken completion bridge on behalf of
// LayerTreeHostImpl. Allocated only when
// LayerTreeSettings::use_direct_picture_quads_when_static is true.
class CC_EXPORT DirectTilingController {
 public:
  // Caches per-tree video and animation scan results for the lifetime of a
  // nested update pass (e.g. PrepareTiles or UpdateTiles) so per-layer queries
  // run in O(L) instead of O(L^2 * depth).
  class CC_EXPORT ScopedTreeScanCache {
    STACK_ALLOCATED();

   public:
    explicit ScopedTreeScanCache(DirectTilingController* controller);
    ScopedTreeScanCache(const ScopedTreeScanCache&) = delete;
    ScopedTreeScanCache& operator=(const ScopedTreeScanCache&) = delete;
    ~ScopedTreeScanCache();

   private:
    DirectTilingController* const controller_;
  };

  explicit DirectTilingController(LayerTreeHostImpl* host_impl);
  DirectTilingController(const DirectTilingController&) = delete;
  DirectTilingController& operator=(const DirectTilingController&) = delete;
  ~DirectTilingController();

  bool HasActiveVisibleVideoLayer(const LayerTreeImpl* tree) const;
  bool HasAnyActiveTreeAnimationForDirectMode(const LayerTreeImpl* tree) const;
  bool ShouldHoldDirectPictureTilesInTexture(const LayerTreeImpl* tree) const;

  void RefreshHoldoff(bool schedule_prepare_tiles);
  void ExtendActiveHoldoff();
  void CancelHoldoff(bool mark_tiles_dirty,
                     bool cancel_checker_deferral = false);
  void NotifyInputActivity();
  void OnHoldoffTimerFired();
  void InvalidateTreeScanCache() const;

  // Runs at the start and end of LayerTreeHostImpl::PrepareTiles().
  PaintImageIdFlatSet OnPrepareTilesStart();
  void OnPrepareTilesFinished(const PaintImageIdFlatSet& settled_images,
                              bool did_prepare_tiles);

  bool HasActiveAnimationForDirectCheckerInvalidation() const;
  bool ShouldDeferCheckerInvalidationsOnSyncTree(
      const LayerTreeImpl* sync_tree) const;
  bool AffectedActivePictureLayersUseDirectQuads() const;
  void MaybeFlushCheckerImageInvalidation();

  void NotifyWhenWorkerRasterCommandsComplete(base::OnceClosure callback);
  void DidUpdateDirectPictureImages(const PaintImageIdFlatSet& updated_images);
  bool DeferDirectPictureRedrawIfNeeded();
  void OnActivateSyncTree(bool had_pending_commit);
  void OnBeginMainFrameAborted();
  void OnWillBeginImplFrame();

  void SetHoldoffTickClockForTesting(const base::TickClock* tick_clock);
  bool is_holdoff_active_for_testing() const {
    return !holdoff_until_.is_null();
  }
  bool is_holdoff_timer_armed_for_testing() const { return timer_armed_; }
  bool is_holdoff_expiry_deferred_for_testing() const {
    return deferred_holdoff_expiry_;
  }
  bool is_checker_invalidation_timer_armed_for_testing() const {
    return checker_invalidation_timer_armed_;
  }
  bool has_deferred_direct_picture_redraw_for_testing() const {
    return deferred_direct_picture_redraw_;
  }
  bool is_post_abort_flush_armed_for_testing() const {
    return post_abort_flush_armed_;
  }
  bool is_async_decode_pause_timer_armed_for_testing() const {
    return async_decode_pause_timer_armed_;
  }
  bool has_pending_checker_drain_next_frame_for_testing() const {
    return pending_checker_drain_next_frame_;
  }
  size_t tree_scan_count_for_testing() const { return tree_scan_count_; }

 private:
  base::TimeDelta GetCheckerInvalidationMaxDeferral() const;
  bool IsMainFrameOrPendingTreeInFlight() const;
  base::SingleThreadTaskRunner* GetTaskRunner() const;
  void ScheduleHoldoffTimer(base::TimeDelta delay);
  void ScheduleCheckerInvalidationDeferralTimerIfNeeded();
  void CancelCheckerInvalidationDeferralTimer();
  void OnCheckerInvalidationDeferralTimerFired();
  void UpdateAsyncDecodePauseState();
  void ScheduleAsyncDecodePauseTimer(base::TimeDelta delay);
  void CancelAsyncDecodePauseTimer();
  void OnAsyncDecodePauseTimerFired();
  void ApplyDirectPictureImageUpdates(const PaintImageIdFlatSet& updated_images,
                                      bool allow_redraw);
  void OnPostAbortFlush();

  raw_ptr<LayerTreeHostImpl> host_impl_;
  raw_ptr<const base::TickClock> tick_clock_ =
      base::DefaultTickClock::GetInstance();
  base::TimeTicks holdoff_until_;
  base::TimeTicks max_holdoff_until_;
  base::TimeTicks last_input_activity_;
  bool timer_armed_ = false;
  bool deferred_holdoff_expiry_ = false;
  base::CancelableOnceClosure holdoff_closure_;
  bool checker_invalidation_timer_armed_ = false;
  base::CancelableOnceClosure checker_invalidation_deferral_closure_;
  bool async_decode_pause_timer_armed_ = false;
  base::CancelableOnceClosure async_decode_pause_closure_;
  bool pending_checker_drain_next_frame_ = false;
  bool deferred_direct_picture_redraw_ = false;
  PaintImageIdFlatSet deferred_updated_direct_images_;
  bool post_abort_flush_armed_ = false;
  base::CancelableOnceClosure post_abort_flush_closure_;
  mutable int tree_scan_cache_depth_ = 0;
  mutable std::optional<bool> cached_active_video_;
  mutable std::optional<bool> cached_active_animation_;
  mutable std::optional<bool> cached_pending_video_;
  mutable std::optional<bool> cached_pending_animation_;
  mutable size_t tree_scan_count_ = 0;
  base::WeakPtrFactory<DirectTilingController> weak_factory_{this};
};

}  // namespace cobalt
}  // namespace cc

#endif  // CC_COBALT_DIRECT_TILING_CONTROLLER_H_
