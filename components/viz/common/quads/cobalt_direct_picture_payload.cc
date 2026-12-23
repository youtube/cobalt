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

#include "components/viz/common/quads/cobalt_direct_picture_payload.h"

#include <iterator>
#include <list>
#include <unordered_map>
#include <utility>

#include "base/logging.h"
#include "base/metrics/histogram_functions.h"
#include "base/no_destructor.h"
#include "base/rand_util.h"
#include "base/synchronization/lock.h"
#include "base/thread_annotations.h"
#include "components/viz/common/quads/picture_draw_quad.h"

namespace viz {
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
  scoped_refptr<const CobaltDirectPictureImagePayload> direct_picture_images;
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
    bool did_evict = false;
    bool log_eviction = false;
    uint64_t evicted_id = 0;
    uint64_t id = 0;
    {
      base::AutoLock lock(lock_);
      id = next_id_++;
      if (order_.size() >= kCobaltMaxPendingPictureQuadPayloads) {
        evicted_id = order_.front();
        order_.pop_front();
        auto it = payloads_.find(evicted_id);
        if (it != payloads_.end()) {
          evicted = std::move(it->second.payload);
          payloads_.erase(it);
          did_evict = true;
          if (!logged_eviction_) {
            logged_eviction_ = true;
            log_eviction = true;
          }
        }
      }
      order_.push_back(id);
      payloads_.emplace(
          id, PendingEntry{std::move(payload), std::prev(order_.end())});
    }
    if (did_evict) {
      base::UmaHistogramBoolean("Cobalt.DirectPicture.PayloadEvicted", true);
      if (log_eviction) {
        LOG(WARNING)
            << "Evicting unconsumed in-process PictureDrawQuad payload "
            << evicted_id << " (limit " << kCobaltMaxPendingPictureQuadPayloads
            << ")";
      }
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
      payload = std::move(it->second.payload);
      order_.erase(it->second.order_it);
      payloads_.erase(it);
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
  struct PendingEntry {
    InProcessPictureQuadPayload payload;
    std::list<uint64_t>::iterator order_it;
  };

  friend class base::NoDestructor<InProcessPictureQuadRegistry>;

  InProcessPictureQuadRegistry() = default;
  ~InProcessPictureQuadRegistry() = default;

  base::Lock lock_;
  uint64_t next_id_ GUARDED_BY(lock_) = 1;
  bool logged_eviction_ GUARDED_BY(lock_) = false;
  std::list<uint64_t> order_ GUARDED_BY(lock_);
  std::unordered_map<uint64_t, PendingEntry> payloads_ GUARDED_BY(lock_);
};

}  // namespace

CobaltDirectPictureImagePayload::CobaltDirectPictureImagePayload() = default;
CobaltDirectPictureImagePayload::~CobaltDirectPictureImagePayload() = default;

uint64_t GetCobaltInProcessPictureQuadProcessNonce() {
  static const uint64_t kProcessNonce = []() {
    uint64_t nonce = base::RandUint64();
    return nonce != 0 ? nonce : 1u;
  }();
  return kProcessNonce;
}

uint64_t RegisterCobaltInProcessPictureQuadPayload(
    const PictureDrawQuad& quad) {
  return InProcessPictureQuadRegistry::GetInstance().Register(quad);
}

CobaltPictureQuadConsumeResult ConsumeCobaltInProcessPictureQuadPayload(
    uint64_t payload_id,
    uint64_t process_nonce,
    PictureDrawQuad* out_quad) {
  CobaltPictureQuadConsumeResult result =
      CobaltPictureQuadConsumeResult::kConsumed;
  if (process_nonce == 0 ||
      process_nonce != GetCobaltInProcessPictureQuadProcessNonce()) {
    result = CobaltPictureQuadConsumeResult::kInvalidNonce;
  } else if (!InProcessPictureQuadRegistry::GetInstance().Consume(payload_id,
                                                                  out_quad)) {
    result = CobaltPictureQuadConsumeResult::kMissingPayload;
  }
  base::UmaHistogramEnumeration("Cobalt.DirectPicture.PayloadConsumeResult",
                                result);
  return result;
}

}  // namespace viz
