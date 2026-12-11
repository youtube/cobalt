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

#include <utility>

#include "base/check.h"
#include "base/functional/bind.h"
#include "base/location.h"
#include "base/task/single_thread_task_runner.h"
#include "cc/layers/layer_impl.h"
#include "cc/layers/picture_layer_impl.h"
#include "cc/layers/surface_layer_impl.h"
#include "cc/mojom/layer_type.mojom-shared.h"
#include "cc/tiles/checker_image_tracker.h"
#include "cc/tiles/tile_manager.h"
#include "cc/trees/effect_node.h"
#include "cc/trees/layer_tree_frame_sink.h"
#include "cc/trees/layer_tree_host_impl.h"
#include "cc/trees/layer_tree_host_impl_client.h"
#include "cc/trees/layer_tree_impl.h"
#include "cc/trees/mutator_host.h"
#include "cc/trees/property_tree.h"
#include "cc/trees/task_runner_provider.h"
#include "cc/trees/transform_node.h"
#include "components/viz/common/gpu/raster_context_provider.h"
#include "gpu/command_buffer/client/context_support.h"
#include "gpu/command_buffer/client/raster_interface.h"
#include "gpu/command_buffer/common/sync_token.h"

namespace cc::cobalt {
namespace {

constexpr base::TimeDelta kDirectCheckerInvalidationMaxDeferral =
    base::Milliseconds(500);

}  // namespace

DirectTilingController::DirectTilingController(LayerTreeHostImpl* host_impl)
    : host_impl_(host_impl) {
  DCHECK(host_impl_);
}

DirectTilingController::~DirectTilingController() {
  holdoff_closure_.Cancel();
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
    return true;
  }
  return false;
}

bool DirectTilingController::HasAnyActiveTreeAnimationForDirectMode(
    const LayerTreeImpl* tree) const {
  if (!tree) {
    return false;
  }
  if (host_impl_->page_scale_animation_active()) {
    return true;
  }
  if (host_impl_->mutator_host_ &&
      host_impl_->mutator_host_->HasImplOnlyScrollAnimatingElement()) {
    return true;
  }
  const PropertyTrees* property_trees = tree->property_trees();
  const TransformTree& transform_tree = property_trees->transform_tree();
  const EffectTree& effect_tree = property_trees->effect_tree();
  const int transform_tree_size = static_cast<int>(transform_tree.size());
  const int effect_tree_size = static_cast<int>(effect_tree.size());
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
    for (int node_id = layer->transform_tree_index();
         node_id > kRootPropertyNodeId && node_id < transform_tree_size;) {
      const TransformNode* node = transform_tree.Node(node_id);
      if (!node) {
        break;
      }
      if (node->has_potential_animation || node->is_currently_animating) {
        return true;
      }
      node_id = node->parent_id;
    }
    for (int node_id = layer->effect_tree_index();
         node_id > kRootPropertyNodeId && node_id < effect_tree_size;) {
      const EffectNode* node = effect_tree.Node(node_id);
      if (!node) {
        break;
      }
      if (node->has_potential_opacity_animation ||
          node->has_potential_filter_animation ||
          node->has_potential_backdrop_filter_animation) {
        return true;
      }
      node_id = node->parent_id;
    }
  }
  return false;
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
  if (HasActiveVisibleVideoLayer(target_tree)) {
    return false;
  }
  if (HasAnyActiveTreeAnimationForDirectMode(target_tree)) {
    return true;
  }
  return !holdoff_until_.is_null() && tick_clock_->NowTicks() < holdoff_until_;
}

