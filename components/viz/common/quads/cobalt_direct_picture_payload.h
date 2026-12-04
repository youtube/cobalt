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

#ifndef COMPONENTS_VIZ_COMMON_QUADS_COBALT_DIRECT_PICTURE_PAYLOAD_H_
#define COMPONENTS_VIZ_COMMON_QUADS_COBALT_DIRECT_PICTURE_PAYLOAD_H_

#include <cstdint>

#include "base/containers/flat_map.h"
#include "base/memory/ref_counted.h"
#include "cc/paint/image_id.h"
#include "cc/paint/image_transfer_cache_entry.h"
#include "cc/paint/paint_flags.h"
#include "cc/paint/paint_image.h"
#include "components/viz/common/viz_common_export.h"
#include "third_party/skia/include/core/SkSize.h"

namespace viz {

class PictureDrawQuad;

struct CobaltDirectPictureImageBinding {
  uint32_t transfer_cache_id = cc::kInvalidImageTransferCacheEntryId;
  SkSize scale_adjustment = SkSize::Make(1.f, 1.f);
  cc::PaintFlags::FilterQuality filter_quality =
      cc::PaintFlags::FilterQuality::kLow;
};

struct VIZ_COMMON_EXPORT CobaltDirectPictureImagePayload
    : public base::RefCountedThreadSafe<CobaltDirectPictureImagePayload> {
  CobaltDirectPictureImagePayload();

  base::flat_map<cc::PaintImage::Id, CobaltDirectPictureImageBinding>
      image_bindings;
  cc::PaintImageIdFlatSet skipped_images;

 private:
  friend class base::RefCountedThreadSafe<CobaltDirectPictureImagePayload>;
  ~CobaltDirectPictureImagePayload();
};

// Returns a non-zero process-local nonce paired with in-process PictureDrawQuad
// payload IDs so accidental cross-process delivery is rejected cleanly.
VIZ_COMMON_EXPORT uint64_t GetCobaltInProcessPictureQuadProcessNonce();

// Registers |quad|'s immutable display list and image bindings in a
// process-local registry for zero-copy in-process Mojo handoff to Viz.
VIZ_COMMON_EXPORT uint64_t
RegisterCobaltInProcessPictureQuadPayload(const PictureDrawQuad& quad);

// Consumes |payload_id| into |out_quad| if |process_nonce| matches the local
// process nonce and the payload is still present.
VIZ_COMMON_EXPORT bool ConsumeCobaltInProcessPictureQuadPayload(
    uint64_t payload_id,
    uint64_t process_nonce,
    PictureDrawQuad* out_quad);

}  // namespace viz

#endif  // COMPONENTS_VIZ_COMMON_QUADS_COBALT_DIRECT_PICTURE_PAYLOAD_H_
