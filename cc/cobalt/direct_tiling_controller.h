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

#include "base/cancelable_callback.h"
#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/time/default_tick_clock.h"
#include "base/time/tick_clock.h"
#include "base/time/time.h"
#include "cc/cc_export.h"
#include "cc/paint/image_id.h"

namespace cc {

class LayerTreeHostImpl;
class LayerTreeImpl;

namespace cobalt {

// Owns Cobalt's direct-tiling burst holdoff timer (400 ms holdoff with 0 ms
// video suppression), direct-settled checker-image invalidation fast path
// (500 ms max deferral cap), and worker-raster GPU SyncToken completion bridge
// on behalf of LayerTreeHostImpl. Allocated only when
// LayerTreeSettings::use_direct_picture_quads_when_static is true.
class CC_EXPORT DirectTilingController {
 public:
  explicit DirectTilingController(LayerTreeHostImpl* host_impl);
  DirectTilingController(const DirectTilingController&) = delete;
  DirectTilingController& operator=(const DirectTilingController&) = delete;
  ~DirectTilingController();

  bool HasActiveVisibleVideoLayer(const LayerTreeImpl* tree) const;
  bool HasAnyActiveTreeAnimationForDirectMode(const LayerTreeImpl* tree) const;
  bool ShouldHoldDirectPictureTilesInTexture(const LayerTreeImpl* tree) const;

  void RefreshHoldoff(bool schedule_prepare_tiles);
  void CancelHoldoff(bool mark_tiles_dirty);
  void OnHoldoffTimerFired();

  // Runs at the start and end of LayerTreeHostImpl::PrepareTiles().
  PaintImageIdFlatSet OnPrepareTilesStart();
  void OnPrepareTilesFinished(const PaintImageIdFlatSet& settled_images,
                              bool did_prepare_tiles);

  bool HasActiveAnimationForDirectCheckerInvalidation() const;
  bool AffectedActivePictureLayersUseDirectQuads() const;
  void MaybeFlushCheckerImageInvalidation();

  void NotifyWhenWorkerRasterCommandsComplete(base::OnceClosure callback);
  void DidUpdateDirectPictureImages();

  void SetHoldoffTickClockForTesting(const base::TickClock* tick_clock);
  bool is_holdoff_active_for_testing() const {
    return !holdoff_until_.is_null();
  }
  bool is_holdoff_timer_armed_for_testing() const { return timer_armed_; }

 private:
  void ScheduleHoldoffTimer(base::TimeDelta delay);

  raw_ptr<LayerTreeHostImpl> host_impl_;
  raw_ptr<const base::TickClock> tick_clock_ =
      base::DefaultTickClock::GetInstance();
  base::TimeTicks holdoff_until_;
  bool timer_armed_ = false;
  base::CancelableOnceClosure holdoff_closure_;
  base::WeakPtrFactory<DirectTilingController> weak_factory_{this};
};

}  // namespace cobalt
}  // namespace cc

#endif  // CC_COBALT_DIRECT_TILING_CONTROLLER_H_