void DirectTilingController::ScheduleHoldoffTimer(base::TimeDelta delay) {
  base::SingleThreadTaskRunner* task_runner =
      host_impl_->task_runner_provider_->HasImplThread()
          ? host_impl_->task_runner_provider_->ImplThreadTaskRunner()
          : host_impl_->task_runner_provider_->MainThreadTaskRunner();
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

void DirectTilingController::RefreshHoldoff(bool schedule_prepare_tiles) {
  if (!host_impl_->settings_.direct_picture_quad_cache_holdoff.is_positive() ||
      !host_impl_->visible() || !host_impl_->use_gpu_rasterization() ||
      HasActiveVisibleVideoLayer(host_impl_->active_tree_.get()) ||
      !HasAnyActiveTreeAnimationForDirectMode(host_impl_->active_tree_.get())) {
    return;
  }
  const base::TimeTicks now = tick_clock_->NowTicks();
  const bool was_holding = !holdoff_until_.is_null() && now < holdoff_until_;
  holdoff_until_ =
      now + host_impl_->settings_.direct_picture_quad_cache_holdoff;
  if (!timer_armed_) {
    ScheduleHoldoffTimer(
        host_impl_->settings_.direct_picture_quad_cache_holdoff);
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

void DirectTilingController::CancelHoldoff(bool mark_tiles_dirty) {
  const bool had_holdoff = !holdoff_until_.is_null() || timer_armed_;
  holdoff_closure_.Cancel();
  timer_armed_ = false;
  holdoff_until_ = base::TimeTicks();
  if (had_holdoff && mark_tiles_dirty) {
    if (host_impl_->active_tree_) {
      host_impl_->active_tree_->set_needs_update_tiles();
    }
    if (host_impl_->pending_tree_) {
      host_impl_->pending_tree_->set_needs_update_tiles();
    }
    host_impl_->tile_priorities_dirty_ = true;
  }
}

void DirectTilingController::OnHoldoffTimerFired() {
  timer_armed_ = false;
  if (!host_impl_->settings_.direct_picture_quad_cache_holdoff.is_positive() ||
      !host_impl_->visible() || !host_impl_->use_gpu_rasterization()) {
    holdoff_until_ = base::TimeTicks();
    return;
  }
  if (HasActiveVisibleVideoLayer(host_impl_->active_tree_.get())) {
    holdoff_until_ = base::TimeTicks();
  } else if (HasAnyActiveTreeAnimationForDirectMode(
                 host_impl_->active_tree_.get())) {
    RefreshHoldoff(/*schedule_prepare_tiles=*/false);
    return;
  } else {
    const base::TimeTicks now = tick_clock_->NowTicks();
    if (!holdoff_until_.is_null() && now < holdoff_until_) {
      ScheduleHoldoffTimer(holdoff_until_ - now);
      return;
    }
    holdoff_until_ = base::TimeTicks();
  }

  if (host_impl_->active_tree_) {
    host_impl_->active_tree_->set_needs_update_tiles();
  }
  if (host_impl_->pending_tree_) {
    host_impl_->pending_tree_->set_needs_update_tiles();
  }
  host_impl_->tile_priorities_dirty_ = true;
  host_impl_->PrepareTiles();
  MaybeFlushCheckerImageInvalidation();
}

PaintImageIdFlatSet DirectTilingController::OnPrepareTilesStart() {
  if (host_impl_->settings_.direct_picture_quad_cache_holdoff.is_positive()) {
    if (!host_impl_->visible() || !host_impl_->use_gpu_rasterization() ||
        HasActiveVisibleVideoLayer(host_impl_->active_tree_.get())) {
      CancelHoldoff(/*mark_tiles_dirty=*/true);
    } else if (HasAnyActiveTreeAnimationForDirectMode(
                   host_impl_->active_tree_.get())) {
      RefreshHoldoff(/*schedule_prepare_tiles=*/false);
    }
  }
  PaintImageIdFlatSet direct_settled_checker_images;
  if (host_impl_->use_gpu_rasterization() &&
      host_impl_->tile_manager_.HasTileTaskManager() &&
      host_impl_->settings_.checker_images_without_async_hint &&
      host_impl_->tile_manager_.HasPendingCheckerInvalidations() &&
      !HasActiveAnimationForDirectCheckerInvalidation() &&
      !host_impl_->HasPendingTree() &&
      !host_impl_->tile_manager_.HasCheckerImagesPendingSyncTreeActivation() &&
      AffectedActivePictureLayersUseDirectQuads()) {
    direct_settled_checker_images =
        host_impl_->tile_manager_
            .TakePendingCheckerInvalidationsForDirectPicture();
    if (!direct_settled_checker_images.empty()) {
      host_impl_->tile_priorities_dirty_ = true;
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
    DidUpdateDirectPictureImages();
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
  const base::TimeTicks oldest_pending =
      tracker.oldest_pending_invalidation_time();
  if (!oldest_pending.is_null() && (tick_clock_->NowTicks() - oldest_pending) >=
                                       kDirectCheckerInvalidationMaxDeferral) {
    return false;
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
  const PropertyTrees* property_trees = tree->property_trees();
  const TransformTree& transform_tree = property_trees->transform_tree();
  const EffectTree& effect_tree = property_trees->effect_tree();
  const int transform_tree_size = static_cast<int>(transform_tree.size());
  const int effect_tree_size = static_cast<int>(effect_tree.size());
  for (const PictureLayerImpl* layer : tree->picture_layers()) {
    if (!layer->draws_content() ||
        !layer->ReferencesAnyDiscardableImage(pending_images)) {
      continue;
    }
    for (int node_id = layer->transform_tree_index();
         node_id > kRootPropertyNodeId && node_id < transform_tree_size;) {
      const TransformNode* node = transform_tree.Node(node_id);
      if (!node) {
        break;
      }
      if (node->has_potential_animation || node->is_currently_animating) {
        return true;
      }
      node_id = node->parent_id;
    }
    for (int node_id = layer->effect_tree_index();
         node_id > kRootPropertyNodeId && node_id < effect_tree_size;) {
      const EffectNode* node = effect_tree.Node(node_id);
      if (!node) {
        break;
      }
      if (node->has_potential_opacity_animation ||
          node->has_potential_filter_animation ||
          node->has_potential_backdrop_filter_animation) {
        return true;
      }
      node_id = node->parent_id;
    }
  }
  return false;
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
  if (!host_impl_->settings_.checker_images_without_async_hint ||
      !host_impl_->tile_manager_.HasPendingCheckerInvalidations() ||
      HasActiveAnimationForDirectCheckerInvalidation()) {
    return;
  }
  if (host_impl_->active_tree_ &&
      host_impl_->active_tree_->needs_update_draw_properties()) {
    host_impl_->active_tree_->UpdateDrawProperties(
        /*update_tiles=*/true, /*update_image_animation_controller=*/true);
  }
  if (host_impl_->use_gpu_rasterization() &&
      host_impl_->tile_manager_.HasTileTaskManager() &&
      !host_impl_->HasPendingTree() &&
      !host_impl_->tile_manager_.HasCheckerImagesPendingSyncTreeActivation() &&
      AffectedActivePictureLayersUseDirectQuads()) {
    host_impl_->PrepareTiles();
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

void DirectTilingController::DidUpdateDirectPictureImages() {
  if (!host_impl_->active_tree_) {
    return;
  }
  bool has_damage = false;
  for (PictureLayerImpl* layer : host_impl_->active_tree_->picture_layers()) {
    if (layer->DidUpdateDirectPictureImages() ||
        !layer->GetDamageRect().IsEmpty()) {
      has_damage = true;
    }
  }
  if (has_damage && !host_impl_->client_->IsInsideDraw()) {
    host_impl_->SetNeedsRedraw();
  }
}

}  // namespace cc::cobalt
