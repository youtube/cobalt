// Copyright 2013 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef COMPONENTS_VIZ_COMMON_QUADS_PICTURE_DRAW_QUAD_H_
#define COMPONENTS_VIZ_COMMON_QUADS_PICTURE_DRAW_QUAD_H_

#include "base/containers/flat_map.h"
#include "base/memory/ref_counted.h"
#include "build/build_config.h"
#include "cc/paint/display_item_list.h"
#include "cc/paint/paint_image.h"
#include "cc/paint/scroll_offset_map.h"
#include "components/viz/common/quads/content_draw_quad_base.h"
#include "components/viz/common/viz_common_export.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/geometry/rect_f.h"
#include "ui/gfx/geometry/size.h"

#if BUILDFLAG(IS_COBALT)
#include <cstdint>

#include "cc/paint/image_transfer_cache_entry.h"
#include "cc/paint/paint_flags.h"
#include "third_party/skia/include/core/SkSize.h"
#endif

namespace viz {

// Used for on-demand tile rasterization.
class VIZ_COMMON_EXPORT PictureDrawQuad : public ContentDrawQuadBase {
 public:
  static constexpr Material kMaterial = Material::kPictureContent;

  PictureDrawQuad();
  PictureDrawQuad(const PictureDrawQuad& other);
  ~PictureDrawQuad() override;

  using ImageAnimationMap = base::flat_map<cc::PaintImage::Id, size_t>;
  void SetNew(const SharedQuadState* shared_quad_state,
              const gfx::Rect& rect,
              const gfx::Rect& visible_rect,
              bool needs_blending,
              const gfx::RectF& tex_coord_rect,
              const gfx::Size& texture_size,
              bool nearest_neighbor,
              const gfx::Rect& content,
              float scale,
              ImageAnimationMap animation_map,
              scoped_refptr<const cc::DisplayItemList> display_items,
              cc::ScrollOffsetMap raster_inducing_scroll_offsets);

  gfx::Rect content_rect;
  float contents_scale;
  ImageAnimationMap image_animation_map;
  scoped_refptr<const cc::DisplayItemList> display_item_list;
  cc::ScrollOffsetMap raster_inducing_scroll_offsets;

#if BUILDFLAG(IS_COBALT)
  struct DirectPictureImageBinding {
    uint32_t transfer_cache_id = cc::kInvalidImageTransferCacheEntryId;
    SkSize scale_adjustment = SkSize::Make(1.f, 1.f);
    cc::PaintFlags::FilterQuality filter_quality =
        cc::PaintFlags::FilterQuality::kLow;
  };

  struct VIZ_COMMON_EXPORT DirectPictureImagePayload
      : public base::RefCountedThreadSafe<DirectPictureImagePayload> {
    DirectPictureImagePayload();

    base::flat_map<cc::PaintImage::Id, DirectPictureImageBinding>
        image_bindings;
    cc::PaintImageIdFlatSet skipped_images;

   private:
    friend class base::RefCountedThreadSafe<DirectPictureImagePayload>;
    ~DirectPictureImagePayload();
  };

  scoped_refptr<const DirectPictureImagePayload> direct_picture_images;

  static uint64_t RegisterInProcessQuadPayload(const PictureDrawQuad& quad);
  static bool ConsumeInProcessQuadPayload(uint64_t payload_id,
                                          PictureDrawQuad* out_quad);
#endif

  static const PictureDrawQuad* MaterialCast(const DrawQuad* quad);

 private:
  void ExtendValue(base::trace_event::TracedValue* value) const override;
};

}  // namespace viz

#endif  // COMPONENTS_VIZ_COMMON_QUADS_PICTURE_DRAW_QUAD_H_
