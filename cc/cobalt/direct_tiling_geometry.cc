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

#include "cc/cobalt/direct_tiling_geometry.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

#include "base/numerics/safe_conversions.h"
#include "cc/base/math_util.h"
#include "cc/base/region.h"
#include "cc/layers/layer_impl.h"
#include "cc/layers/picture_layer_impl.h"
#include "cc/mojom/layer_type.mojom-shared.h"
#include "cc/paint/discardable_image_map.h"
#include "cc/paint/display_item_list.h"
#include "cc/raster/raster_source.h"
#include "cc/tiles/picture_layer_tiling.h"
#include "cc/tiles/tile_manager.h"
#include "cc/trees/effect_node.h"
#include "cc/trees/image_animation_controller.h"
#include "cc/trees/layer_tree_host_impl.h"
#include "cc/trees/layer_tree_impl.h"
#include "cc/trees/mutator_host.h"
#include "cc/trees/property_tree.h"
#include "cc/trees/transform_node.h"
#include "components/viz/common/quads/compositor_render_pass.h"
#include "components/viz/common/quads/shared_quad_state.h"
#include "third_party/skia/include/core/SkColor.h"
#include "ui/gfx/geometry/outsets.h"
#include "ui/gfx/geometry/rect_f.h"
#include "ui/gfx/geometry/transform.h"

