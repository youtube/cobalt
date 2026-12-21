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

#include "cc/cobalt/direct_tiling_controller.h"

#include <algorithm>
#include <limits>
#include <utility>

#include "base/check.h"
#include "base/feature_list.h"
#include "base/features.h"
#include "base/functional/bind.h"
#include "base/location.h"
#include "base/task/single_thread_task_runner.h"
#include "cc/cobalt/direct_tiling_geometry.h"
#include "cc/layers/layer_impl.h"
#include "cc/layers/picture_layer_impl.h"
#include "cc/layers/surface_layer_impl.h"
#include "cc/mojom/layer_type.mojom-shared.h"
#include "cc/resources/resource_pool.h"
#include "cc/tiles/checker_image_tracker.h"
#include "cc/tiles/tile_manager.h"
#include "cc/trees/layer_tree_frame_sink.h"
#include "cc/trees/layer_tree_host_impl.h"
#include "cc/trees/layer_tree_host_impl_client.h"
#include "cc/trees/layer_tree_impl.h"
#include "cc/trees/mutator_host.h"
#include "cc/trees/task_runner_provider.h"
#include "components/viz/common/gpu/raster_context_provider.h"
#include "gpu/command_buffer/client/context_support.h"
#include "gpu/command_buffer/client/raster_interface.h"
#include "gpu/command_buffer/common/sync_token.h"

