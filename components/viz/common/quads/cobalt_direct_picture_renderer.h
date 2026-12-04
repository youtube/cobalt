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

#include "components/viz/common/viz_common_export.h"

class SkCanvas;

namespace viz {

class PictureDrawQuad;

// Replays a Cobalt direct-mode PictureDrawQuad onto |raster_canvas|, resolving
// GPU-uploaded images through CobaltInProcessImageRegistry and retaining every
// acquired ScopedInProcessImage until DisplayItemList::Raster() completes.
VIZ_COMMON_EXPORT void DrawCobaltDirectPictureQuad(const PictureDrawQuad* quad,
                                                   SkCanvas* raster_canvas);

}  // namespace viz

#endif  // COMPONENTS_VIZ_COMMON_QUADS_COBALT_DIRECT_PICTURE_RENDERER_H_
