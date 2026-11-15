// Copyright 2013 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "components/viz/common/quads/picture_draw_quad.h"

#include <utility>

#include "base/trace_event/traced_value.h"
#include "base/values.h"
#include "cc/base/math_util.h"
#include "components/viz/common/resources/platform_color.h"
#if BUILDFLAG(IS_COBALT)
#include "base/containers/circular_deque.h"
#include "base/containers/flat_map.h"
#include "base/no_destructor.h"
#include "base/synchronization/lock.h"
#endif

namespace viz {

#if BUILDFLAG(IS_COBALT)
namespace {

struct InProcessPictureQuadPayload {
  gfx::RectF tex_coord_rect;
  gfx::Size texture_size;
  bool nearest_neighbor = false;
  bool force_anti_aliasing_off = false;
  gfx::Rect content_rect;
  float contents_scale = 1.f;
  PictureDrawQuad::ImageAnimationMap image_animation_map;
  scoped_refptr<const cc::DisplayItemList> display_item_list;
  cc::ScrollOffsetMap raster_inducing_scroll_offsets;
  scoped_refptr<const PictureDrawQuad::DirectPictureImagePayload>
      direct_picture_images;
};

class InProcessPictureQuadRegistry {
 public:
  static InProcessPictureQuadRegistry& GetInstance() {
    static base::NoDestructor<InProcessPictureQuadRegistry> instance;
    return *instance;
  }

  uint64_t Register(const PictureDrawQuad& quad) {
    InProcessPictureQuadPayload payload;
    payload.tex_coord_rect = quad.tex_coord_rect;
    payload.texture_size = quad.texture_size;
    payload.nearest_neighbor = quad.nearest_neighbor;
    payload.force_anti_aliasing_off = quad.force_anti_aliasing_off;
    payload.content_rect = quad.content_rect;
    payload.contents_scale = quad.contents_scale;
    payload.image_animation_map = quad.image_animation_map;
    payload.display_item_list = quad.display_item_list;
    payload.raster_inducing_scroll_offsets =
        quad.raster_inducing_scroll_offsets;
    payload.direct_picture_images = quad.direct_picture_images;

    InProcessPictureQuadPayload evicted;
    uint64_t id = 0;
    {
      base::AutoLock lock(lock_);
      id = next_id_++;
      if (order_.size() >= kMaxPendingPayloads) {
        const uint64_t oldest_id = order_.front();
        order_.pop_front();
        auto it = payloads_.find(oldest_id);
        if (it != payloads_.end()) {
          evicted = std::move(it->second);
          payloads_.erase(it);
        }
      }
      order_.push_back(id);
      payloads_.emplace(id, std::move(payload));
    }
    return id;
  }

  bool Consume(uint64_t id, PictureDrawQuad* out_quad) {
    InProcessPictureQuadPayload payload;
    {
      base::AutoLock lock(lock_);
      auto it = payloads_.find(id);
      if (it == payloads_.end()) {
        return false;
      }
      payload = std::move(it->second);
      payloads_.erase(it);
      while (!order_.empty() && !payloads_.contains(order_.front())) {
        order_.pop_front();
      }
    }
    out_quad->tex_coord_rect = payload.tex_coord_rect;
    out_quad->texture_size = payload.texture_size;
    out_quad->nearest_neighbor = payload.nearest_neighbor;
    out_quad->force_anti_aliasing_off = payload.force_anti_aliasing_off;
    out_quad->content_rect = payload.content_rect;
    out_quad->contents_scale = payload.contents_scale;
    out_quad->image_animation_map = std::move(payload.image_animation_map);
    out_quad->display_item_list = std::move(payload.display_item_list);
    out_quad->raster_inducing_scroll_offsets =
        std::move(payload.raster_inducing_scroll_offsets);
    out_quad->direct_picture_images = std::move(payload.direct_picture_images);
    return true;
  }

 private:
  static constexpr size_t kMaxPendingPayloads = 512;

  base::Lock lock_;
  uint64_t next_id_ GUARDED_BY(lock_) = 1;
  base::circular_deque<uint64_t> order_ GUARDED_BY(lock_);
  base::flat_map<uint64_t, InProcessPictureQuadPayload> payloads_
      GUARDED_BY(lock_);
};

}  // namespace

PictureDrawQuad::DirectPictureImagePayload::DirectPictureImagePayload() =
    default;
PictureDrawQuad::DirectPictureImagePayload::~DirectPictureImagePayload() =
    default;

// static
uint64_t PictureDrawQuad::RegisterInProcessQuadPayload(
    const PictureDrawQuad& quad) {
  return InProcessPictureQuadRegistry::GetInstance().Register(quad);
}

// static
bool PictureDrawQuad::ConsumeInProcessQuadPayload(uint64_t payload_id,
                                                  PictureDrawQuad* out_quad) {
  return InProcessPictureQuadRegistry::GetInstance().Consume(payload_id,
                                                             out_quad);
}
#endif  // BUILDFLAG(IS_COBALT)

PictureDrawQuad::PictureDrawQuad() = default;

PictureDrawQuad::PictureDrawQuad(const PictureDrawQuad& other) = default;

PictureDrawQuad::~PictureDrawQuad() = default;

void PictureDrawQuad::SetNew(
    const SharedQuadState* shared_quad_state,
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
    cc::ScrollOffsetMap raster_inducing_scrolls) {
  ContentDrawQuadBase::SetNew(shared_quad_state,
                              DrawQuad::Material::kPictureContent, rect,
                              visible_rect, needs_blending, tex_coord_rect,
                              texture_size, nearest_neighbor, false);
  content_rect = content;
  contents_scale = scale;
  image_animation_map = std::move(animation_map);
  display_item_list = std::move(display_items);
  raster_inducing_scroll_offsets = std::move(raster_inducing_scrolls);
#if BUILDFLAG(IS_COBALT)
  direct_picture_images.reset();
#endif
}

const PictureDrawQuad* PictureDrawQuad::MaterialCast(const DrawQuad* quad) {
  CHECK_EQ(quad->material, DrawQuad::Material::kPictureContent);
  return static_cast<const PictureDrawQuad*>(quad);
}

void PictureDrawQuad::ExtendValue(base::trace_event::TracedValue* value) const {
  ContentDrawQuadBase::ExtendValue(value);
  cc::MathUtil::AddToTracedValue("content_rect", content_rect, value);
  value->SetDouble("contents_scale", contents_scale);
  // TODO(piman): display_item_list?
}

}  // namespace viz