namespace cc::cobalt {
namespace {

gfx::Rect SafeIntersectRects(const gfx::Rect& one, const gfx::Rect& two) {
  if (one.IsEmpty() || two.IsEmpty()) {
    return gfx::Rect();
  }
  const int rx = std::max(one.x(), two.x());
  const int ry = std::max(one.y(), two.y());
  const int64_t rr = std::min(static_cast<int64_t>(one.x()) + one.width(),
                              static_cast<int64_t>(two.x()) + two.width());
  const int64_t rb = std::min(static_cast<int64_t>(one.y()) + one.height(),
                              static_cast<int64_t>(two.y()) + two.height());
  if (rx > rr || ry > rb) {
    return gfx::Rect();
  }
  return gfx::Rect(rx, ry, static_cast<int>(rr - rx),
                   static_cast<int>(rb - ry));
}

}  // namespace

bool HasAnimatingPropertyTreeAncestor(const LayerImpl* layer,
                                      const LayerTreeImpl* tree,
                                      const MutatorHost* finite_filter_host) {
  const PropertyTrees* property_trees = tree->property_trees();
  const TransformTree& transform_tree = property_trees->transform_tree();
  const EffectTree& effect_tree = property_trees->effect_tree();
  const int transform_tree_size = static_cast<int>(transform_tree.size());
  const int effect_tree_size = static_cast<int>(effect_tree.size());
  const ElementListType list_type =
      tree->IsActiveTree() ? ElementListType::ACTIVE : ElementListType::PENDING;
  for (int node_id = layer->transform_tree_index();
       node_id > kRootPropertyNodeId && node_id < transform_tree_size;) {
    const TransformNode* node = transform_tree.Node(node_id);
    if (!node) {
      break;
    }
    if ((node->has_potential_animation || node->is_currently_animating) &&
        (!finite_filter_host || !node->element_id ||
         !finite_filter_host->HasOnlyInfiniteActiveAnimations(node->element_id,
                                                              list_type))) {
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
    if ((node->has_potential_opacity_animation ||
         node->has_potential_filter_animation ||
         node->has_potential_backdrop_filter_animation) &&
        (!finite_filter_host || !node->element_id ||
         !finite_filter_host->HasOnlyInfiniteActiveAnimations(node->element_id,
                                                              list_type))) {
      return true;
    }
    node_id = node->parent_id;
  }
  return false;
}

bool IsLayerImplAnimated(const LayerImpl* layer) {
  if (layer->screen_space_transform_is_animating()) {
    return true;
  }

  bool has_existing_uninvalidated_twin = false;
  if (layer->GetLayerType() == mojom::LayerType::kPicture) {
    const auto* picture_layer = static_cast<const PictureLayerImpl*>(layer);
    const Region* invalidation =
        const_cast<PictureLayerImpl*>(picture_layer)->GetPendingInvalidation();
    has_existing_uninvalidated_twin =
        picture_layer->GetPendingOrActiveTwinLayer() != nullptr &&
        (!invalidation || invalidation->IsEmpty());
  }

  const PropertyTrees* property_trees =
      layer->layer_tree_impl()->property_trees();
  const TransformTree& transform_tree = property_trees->transform_tree();
  const int transform_tree_size = static_cast<int>(transform_tree.size());
  for (int node_id = layer->transform_tree_index();
       node_id > kRootPropertyNodeId && node_id < transform_tree_size;) {
    const TransformNode* node = transform_tree.Node(node_id);
    if (!node) {
      break;
    }
    if (node->has_potential_animation || node->is_currently_animating ||
        node->to_screen_is_potentially_animated ||
        node->will_change_transform ||
        node->node_or_ancestors_will_change_transform ||
        (has_existing_uninvalidated_twin && node->transform_changed())) {
      return true;
    }
    node_id = node->parent_id;
  }

  const EffectTree& effect_tree = property_trees->effect_tree();
  const int effect_tree_size = static_cast<int>(effect_tree.size());
  for (int node_id = layer->effect_tree_index();
       node_id > kRootPropertyNodeId && node_id < effect_tree_size;) {
    const EffectNode* node = effect_tree.Node(node_id);
    if (!node) {
      break;
    }
    if (node->has_potential_opacity_animation ||
        node->has_potential_filter_animation ||
        node->has_potential_backdrop_filter_animation ||
        (has_existing_uninvalidated_twin && node->effect_changed)) {
      return true;
    }
    node_id = node->parent_id;
  }

  return false;
}

gfx::Rect GetInitialVisibleLayerRect(const PictureLayerImpl* layer) {
  gfx::Rect visible_rect = layer->visible_layer_rect();
  gfx::Rect viewport_rect =
      layer->layer_tree_impl()->ViewportRectForTilePriority();
  if (viewport_rect.IsEmpty()) {
    viewport_rect = layer->layer_tree_impl()->GetDeviceViewport();
  }
  if (!viewport_rect.IsEmpty() &&
      (visible_rect.IsEmpty() || layer->IsSingleTileVisibleOnlyEnabled())) {
    gfx::Transform view_to_layer;
    if (layer->ScreenSpaceTransform().GetInverse(&view_to_layer)) {
      gfx::Rect projected_viewport =
          MathUtil::ProjectEnclosingClippedRect(view_to_layer, viewport_rect);
      if (visible_rect.IsEmpty()) {
        visible_rect = projected_viewport;
      } else {
        visible_rect.Intersect(projected_viewport);
      }
    }
  }
  visible_rect.Intersect(gfx::Rect(layer->bounds()));
  if (const RasterSource* raster_source = layer->GetRasterSource()) {
    visible_rect.Intersect(raster_source->recorded_bounds());
  }
  return visible_rect;
}

gfx::Rect GetAnimatedTargetVisibleRectInLayerSpace(
    const PictureLayerImpl* layer) {
  if (!layer->IsSingleTileVisibleInterestAreaEnabled()) {
    return gfx::Rect();
  }
  if (!layer->IsOnActiveOrPendingTree()) {
    return gfx::Rect();
  }
  const MutatorHost* mutator_host = layer->layer_tree_impl()->mutator_host();
  if (!mutator_host) {
    return gfx::Rect();
  }
  const TransformTree& transform_tree =
      layer->layer_tree_impl()->property_trees()->transform_tree();
  const int transform_index = layer->transform_tree_index();
  if (transform_index <= kInvalidPropertyNodeId ||
      transform_index >= static_cast<int>(transform_tree.size())) {
    return gfx::Rect();
  }
  const TransformNode* leaf_node = transform_tree.Node(transform_index);
  if (!leaf_node || !leaf_node->to_screen_is_potentially_animated) {
    return gfx::Rect();
  }

  constexpr size_t kInlineTransformChainCapacity = 32;
  std::array<const TransformNode*, kInlineTransformChainCapacity> inline_chain;
  std::vector<const TransformNode*> overflow_chain;
  size_t chain_length = 0;
  for (const TransformNode* node = leaf_node;
       node && node->id > kRootPropertyNodeId;
       node = transform_tree.parent(node)) {
    if (chain_length < kInlineTransformChainCapacity) {
      inline_chain[chain_length] = node;
    } else {
      if (overflow_chain.empty()) {
        overflow_chain.assign(inline_chain.begin(), inline_chain.end());
      }
      overflow_chain.push_back(node);
    }
    ++chain_length;
  }
  if (chain_length == 0) {
    return gfx::Rect();
  }

  const ElementListType list_type = layer->layer_tree_impl()->IsActiveTree()
                                        ? ElementListType::ACTIVE
                                        : ElementListType::PENDING;
  gfx::Transform target_to_screen =
      transform_tree.ToScreen(kRootPropertyNodeId);
  bool found_active_animation = false;

  for (size_t i = chain_length; i > 0; --i) {
    const TransformNode* ancestor =
        overflow_chain.empty() ? inline_chain[i - 1] : overflow_chain[i - 1];
    if (ancestor->flattens_inherited_transform) {
      target_to_screen.Flatten();
    }
    gfx::Transform node_to_parent = ancestor->to_parent;
    gfx::Transform target_local;
    if (ancestor->has_potential_animation && ancestor->element_id &&
        mutator_host->GetTransformAnimationTarget(ancestor->element_id,
                                                  list_type, &target_local)) {
      found_active_animation = true;
      node_to_parent.Translate(-ancestor->snap_amount.x(),
                               -ancestor->snap_amount.y());
      node_to_parent.Translate3d(ancestor->origin.x(), ancestor->origin.y(),
                                 ancestor->origin.z());
      gfx::Transform inv_local;
      if (ancestor->local.GetInverse(&inv_local)) {
        node_to_parent.PreConcat(inv_local);
        node_to_parent.PreConcat(target_local);
        node_to_parent.Translate3d(-ancestor->origin.x(), -ancestor->origin.y(),
                                   -ancestor->origin.z());
      } else {
        node_to_parent = gfx::Transform();
        node_to_parent.Translate3d(
            ancestor->post_translation.x() + ancestor->origin.x(),
            ancestor->post_translation.y() + ancestor->origin.y(),
            ancestor->origin.z());
        node_to_parent.Translate(-ancestor->scroll_offset().x(),
                                 -ancestor->scroll_offset().y());
        node_to_parent.PreConcat(target_local);
        node_to_parent.Translate3d(-ancestor->origin.x(), -ancestor->origin.y(),
                                   -ancestor->origin.z());
      }
    }
    target_to_screen.PreConcat(node_to_parent);
  }

  if (!found_active_animation) {
    return gfx::Rect();
  }

  target_to_screen.Translate(layer->offset_to_transform_parent().x(),
                             layer->offset_to_transform_parent().y());

  gfx::Rect viewport_rect =
      layer->layer_tree_impl()->ViewportRectForTilePriority();
  if (viewport_rect.IsEmpty()) {
    viewport_rect = layer->layer_tree_impl()->GetDeviceViewport();
  }
  if (viewport_rect.IsEmpty()) {
    return gfx::Rect();
  }

  gfx::Transform target_view_to_layer;
  if (!target_to_screen.GetInverse(&target_view_to_layer)) {
    return gfx::Rect();
  }
  gfx::Rect swept_rect = MathUtil::ProjectEnclosingClippedRect(
      target_view_to_layer, viewport_rect);
  if (swept_rect.IsEmpty()) {
    return gfx::Rect();
  }

  gfx::Transform current_view_to_layer;
  if (layer->ScreenSpaceTransform().GetInverse(&current_view_to_layer)) {
    gfx::Rect current_projected = MathUtil::ProjectEnclosingClippedRect(
        current_view_to_layer, viewport_rect);
    if (!current_projected.IsEmpty()) {
      swept_rect.Union(current_projected);
      gfx::Rect max_lookahead = current_projected;
      max_lookahead.Outset(gfx::Outsets::VH(current_projected.height(),
                                            current_projected.width()));
      swept_rect.Intersect(max_lookahead);
    }
  }

  swept_rect.Intersect(gfx::Rect(layer->bounds()));
  if (const RasterSource* raster_source = layer->GetRasterSource()) {
    swept_rect.Intersect(raster_source->recorded_bounds());
  }
  if (swept_rect.IsEmpty() || swept_rect == GetInitialVisibleLayerRect(layer)) {
    return gfx::Rect();
  }
  return swept_rect;
}

bool CanMergeSubViewportStrips(const PictureLayerImpl* layer,
                               const gfx::Size& base_tile_size,
                               const gfx::Size& gpu_tile_size,
                               float device_scale_factor,
                               const gfx::Size& content_bounds) {
  if (content_bounds.width() > gpu_tile_size.width() ||
      content_bounds.height() >= base_tile_size.height()) {
    return false;
  }
  const RasterSource* raster_source = layer->GetRasterSource();
  if (content_bounds.height() <= gpu_tile_size.height() || !raster_source ||
      !raster_source->GetDisplayItemList()) {
    return true;
  }
  const gfx::Rect recorded_bounds = raster_source->recorded_bounds();
  if (recorded_bounds.IsEmpty() || content_bounds.IsEmpty()) {
    return true;
  }
  const float scale_y =
      layer->raster_contents_scale().y() > 0.0f
          ? layer->raster_contents_scale().y()
          : (device_scale_factor > 0.0f ? device_scale_factor : 1.0f);
  const int strip_height_layer = std::max(
      1,
      base::saturated_cast<int>(std::round(gpu_tile_size.height() / scale_y)));
  const int strip_stride_layer = std::max(
      1, base::saturated_cast<int>(std::round(
             (gpu_tile_size.height() - 2 * PictureLayerTiling::kBorderTexels) /
             scale_y)));
  constexpr int kMaxOpsToAnalyze = 5;
  SkColor4f color = SkColors::kTransparent;
  int non_solid_strips = 0;
  for (int y = recorded_bounds.y(); y < recorded_bounds.bottom();
       y += strip_stride_layer) {
    const int h = std::min(strip_height_layer, recorded_bounds.bottom() - y);
    gfx::Rect strip_layer(recorded_bounds.x(), y, recorded_bounds.width(), h);
    if (!raster_source->PerformSolidColorAnalysis(strip_layer, &color,
                                                  kMaxOpsToAnalyze)) {
      ++non_solid_strips;
    }
  }
  const int recorded_content_height =
      base::saturated_cast<int>(std::ceil(recorded_bounds.height() * scale_y));
  return static_cast<int64_t>(recorded_content_height) <=
         static_cast<int64_t>(non_solid_strips) * gpu_tile_size.height();
}

gfx::Size CalculateDirectMergedTileSize(const gfx::Size& content_bounds,
                                        int alignment,
                                        int max_texture_size,
                                        const gfx::Size& max_tile_size) {
  if (max_texture_size <= 0 || alignment <= 0) {
    return gfx::Size();
  }
  const int min_size = std::min(alignment, max_texture_size);
  int tw =
      std::clamp(MathUtil::UncheckedRoundUp(content_bounds.width(), alignment),
                 min_size, max_texture_size);
  int th =
      std::clamp(MathUtil::UncheckedRoundUp(content_bounds.height(), alignment),
                 min_size, max_texture_size);
  if (!max_tile_size.IsEmpty()) {
    tw = std::min(tw, max_tile_size.width());
    th = std::min(th, max_tile_size.height());
  }
  return gfx::Size(tw, th);
}

DirectPictureQuadAppender::DirectPictureQuadAppender(
    PictureLayerImpl* layer,
    const DiscardableImageMap* discardable_image_map,
    bool nearest_neighbor,
    float max_contents_scale,
    const gfx::Rect& scaled_recorded_bounds,
    const viz::SharedQuadState* shared_quad_state,
    const gfx::Vector2d& quad_offset,
    viz::CompositorRenderPass* render_pass)
    : layer_(layer),
      discardable_image_map_(discardable_image_map),
      nearest_neighbor_(nearest_neighbor),
      max_contents_scale_(max_contents_scale),
      scaled_recorded_bounds_(scaled_recorded_bounds),
      shared_quad_state_(shared_quad_state),
      quad_offset_(quad_offset),
      render_pass_(render_pass) {}

DirectPictureQuadAppender::~DirectPictureQuadAppender() = default;

bool DirectPictureQuadAppender::AppendQuad(const gfx::Rect& tile_geometry_rect,
                                           const gfx::Rect& tile_visible_rect,
                                           bool quad_needs_blending,
                                           float image_scale_key) {
  const RasterSource* raster_source = layer_->GetRasterSource();
  if (!raster_source || !raster_source->HasRecordings() ||
      !raster_source->GetDisplayItemList()) {
    return false;
  }
  gfx::Rect picture_geometry_rect =
      SafeIntersectRects(tile_geometry_rect, scaled_recorded_bounds_);
  gfx::Rect picture_visible_rect =
      SafeIntersectRects(tile_visible_rect, scaled_recorded_bounds_);
  if (picture_visible_rect.IsEmpty() || picture_geometry_rect.IsEmpty()) {
    return true;
  }

  if (!has_cached_direct_picture_payload_ ||
      cached_direct_picture_scale_key_ != image_scale_key) {
    has_cached_direct_picture_payload_ = true;
    cached_direct_picture_scale_key_ = image_scale_key;
    cached_direct_image_animation_map_.clear();
    const WhichTree tree = layer_->layer_tree_impl()->IsPendingTree()
                               ? WhichTree::PENDING_TREE
                               : WhichTree::ACTIVE_TREE;
    if (TileManager* tile_manager = layer_->layer_tree_impl()->tile_manager()) {
      const TargetColorParams target_color_params =
          layer_->layer_tree_impl()->host_impl()->GetTargetColorParams(
              layer_->GetContentColorUsage());
      gfx::Rect visible_layer_query_rect =
          gfx::ScaleToEnclosingRect(shared_quad_state_->visible_quad_layer_rect,
                                    1.f / max_contents_scale_);
      visible_layer_query_rect.Intersect(raster_source->recorded_bounds());
      cached_direct_picture_payload_ =
          tile_manager->CreateDirectPictureImagePayload(
              layer_, visible_layer_query_rect, image_scale_key, tree,
              target_color_params, &cached_direct_image_animation_map_);
    } else {
      cached_direct_picture_payload_ =
          base::MakeRefCounted<viz::CobaltDirectPictureImagePayload>();
      if (discardable_image_map_) {
        if (const auto* controller =
                layer_->layer_tree_impl()->image_animation_controller()) {
          for (const auto& image_data :
               discardable_image_map_->animated_images_metadata()) {
            cached_direct_image_animation_map_[image_data.paint_image_id] =
                controller->GetFrameIndexForImage(image_data.paint_image_id,
                                                  tree);
          }
        }
      }
    }
  }

  gfx::Rect offset_picture_rect = picture_geometry_rect;
  offset_picture_rect.Offset(quad_offset_);
  gfx::Rect offset_picture_visible_rect = picture_visible_rect;
  offset_picture_visible_rect.Offset(quad_offset_);
  const gfx::Size texture_size = picture_geometry_rect.size();
  const gfx::RectF texture_rect((gfx::SizeF(texture_size)));

  auto* quad = render_pass_->CreateAndAppendDrawQuad<viz::PictureDrawQuad>();
  quad->SetNew(shared_quad_state_, offset_picture_rect,
               offset_picture_visible_rect, quad_needs_blending, texture_rect,
               texture_size, nearest_neighbor_, picture_geometry_rect,
               max_contents_scale_, cached_direct_image_animation_map_,
               raster_source->GetDisplayItemList(),
               layer_->GetRasterInducingScrollOffsets());
  quad->direct_picture_images = cached_direct_picture_payload_;
  layer_->ValidateQuadResources(quad);
  return true;
}

}  // namespace cc::cobalt
