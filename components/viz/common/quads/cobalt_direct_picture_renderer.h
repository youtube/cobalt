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

#ifndef COMPONENTS_VIZ_COMMON_QUADS_COBALT_DIRECT_PICTURE_RENDERER_H_
#define COMPONENTS_VIZ_COMMON_QUADS_COBALT_DIRECT_PICTURE_RENDERER_H_

#include <memory>

#include "components/viz/common/viz_common_export.h"

class SkCanvas;

namespace viz {

class PictureDrawQuad;

// Move-only holder for ScopedInProcessImage handles acquired while replaying
// Cobalt direct-mode PictureDrawQuads into a deferred canvas (such as a
// GrDeferredDisplayListRecorder). Keeping this alive until after the recorded
// display list is destroyed or played back on the GPU thread prevents the
// display list from dropping the final Ganesh texture reference on the Viz
// compositor thread if ServiceTransferCache concurrently evicts the entry.
class VIZ_COMMON_EXPORT CobaltDirectPictureRetainedImages {
 public:
  CobaltDirectPictureRetainedImages();
  CobaltDirectPictureRetainedImages(CobaltDirectPictureRetainedImages&&);
  CobaltDirectPictureRetainedImages& operator=(
      CobaltDirectPictureRetainedImages&&);
  ~CobaltDirectPictureRetainedImages();

  bool empty() const;
  void Append(CobaltDirectPictureRetainedImages other);
  void Clear();

 private:
  friend VIZ_COMMON_EXPORT void DrawCobaltDirectPictureQuad(
      const PictureDrawQuad* quad,
      SkCanvas* raster_canvas,
      CobaltDirectPictureRetainedImages* out_retained_images);

  struct Storage;
  std::unique_ptr<Storage> storage_;
};

// Replays a Cobalt direct-mode PictureDrawQuad onto |raster_canvas|, resolving
// GPU-uploaded images through CobaltInProcessImageRegistry and retaining every
// acquired ScopedInProcessImage until DisplayItemList::Raster() completes (or
// transferring ownership into |out_retained_images| when provided so callers
// recording into a deferred display list can extend retention across playback
// or teardown).
VIZ_COMMON_EXPORT void DrawCobaltDirectPictureQuad(
    const PictureDrawQuad* quad,
    SkCanvas* raster_canvas,
    CobaltDirectPictureRetainedImages* out_retained_images = nullptr);

}  // namespace viz

#endif  // COMPONENTS_VIZ_COMMON_QUADS_COBALT_DIRECT_PICTURE_RENDERER_H_
