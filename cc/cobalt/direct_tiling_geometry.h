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

#ifndef CC_COBALT_DIRECT_TILING_GEOMETRY_H_
#define CC_COBALT_DIRECT_TILING_GEOMETRY_H_

#include "base/memory/scoped_refptr.h"
#include "base/memory/stack_allocated.h"
#include "cc/cc_export.h"
#include "components/viz/common/quads/cobalt_direct_picture_payload.h"
#include "components/viz/common/quads/picture_draw_quad.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/geometry/size.h"
#include "ui/gfx/geometry/vector2d.h"

namespace viz {
class CompositorRenderPass;
class SharedQuadState;
}  // namespace viz

namespace cc {

class DiscardableImageMap;
class LayerImpl;
class LayerTreeImpl;
class MutatorHost;
class PictureLayerImpl;

namespace cobalt {

// Returns true if any non-root transform or effect ancestor of |layer| in
// |tree| has an active or potential animation (excluding will-change hints and
// twin-node deltas). When |finite_filter_host| is non-null, property nodes
// whose active keyframe models are exclusively infinite-iteration are skipped.
CC_EXPORT bool HasAnimatingPropertyTreeAncestor(
    const LayerImpl* layer,
    const LayerTreeImpl* tree,
    const MutatorHost* finite_filter_host = nullptr);

// Returns true if |layer| has an active or potential transform/effect
// animation, will-change transform hint, or an uninvalidated twin whose
// property-tree transform/effect changed.
CC_EXPORT bool IsLayerImplAnimated(const LayerImpl* layer);

// Computes the layer-space visible rect intersected with the projected
// viewport, layer bounds, and raster source recorded bounds.
CC_EXPORT gfx::Rect GetInitialVisibleLayerRect(const PictureLayerImpl* layer);

// Projects the viewport through the target end transform of any active
// transform animation on |layer|'s ancestor chain, clamped to a 1x-viewport
// outset around the current projected visible rect.
CC_EXPORT gfx::Rect GetAnimatedTargetVisibleRectInLayerSpace(
    const PictureLayerImpl* layer);

// Returns true when |layer|'s content bounds fit within a single horizontal
// strip and are dense enough (relative to solid-color strip analysis) that
// merging sub-viewport strips into one tile avoids unnecessary split textures.
CC_EXPORT bool CanMergeSubViewportStrips(const PictureLayerImpl* layer,
                                         const gfx::Size& base_tile_size,
                                         const gfx::Size& gpu_tile_size,
                                         float device_scale_factor,
                                         const gfx::Size& content_bounds);

// Computes the aligned, texture-limit-clamped single-tile size for a merged
// sub-viewport layer.
CC_EXPORT gfx::Size CalculateDirectMergedTileSize(
    const gfx::Size& content_bounds,
    int alignment,
    int max_texture_size,
    const gfx::Size& max_tile_size);

// Stack-allocated helper constructed lazily inside
// PictureLayerImpl::AppendQuads only when direct PictureDrawQuad mode is
// active. Caches the per-scale CobaltDirectPictureImagePayload across all tiles
// of a layer in one draw pass.
class CC_EXPORT DirectPictureQuadAppender {
  STACK_ALLOCATED();

 public:
  DirectPictureQuadAppender(PictureLayerImpl* layer,
                            const DiscardableImageMap* discardable_image_map,
                            bool nearest_neighbor,
                            float max_contents_scale,
                            const gfx::Rect& scaled_recorded_bounds,
                            const viz::SharedQuadState* shared_quad_state,
                            const gfx::Vector2d& quad_offset,
                            viz::CompositorRenderPass* render_pass);
  DirectPictureQuadAppender(const DirectPictureQuadAppender&) = delete;
  DirectPictureQuadAppender& operator=(const DirectPictureQuadAppender&) =
      delete;
  ~DirectPictureQuadAppender();

  bool AppendQuad(const gfx::Rect& tile_geometry_rect,
                  const gfx::Rect& tile_visible_rect,
                  bool quad_needs_blending,
                  float image_scale_key);

 private:
  PictureLayerImpl* const layer_;
  const DiscardableImageMap* const discardable_image_map_;
  const bool nearest_neighbor_;
  const float max_contents_scale_;
  const gfx::Rect scaled_recorded_bounds_;
  const viz::SharedQuadState* const shared_quad_state_;
  const gfx::Vector2d quad_offset_;
  viz::CompositorRenderPass* const render_pass_;

  scoped_refptr<const viz::CobaltDirectPictureImagePayload>
      cached_direct_picture_payload_;
  viz::PictureDrawQuad::ImageAnimationMap cached_direct_image_animation_map_;
  bool has_cached_direct_picture_payload_ = false;
  float cached_direct_picture_scale_key_ = 0.f;
};

}  // namespace cobalt
}  // namespace cc

#endif  // CC_COBALT_DIRECT_TILING_GEOMETRY_H_