namespace cc::cobalt {
namespace {

constexpr base::TimeDelta kMinCheckerInvalidationMaxDeferral =
    base::Milliseconds(500);
constexpr base::TimeDelta kCheckerInvalidationDeferralHeadroom =
    base::Milliseconds(500);
constexpr base::TimeDelta kMaxCheckerInvalidationMaxDeferral =
    base::Milliseconds(2000);
constexpr base::TimeDelta kPostInputSettleQuietWindow = base::Milliseconds(700);
constexpr size_t kMaxDirectPictureSettledImagesPerFrame = 1u;

}  // namespace

DirectTilingController::ScopedTreeScanCache::ScopedTreeScanCache(
    DirectTilingController* controller)
    : controller_(controller) {
  if (controller_) {
    ++controller_->tree_scan_cache_depth_;
  }
}

DirectTilingController::ScopedTreeScanCache::~ScopedTreeScanCache() {
  if (controller_ && --controller_->tree_scan_cache_depth_ == 0) {
    controller_->InvalidateTreeScanCache();
  }
}

DirectTilingController::DirectTilingController(LayerTreeHostImpl* host_impl)
    : host_impl_(host_impl) {
  DCHECK(host_impl_);
}

DirectTilingController::~DirectTilingController() {
  holdoff_closure_.Cancel();
  checker_invalidation_deferral_closure_.Cancel();
  async_decode_pause_closure_.Cancel();
  async_decode_pause_timer_armed_ = false;
  pending_checker_drain_next_frame_ = false;
  post_abort_flush_closure_.Cancel();
  post_abort_flush_armed_ = false;
  deferred_holdoff_expiry_ = false;
  deferred_direct_picture_redraw_ = false;
  deferred_updated_direct_images_.clear();
  last_input_activity_ = base::TimeTicks();
}

base::TimeDelta DirectTilingController::GetCheckerInvalidationMaxDeferral()
    const {
  return std::clamp(host_impl_->settings_.direct_picture_quad_cache_holdoff +
                        kCheckerInvalidationDeferralHeadroom,
                    kMinCheckerInvalidationMaxDeferral,
                    kMaxCheckerInvalidationMaxDeferral);
}

bool DirectTilingController::IsMainFrameOrPendingTreeInFlight() const {
  return host_impl_->HasPendingTree() || host_impl_->client_->IsCommitPending();
}

void DirectTilingController::InvalidateTreeScanCache() const {
  cached_active_video_.reset();
  cached_active_animation_.reset();
  cached_pending_video_.reset();
  cached_pending_animation_.reset();
}

void DirectTilingController::SetHoldoffTickClockForTesting(
    const base::TickClock* tick_clock) {
  tick_clock_ = tick_clock ? tick_clock : base::DefaultTickClock::GetInstance();
  host_impl_->tile_manager_.checker_image_tracker().SetTickClockForTesting(
      tick_clock_);
}

bool DirectTilingController::HasActiveVisibleVideoLayer(
    const LayerTreeImpl* tree) const {
  if (!tree) {
    return false;
  }
  std::optional<bool>* cache_slot = nullptr;
  if (tree_scan_cache_depth_ > 0) {
    if (tree == host_impl_->active_tree_.get()) {
      cache_slot = &cached_active_video_;
    } else if (tree == host_impl_->pending_tree_.get()) {
      cache_slot = &cached_pending_video_;
    }
    if (cache_slot && cache_slot->has_value()) {
      return **cache_slot;
    }
  }
  ++tree_scan_count_;
  bool found_video = false;
  for (const LayerImpl* layer : *tree) {
    if (!layer->may_contain_video() ||
        !layer->contributes_to_drawn_render_surface() ||
        !layer->draws_content() || layer->visible_layer_rect().IsEmpty()) {
      continue;
    }
    if (layer->is_surface_layer() &&
        !static_cast<const SurfaceLayerImpl*>(layer)->range().IsValid()) {
      continue;
    }
    if (layer->draw_properties()
            .occlusion_in_content_space
            .GetUnoccludedContentRect(layer->visible_layer_rect())
            .IsEmpty()) {
      continue;
    }
    found_video = true;
    break;
  }
  if (cache_slot) {
    *cache_slot = found_video;
  }
  return found_video;
}

bool DirectTilingController::HasAnyActiveTreeAnimationForDirectMode(
    const LayerTreeImpl* tree) const {
  if (!tree) {
    return false;
  }
  std::optional<bool>* cache_slot = nullptr;
  if (tree_scan_cache_depth_ > 0) {
    if (tree == host_impl_->active_tree_.get()) {
      cache_slot = &cached_active_animation_;
    } else if (tree == host_impl_->pending_tree_.get()) {
      cache_slot = &cached_pending_animation_;
    }
    if (cache_slot && cache_slot->has_value()) {
      return **cache_slot;
    }
  }
  ++tree_scan_count_;
  bool found_animation =
      host_impl_->page_scale_animation_active() ||
      (host_impl_->mutator_host_ &&
       host_impl_->mutator_host_->HasImplOnlyScrollAnimatingElement());
  if (!found_animation) {
    const MutatorHost* mutator_host = host_impl_->mutator_host_.get();
    for (const LayerImpl* layer : *tree) {
      if (!layer->draws_content()) {
        continue;
      }
      if (layer->visible_layer_rect().IsEmpty()) {
        if (layer->GetLayerType() != mojom::LayerType::kPicture ||
            static_cast<const PictureLayerImpl*>(layer)
                ->GetAnimatedTargetVisibleRectInLayerSpace()
                .IsEmpty()) {
          continue;
        }
      }
      if (HasAnimatingPropertyTreeAncestor(layer, tree, mutator_host)) {
        found_animation = true;
        break;
      }
    }
  }
  if (cache_slot) {
    *cache_slot = found_animation;
  }
  return found_animation;
}

bool DirectTilingController::ShouldHoldDirectPictureTilesInTexture(
    const LayerTreeImpl* tree) const {
  if (!host_impl_->settings_.direct_picture_quad_cache_holdoff.is_positive() ||
      !host_impl_->visible() || !host_impl_->use_gpu_rasterization() || !tree) {
    return false;
  }
  const LayerTreeImpl* target_tree = tree;
  if (target_tree == host_impl_->active_tree_.get() &&
      !host_impl_->active_tree_->lifecycle().AllowsLayerPropertyAccess() &&
      host_impl_->pending_tree_ &&
      host_impl_->pending_tree_->lifecycle().AllowsLayerPropertyAccess()) {
    target_tree = host_impl_->pending_tree_.get();
  }
  if (HasAnyActiveTreeAnimationForDirectMode(target_tree)) {
    return true;
  }
  if (HasActiveVisibleVideoLayer(target_tree)) {
    return false;
  }
  if (holdoff_until_.is_null()) {
    return false;
  }
  if (tick_clock_->NowTicks() < holdoff_until_) {
    return true;
  }
  return tree == host_impl_->active_tree_.get() &&
         IsMainFrameOrPendingTreeInFlight();
}

base::SingleThreadTaskRunner* DirectTilingController::GetTaskRunner() const {
  return host_impl_->task_runner_provider_->HasImplThread()
             ? host_impl_->task_runner_provider_->ImplThreadTaskRunner()
             : host_impl_->task_runner_provider_->MainThreadTaskRunner();
}

void DirectTilingController::ScheduleHoldoffTimer(base::TimeDelta delay) {
  base::SingleThreadTaskRunner* task_runner = GetTaskRunner();
  if (!task_runner) {
    return;
  }
  holdoff_closure_.Reset(
      base::BindOnce(&DirectTilingController::OnHoldoffTimerFired,
                     weak_factory_.GetWeakPtr()));
  timer_armed_ = true;
  task_runner->PostDelayedTask(FROM_HERE, holdoff_closure_.callback(),
                               delay.is_positive() ? delay : base::TimeDelta());
}

void DirectTilingController::
    ScheduleCheckerInvalidationDeferralTimerIfNeeded() {
  if (checker_invalidation_timer_armed_ || !host_impl_->visible()) {
    return;
  }
  base::SingleThreadTaskRunner* task_runner = GetTaskRunner();
  if (!task_runner) {
    return;
  }
  const base::TimeTicks now = tick_clock_->NowTicks();
  const base::TimeTicks oldest_pending =
      host_impl_->tile_manager_.checker_image_tracker()
          .oldest_pending_invalidation_time();
  const base::TimeDelta max_deferral = GetCheckerInvalidationMaxDeferral();
  base::TimeDelta delay = max_deferral;
  if (!oldest_pending.is_null()) {
    delay = std::max(base::TimeDelta(), max_deferral - (now - oldest_pending));
  }
  base::TimeTicks wake_at;
  if (!last_input_activity_.is_null()) {
    const base::TimeTicks quiet_until =
        last_input_activity_ + kPostInputSettleQuietWindow;
    if (now < quiet_until) {
      wake_at = std::max(wake_at, quiet_until);
    }
  }
  if (!holdoff_until_.is_null() && now < holdoff_until_) {
    wake_at = std::max(wake_at, holdoff_until_);
  }
  if (wake_at > now) {
    delay = std::min(delay, wake_at - now);
  }
  checker_invalidation_deferral_closure_.Reset(base::BindOnce(
      &DirectTilingController::OnCheckerInvalidationDeferralTimerFired,
      weak_factory_.GetWeakPtr()));
  checker_invalidation_timer_armed_ = true;
  task_runner->PostDelayedTask(
      FROM_HERE, checker_invalidation_deferral_closure_.callback(), delay);
}

void DirectTilingController::CancelCheckerInvalidationDeferralTimer() {
  checker_invalidation_deferral_closure_.Cancel();
  checker_invalidation_timer_armed_ = false;
}

void DirectTilingController::OnCheckerInvalidationDeferralTimerFired() {
  checker_invalidation_timer_armed_ = false;
  MaybeFlushCheckerImageInvalidation();
}

void DirectTilingController::UpdateAsyncDecodePauseState() {
  if (!host_impl_->settings_.checker_images_without_async_hint) {
    return;
  }
  const bool should_pause =
      host_impl_->visible() && host_impl_->use_gpu_rasterization() &&
      !HasActiveVisibleVideoLayer(host_impl_->active_tree_.get()) &&
      HasAnyActiveTreeAnimationForDirectMode(host_impl_->active_tree_.get());
  host_impl_->tile_manager_.SetAsyncCheckerDecodesPaused(should_pause);
  const base::TimeDelta remaining =
      host_impl_->tile_manager_.RemainingAsyncCheckerDecodePause();
  if (remaining.is_positive()) {
    if (!async_decode_pause_timer_armed_) {
      ScheduleAsyncDecodePauseTimer(remaining);
    }
  } else {
    const bool was_armed = async_decode_pause_timer_armed_;
    CancelAsyncDecodePauseTimer();
    if (was_armed && should_pause) {
      host_impl_->tile_manager_.ResumeAsyncCheckerDecodesIfPauseExpired();
    }
  }
}

void DirectTilingController::ScheduleAsyncDecodePauseTimer(
    base::TimeDelta delay) {
  base::SingleThreadTaskRunner* task_runner = GetTaskRunner();
  if (!task_runner) {
    return;
  }
  async_decode_pause_closure_.Reset(
      base::BindOnce(&DirectTilingController::OnAsyncDecodePauseTimerFired,
                     weak_factory_.GetWeakPtr()));
  async_decode_pause_timer_armed_ = true;
  task_runner->PostDelayedTask(FROM_HERE,
                               async_decode_pause_closure_.callback(),
                               delay.is_positive() ? delay : base::TimeDelta());
}

void DirectTilingController::CancelAsyncDecodePauseTimer() {
  async_decode_pause_closure_.Cancel();
  async_decode_pause_timer_armed_ = false;
}

void DirectTilingController::OnAsyncDecodePauseTimerFired() {
  async_decode_pause_timer_armed_ = false;
  if (!host_impl_->settings_.checker_images_without_async_hint) {
    return;
  }
  const base::TimeDelta remaining =
      host_impl_->tile_manager_.RemainingAsyncCheckerDecodePause();
  if (remaining.is_positive()) {
    ScheduleAsyncDecodePauseTimer(remaining);
    return;
  }
  host_impl_->tile_manager_.ResumeAsyncCheckerDecodesIfPauseExpired();
}

void DirectTilingController::RefreshHoldoff(bool schedule_prepare_tiles) {
  ScopedTreeScanCache scan_cache(this);
  UpdateAsyncDecodePauseState();
  const base::TimeDelta holdoff =
      host_impl_->settings_.direct_picture_quad_cache_holdoff;
  if (!holdoff.is_positive() || !host_impl_->visible() ||
      !host_impl_->use_gpu_rasterization() ||
      !HasAnyActiveTreeAnimationForDirectMode(host_impl_->active_tree_.get())) {
    return;
  }
  const base::TimeTicks now = tick_clock_->NowTicks();
  const bool was_holding = !holdoff_until_.is_null() && now < holdoff_until_;
  deferred_holdoff_expiry_ = false;
  holdoff_until_ = now + holdoff;
  max_holdoff_until_ = holdoff_until_ + holdoff;
  if (!timer_armed_) {
    ScheduleHoldoffTimer(holdoff);
  }
  if (!was_holding && host_impl_->active_tree_) {
    host_impl_->active_tree_->set_needs_update_tiles();
    if (schedule_prepare_tiles) {
      host_impl_->DidModifyTilePriorities(/*pending_update_tiles=*/true);
    } else {
      host_impl_->tile_priorities_dirty_ = true;
    }
  }
}

void DirectTilingController::ExtendActiveHoldoff() {
  ScopedTreeScanCache scan_cache(this);
  const base::TimeDelta holdoff =
      host_impl_->settings_.direct_picture_quad_cache_holdoff;
  const base::TimeTicks now = tick_clock_->NowTicks();
  if (!holdoff.is_positive() || holdoff_until_.is_null() ||
      now >= holdoff_until_ || !host_impl_->visible() ||
      !host_impl_->use_gpu_rasterization() ||
      HasActiveVisibleVideoLayer(host_impl_->active_tree_.get())) {
    return;
  }
  // Keep single-frame commits arriving mid-burst from triggering a teardown
  // redraw via a stale timer, while capping total non-animated extension at
  // twice the holdoff window so periodic commits cannot pin textures forever.
  deferred_holdoff_expiry_ = false;
  const base::TimeTicks extended = std::min(now + holdoff, max_holdoff_until_);
  if (extended > holdoff_until_) {
    holdoff_until_ = extended;
    if (!timer_armed_) {
      ScheduleHoldoffTimer(holdoff_until_ - now);
    }
  }
}

void DirectTilingController::CancelHoldoff(bool mark_tiles_dirty,
                                           bool cancel_checker_deferral) {
  const bool had_holdoff =
      !holdoff_until_.is_null() || timer_armed_ || deferred_holdoff_expiry_;
  holdoff_closure_.Cancel();
  timer_armed_ = false;
  deferred_holdoff_expiry_ = false;
  holdoff_until_ = base::TimeTicks();
  max_holdoff_until_ = base::TimeTicks();
  if (cancel_checker_deferral) {
    CancelCheckerInvalidationDeferralTimer();
    CancelAsyncDecodePauseTimer();
    if (host_impl_->settings_.checker_images_without_async_hint) {
      host_impl_->tile_manager_.SetAsyncCheckerDecodesPaused(false);
    }
    pending_checker_drain_next_frame_ = false;
    post_abort_flush_closure_.Cancel();
    post_abort_flush_armed_ = false;
    deferred_direct_picture_redraw_ = false;
    deferred_updated_direct_images_.clear();
  } else {
    UpdateAsyncDecodePauseState();
  }
  if (had_holdoff && mark_tiles_dirty) {
    if (host_impl_->active_tree_) {
      host_impl_->active_tree_->set_needs_update_tiles();
    }
    if (host_impl_->pending_tree_) {
      host_impl_->pending_tree_->set_needs_update_tiles();
    }
    host_impl_->tile_priorities_dirty_ = true;
    if (base::FeatureList::IsEnabled(
            base::features::kCobaltEvictUnusedTileResources) &&
        host_impl_->resource_pool_) {
      host_impl_->resource_pool_->EvictResourcesNotUsedSince(
          base::TimeTicks::Max());
      host_impl_->resource_pool_->FlushEvictedResources();
    }
  }
}

void DirectTilingController::NotifyInputActivity() {
  last_input_activity_ = tick_clock_->NowTicks();
  if (checker_invalidation_timer_armed_) {
    CancelCheckerInvalidationDeferralTimer();
    ScheduleCheckerInvalidationDeferralTimerIfNeeded();
  }
}

void DirectTilingController::OnHoldoffTimerFired() {
  ScopedTreeScanCache scan_cache(this);
  timer_armed_ = false;
  deferred_holdoff_expiry_ = false;
  if (!host_impl_->settings_.direct_picture_quad_cache_holdoff.is_positive() ||
      !host_impl_->visible() || !host_impl_->use_gpu_rasterization()) {
    holdoff_until_ = base::TimeTicks();
    max_holdoff_until_ = base::TimeTicks();
    return;
  }
  if (HasAnyActiveTreeAnimationForDirectMode(host_impl_->active_tree_.get())) {
    RefreshHoldoff(/*schedule_prepare_tiles=*/false);
    MaybeFlushCheckerImageInvalidation();
    return;
  }
  if (HasActiveVisibleVideoLayer(host_impl_->active_tree_.get())) {
    holdoff_until_ = base::TimeTicks();
    max_holdoff_until_ = base::TimeTicks();
  } else {
    const base::TimeTicks now = tick_clock_->NowTicks();
    if (!holdoff_until_.is_null() && now < holdoff_until_) {
      ScheduleHoldoffTimer(holdoff_until_ - now);
      MaybeFlushCheckerImageInvalidation();
      return;
    }
    if (!holdoff_until_.is_null() && IsMainFrameOrPendingTreeInFlight()) {
      deferred_holdoff_expiry_ = true;
      CancelCheckerInvalidationDeferralTimer();
      return;
    }
    if (!holdoff_until_.is_null() && !last_input_activity_.is_null() &&
        (now - last_input_activity_) < kPostInputSettleQuietWindow) {
      const base::TimeTicks deferred_until =
          std::min(last_input_activity_ + kPostInputSettleQuietWindow,
                   max_holdoff_until_);
      if (deferred_until > now) {
        holdoff_until_ = deferred_until;
        ScheduleHoldoffTimer(deferred_until - now);
        MaybeFlushCheckerImageInvalidation();
        return;
      }
    }
    holdoff_until_ = base::TimeTicks();
    max_holdoff_until_ = base::TimeTicks();
  }

  if (host_impl_->active_tree_) {
    host_impl_->active_tree_->set_needs_update_tiles();
  }
  if (host_impl_->pending_tree_) {
    host_impl_->pending_tree_->set_needs_update_tiles();
  }
  host_impl_->DidModifyTilePriorities(/*pending_update_tiles=*/false);
  MaybeFlushCheckerImageInvalidation();
}

PaintImageIdFlatSet DirectTilingController::OnPrepareTilesStart() {
  if (host_impl_->settings_.checker_images_without_async_hint &&
      host_impl_->tile_manager_.HasPendingCheckerInvalidations() &&
      host_impl_->active_tree_ &&
      host_impl_->active_tree_->needs_update_draw_properties()) {
    host_impl_->active_tree_->UpdateDrawProperties(
        /*update_tiles=*/false, /*update_image_animation_controller=*/true);
    InvalidateTreeScanCache();
  }
  if (host_impl_->settings_.direct_picture_quad_cache_holdoff.is_positive()) {
    if (!host_impl_->visible() || !host_impl_->use_gpu_rasterization()) {
      CancelHoldoff(/*mark_tiles_dirty=*/true);
    } else {
      const bool has_animation = HasAnyActiveTreeAnimationForDirectMode(
          host_impl_->active_tree_.get());
      if (has_animation) {
        RefreshHoldoff(/*schedule_prepare_tiles=*/false);
      } else if (HasActiveVisibleVideoLayer(host_impl_->active_tree_.get())) {
        CancelHoldoff(/*mark_tiles_dirty=*/true);
      }
    }
  }
  UpdateAsyncDecodePauseState();
  PaintImageIdFlatSet direct_settled_checker_images;
  if (host_impl_->settings_.checker_images_without_async_hint &&
      host_impl_->tile_manager_.HasPendingCheckerInvalidations()) {
    if (IsMainFrameOrPendingTreeInFlight()) {
      CancelCheckerInvalidationDeferralTimer();
    } else if (HasActiveAnimationForDirectCheckerInvalidation()) {
      ScheduleCheckerInvalidationDeferralTimerIfNeeded();
    } else if (host_impl_->use_gpu_rasterization() &&
               host_impl_->tile_manager_.HasTileTaskManager() &&
               !host_impl_->tile_manager_
                    .HasCheckerImagesPendingSyncTreeActivation() &&
               AffectedActivePictureLayersUseDirectQuads()) {
      CancelCheckerInvalidationDeferralTimer();
      if (!pending_checker_drain_next_frame_) {
        const size_t max_settled_images =
            HasAnyActiveTreeAnimationForDirectMode(
                host_impl_->active_tree_.get())
                ? kMaxDirectPictureSettledImagesPerFrame
                : std::numeric_limits<size_t>::max();
        direct_settled_checker_images =
            host_impl_->tile_manager_
                .TakePendingCheckerInvalidationsForDirectPicture(
                    max_settled_images);
        if (!direct_settled_checker_images.empty()) {
          host_impl_->tile_priorities_dirty_ = true;
          if (host_impl_->tile_manager_.HasPendingCheckerInvalidations()) {
            pending_checker_drain_next_frame_ = true;
            host_impl_->SetNeedsOneBeginImplFrame();
          }
        }
      }
    } else {
      CancelCheckerInvalidationDeferralTimer();
      if (!host_impl_->tile_manager_
               .HasCheckerImagesPendingSyncTreeActivation()) {
        host_impl_->client_->SetNeedsImplSideInvalidation(
            /*needs_first_draw_on_activation=*/false);
      }
    }
  }
  return direct_settled_checker_images;
}

void DirectTilingController::OnPrepareTilesFinished(
    const PaintImageIdFlatSet& settled_images,
    bool did_prepare_tiles) {
  if (settled_images.empty()) {
    return;
  }
  host_impl_->tile_manager_.ReleaseDirectPictureSettledCheckerDecodes(
      settled_images);
  if (did_prepare_tiles &&
      !host_impl_->tile_manager_.HasPendingDirectPictureImageUpdates()) {
    DidUpdateDirectPictureImages(settled_images);
  }
}

bool DirectTilingController::HasActiveAnimationForDirectCheckerInvalidation()
    const {
  const CheckerImageTracker& tracker =
      host_impl_->tile_manager_.checker_image_tracker();
  const PaintImageIdFlatSet& pending_images =
      tracker.images_pending_invalidation();
  if (pending_images.empty()) {
    return false;
  }
  const base::TimeTicks now = tick_clock_->NowTicks();
  const base::TimeTicks oldest_pending =
      tracker.oldest_pending_invalidation_time();
  if (!oldest_pending.is_null() &&
      (now - oldest_pending) >= GetCheckerInvalidationMaxDeferral()) {
    return false;
  }
  if (!last_input_activity_.is_null() &&
      (now - last_input_activity_) < kPostInputSettleQuietWindow) {
    return true;
  }
  if (ShouldHoldDirectPictureTilesInTexture(host_impl_->active_tree_.get())) {
    return true;
  }
  if (host_impl_->mutator_host_ &&
      host_impl_->mutator_host_->HasImplOnlyScrollAnimatingElement()) {
    return true;
  }
  const LayerTreeImpl* tree = host_impl_->active_tree_.get();
  if (!tree) {
    return false;
  }
  if (!host_impl_->active_tree_->lifecycle().AllowsLayerPropertyAccess() &&
      host_impl_->pending_tree_ &&
      host_impl_->pending_tree_->lifecycle().AllowsLayerPropertyAccess()) {
    tree = host_impl_->pending_tree_.get();
  }
  for (const PictureLayerImpl* layer : tree->picture_layers()) {
    if (!layer->draws_content() ||
        !layer->ReferencesAnyDiscardableImage(pending_images)) {
      continue;
    }
    if (HasAnimatingPropertyTreeAncestor(layer, tree)) {
      return true;
    }
  }
  return false;
}

bool DirectTilingController::ShouldDeferCheckerInvalidationsOnSyncTree(
    const LayerTreeImpl* sync_tree) const {
  if (!sync_tree || !host_impl_->settings_.checker_images_without_async_hint ||
      !host_impl_->tile_manager_.HasPendingCheckerInvalidations()) {
    return false;
  }
  const base::TimeTicks oldest_pending =
      host_impl_->tile_manager_.checker_image_tracker()
          .oldest_pending_invalidation_time();
  if (!oldest_pending.is_null() && (tick_clock_->NowTicks() - oldest_pending) >=
                                       GetCheckerInvalidationMaxDeferral()) {
    return false;
  }
  return HasAnyActiveTreeAnimationForDirectMode(sync_tree);
}

bool DirectTilingController::AffectedActivePictureLayersUseDirectQuads() const {
  if (!host_impl_->active_tree_) {
    return false;
  }
  const PaintImageIdFlatSet& pending_images =
      host_impl_->tile_manager_.checker_image_tracker()
          .images_pending_invalidation();
  for (const PictureLayerImpl* layer :
       host_impl_->active_tree_->picture_layers()) {
    if (layer->draws_content() &&
        layer->ReferencesAnyDiscardableImage(pending_images) &&
        layer->ShouldCacheTileInTexture()) {
      return false;
    }
  }
  return true;
}

void DirectTilingController::MaybeFlushCheckerImageInvalidation() {
  ScopedTreeScanCache scan_cache(this);
  UpdateAsyncDecodePauseState();
  if (!host_impl_->settings_.checker_images_without_async_hint ||
      !host_impl_->tile_manager_.HasPendingCheckerInvalidations()) {
    pending_checker_drain_next_frame_ = false;
    CancelCheckerInvalidationDeferralTimer();
    return;
  }
  if (pending_checker_drain_next_frame_) {
    return;
  }
  if (IsMainFrameOrPendingTreeInFlight()) {
    CancelCheckerInvalidationDeferralTimer();
    return;
  }
  if (HasActiveAnimationForDirectCheckerInvalidation()) {
    ScheduleCheckerInvalidationDeferralTimerIfNeeded();
    return;
  }
  CancelCheckerInvalidationDeferralTimer();
  if (host_impl_->use_gpu_rasterization() &&
      host_impl_->tile_manager_.HasTileTaskManager() &&
      !host_impl_->tile_manager_.HasCheckerImagesPendingSyncTreeActivation() &&
      ((host_impl_->active_tree_ &&
        host_impl_->active_tree_->needs_update_draw_properties()) ||
       AffectedActivePictureLayersUseDirectQuads())) {
    host_impl_->DidModifyTilePriorities(/*pending_update_tiles=*/false);
    return;
  }
  host_impl_->client_->SetNeedsImplSideInvalidation(
      /*needs_first_draw_on_activation=*/false);
}

void DirectTilingController::NotifyWhenWorkerRasterCommandsComplete(
    base::OnceClosure callback) {
  if (!host_impl_->layer_tree_frame_sink_) {
    std::move(callback).Run();
    return;
  }
  auto* worker_context_provider =
      host_impl_->layer_tree_frame_sink_->worker_context_provider();
  auto* context_provider =
      host_impl_->layer_tree_frame_sink_->context_provider();
  if (!worker_context_provider || !context_provider ||
      !context_provider->ContextSupport()) {
    std::move(callback).Run();
    return;
  }
  gpu::SyncToken sync_token;
  {
    viz::RasterContextProvider::ScopedRasterContextLock scoped_lock(
        worker_context_provider);
    if (auto* ri = worker_context_provider->RasterInterface()) {
      ri->GenSyncTokenCHROMIUM(sync_token.GetData());
    }
  }
  if (!sync_token.HasData()) {
    std::move(callback).Run();
    return;
  }
  context_provider->ContextSupport()->SignalSyncToken(sync_token,
                                                      std::move(callback));
}

void DirectTilingController::ApplyDirectPictureImageUpdates(
    const PaintImageIdFlatSet& updated_images,
    bool allow_redraw) {
  if (!host_impl_->active_tree_) {
    return;
  }
  ScopedTreeScanCache scan_cache(this);
  bool has_damage = false;
  for (PictureLayerImpl* layer : host_impl_->active_tree_->picture_layers()) {
    if ((!updated_images.empty() &&
         layer->DidUpdateDirectPictureImages(updated_images)) ||
        !layer->GetDamageRect().IsEmpty()) {
      has_damage = true;
    }
  }
  if (allow_redraw && has_damage && !host_impl_->client_->IsInsideDraw()) {
    host_impl_->SetNeedsRedraw();
  }
}

void DirectTilingController::DidUpdateDirectPictureImages(
    const PaintImageIdFlatSet& updated_images) {
  if (!host_impl_->active_tree_) {
    return;
  }
  if (IsMainFrameOrPendingTreeInFlight()) {
    deferred_direct_picture_redraw_ = true;
    deferred_updated_direct_images_.insert(updated_images.begin(),
                                           updated_images.end());
    return;
  }
  ApplyDirectPictureImageUpdates(updated_images, /*allow_redraw=*/true);
}

bool DirectTilingController::DeferDirectPictureRedrawIfNeeded() {
  if (!IsMainFrameOrPendingTreeInFlight()) {
    return false;
  }
  deferred_direct_picture_redraw_ = true;
  return true;
}

void DirectTilingController::OnActivateSyncTree(bool had_pending_commit) {
  post_abort_flush_closure_.Cancel();
  post_abort_flush_armed_ = false;
  PaintImageIdFlatSet deferred_images;
  deferred_images.swap(deferred_updated_direct_images_);
  deferred_direct_picture_redraw_ = false;
  if (!deferred_images.empty()) {
    ApplyDirectPictureImageUpdates(deferred_images, /*allow_redraw=*/false);
  }
  if (had_pending_commit) {
    ExtendActiveHoldoff();
    if (host_impl_->visible() &&
        host_impl_->settings_.checker_images_without_async_hint) {
      last_input_activity_ = tick_clock_->NowTicks();
      if (checker_invalidation_timer_armed_) {
        CancelCheckerInvalidationDeferralTimer();
      }
    }
  }
  if (host_impl_->settings_.checker_images_without_async_hint &&
      host_impl_->tile_manager_.HasPendingCheckerInvalidations()) {
    auto tree_references = [](const LayerTreeImpl* tree,
                              const PaintImageIdFlatSet& single_id) {
      if (!tree) {
        return false;
      }
      for (const PictureLayerImpl* layer : tree->picture_layers()) {
        if (layer->draws_content() &&
            layer->ReferencesAnyDiscardableImage(single_id)) {
          return true;
        }
      }
      return false;
    };
    host_impl_->tile_manager_.PruneUnreferencedPendingCheckerInvalidations(
        [this, &tree_references](PaintImage::Id id) {
          const PaintImageIdFlatSet single_id = {id};
          return tree_references(host_impl_->active_tree_.get(), single_id) ||
                 tree_references(host_impl_->pending_tree_.get(), single_id);
        });
  }
  if (deferred_holdoff_expiry_) {
    OnHoldoffTimerFired();
  } else {
    MaybeFlushCheckerImageInvalidation();
  }
}

void DirectTilingController::OnBeginMainFrameAborted() {
  if (!deferred_holdoff_expiry_ && !deferred_direct_picture_redraw_ &&
      deferred_updated_direct_images_.empty() &&
      (!host_impl_->settings_.checker_images_without_async_hint ||
       !host_impl_->tile_manager_.HasPendingCheckerInvalidations())) {
    return;
  }
  if (post_abort_flush_armed_) {
    return;
  }
  base::SingleThreadTaskRunner* task_runner = GetTaskRunner();
  if (!task_runner) {
    return;
  }
  post_abort_flush_closure_.Reset(base::BindOnce(
      &DirectTilingController::OnPostAbortFlush, weak_factory_.GetWeakPtr()));
  post_abort_flush_armed_ = true;
  task_runner->PostTask(FROM_HERE, post_abort_flush_closure_.callback());
}

void DirectTilingController::OnPostAbortFlush() {
  post_abort_flush_armed_ = false;
  if (IsMainFrameOrPendingTreeInFlight()) {
    return;
  }
  if (deferred_direct_picture_redraw_ ||
      !deferred_updated_direct_images_.empty()) {
    PaintImageIdFlatSet deferred_images;
    deferred_images.swap(deferred_updated_direct_images_);
    deferred_direct_picture_redraw_ = false;
    ApplyDirectPictureImageUpdates(deferred_images, /*allow_redraw=*/true);
  }
  if (deferred_holdoff_expiry_) {
    OnHoldoffTimerFired();
  } else {
    MaybeFlushCheckerImageInvalidation();
  }
}

void DirectTilingController::OnWillBeginImplFrame() {
  if (!pending_checker_drain_next_frame_) {
    return;
  }
  pending_checker_drain_next_frame_ = false;
  MaybeFlushCheckerImageInvalidation();
}

}  // namespace cc::cobalt
