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

#include <memory>

#include "base/memory/scoped_refptr.h"
#include "build/build_config.h"
#include "cc/paint/display_item_list.h"
#include "cc/paint/paint_flags.h"
#include "cc/paint/scroll_offset_map.h"
#include "components/viz/common/quads/cobalt_direct_picture_payload.h"
#include "components/viz/common/quads/compositor_render_pass.h"
#include "components/viz/common/quads/picture_draw_quad.h"
#include "components/viz/common/quads/shared_quad_state.h"
#include "mojo/public/cpp/test_support/test_utils.h"
#include "services/viz/public/cpp/compositing/compositor_render_pass_mojom_traits.h"
#include "services/viz/public/mojom/compositing/compositor_render_pass.mojom.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "third_party/skia/include/core/SkSize.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/geometry/rect_f.h"
#include "ui/gfx/geometry/size.h"
#include "ui/gfx/geometry/transform.h"

namespace viz {

#if BUILDFLAG(IS_COBALT)
// Verifies that when a static TV UI shelf renders directly via PictureDrawQuad
// without allocating intermediate tile textures, submitting a CompositorFrame
// over in-process Mojo preserves the immutable DisplayItemList, geometry, and
// GPU transfer-cache image bindings cleanly on the Viz side.
TEST(PictureDrawQuadMojomTraitsTest, PictureDrawQuadInProcessRoundTrip) {
  auto input = CompositorRenderPass::Create();
  input->SetNew(CompositorRenderPassId{7}, gfx::Rect(0, 0, 1920, 1080),
                gfx::Rect(0, 0, 1920, 1080), gfx::Transform());

  SharedQuadState* sqs = input->CreateAndAppendSharedQuadState();
  auto display_list = base::MakeRefCounted<cc::DisplayItemList>();
  display_list->StartPaint();
  display_list->EndPaintOfUnpaired(gfx::Rect(0, 0, 1920, 320));
  display_list->Finalize();

  auto image_payload = base::MakeRefCounted<CobaltDirectPictureImagePayload>();
  CobaltDirectPictureImageBinding binding;
  binding.transfer_cache_id = 42u;
  binding.scale_adjustment = SkSize::Make(0.5f, 0.5f);
  binding.filter_quality = cc::PaintFlags::FilterQuality::kMedium;
  image_payload->image_bindings.emplace(11, binding);
  image_payload->skipped_images.insert(22);

  const gfx::Rect quad_rect(0, 120, 1920, 320);
  const gfx::Rect visible_rect(0, 120, 1920, 300);
  const gfx::RectF tex_coord_rect(0.f, 0.f, 1920.f, 320.f);
  const gfx::Size texture_size(1920, 320);
  const gfx::Rect content_rect(0, 0, 1920, 320);

  PictureDrawQuad* picture_quad =
      input->CreateAndAppendDrawQuad<PictureDrawQuad>();
  picture_quad->SetNew(sqs, quad_rect, visible_rect, /*needs_blending=*/true,
                       tex_coord_rect, texture_size,
                       /*nearest_neighbor=*/false, content_rect,
                       /*scale=*/1.5f, PictureDrawQuad::ImageAnimationMap(),
                       display_list, cc::ScrollOffsetMap());
  picture_quad->direct_picture_images = image_payload;

  std::unique_ptr<CompositorRenderPass> output;
  ASSERT_TRUE(mojo::test::SerializeAndDeserialize<mojom::CompositorRenderPass>(
      input, output));

  ASSERT_EQ(1u, output->quad_list.size());
  const PictureDrawQuad* out_quad =
      PictureDrawQuad::MaterialCast(output->quad_list.front());
  EXPECT_EQ(quad_rect, out_quad->rect);
  EXPECT_EQ(visible_rect, out_quad->visible_rect);
  EXPECT_EQ(tex_coord_rect, out_quad->tex_coord_rect);
  EXPECT_EQ(texture_size, out_quad->texture_size);
  EXPECT_EQ(content_rect, out_quad->content_rect);
  EXPECT_FLOAT_EQ(1.5f, out_quad->contents_scale);
  EXPECT_EQ(display_list.get(), out_quad->display_item_list.get());
  ASSERT_NE(nullptr, out_quad->direct_picture_images.get());
  ASSERT_EQ(1u, out_quad->direct_picture_images->image_bindings.size());
  EXPECT_EQ(
      42u,
      out_quad->direct_picture_images->image_bindings.at(11).transfer_cache_id);
  EXPECT_TRUE(out_quad->direct_picture_images->skipped_images.contains(22));
}

// Verifies that an in-process PictureDrawQuad payload registered in one process
// cannot be consumed when deserialized with a mismatched or zero process nonce,
// and that the rejected attempt leaves the valid local payload intact.
TEST(PictureDrawQuadMojomTraitsTest, RejectsMismatchedProcessNonce) {
  SharedQuadState sqs;
  auto display_list = base::MakeRefCounted<cc::DisplayItemList>();
  display_list->StartPaint();
  display_list->EndPaintOfUnpaired(gfx::Rect(0, 0, 100, 100));
  display_list->Finalize();

  PictureDrawQuad input_quad;
  input_quad.SetNew(&sqs, gfx::Rect(0, 0, 100, 100), gfx::Rect(0, 0, 100, 100),
                    /*needs_blending=*/false,
                    gfx::RectF(0.f, 0.f, 100.f, 100.f), gfx::Size(100, 100),
                    /*nearest_neighbor=*/false, gfx::Rect(0, 0, 100, 100),
                    /*scale=*/1.f, PictureDrawQuad::ImageAnimationMap(),
                    display_list, cc::ScrollOffsetMap());

  const uint64_t payload_id =
      RegisterCobaltInProcessPictureQuadPayload(input_quad);
  const uint64_t valid_nonce = GetCobaltInProcessPictureQuadProcessNonce();
  ASSERT_NE(0u, valid_nonce);

  PictureDrawQuad output_quad;
  EXPECT_FALSE(ConsumeCobaltInProcessPictureQuadPayload(
      payload_id, /*process_nonce=*/0u, &output_quad));
  EXPECT_FALSE(ConsumeCobaltInProcessPictureQuadPayload(
      payload_id, valid_nonce ^ 1u, &output_quad));
  EXPECT_EQ(nullptr, output_quad.display_item_list.get());

  // Valid process nonce still consumes the untouched payload cleanly.
  EXPECT_TRUE(ConsumeCobaltInProcessPictureQuadPayload(payload_id, valid_nonce,
                                                       &output_quad));
  EXPECT_EQ(display_list.get(), output_quad.display_item_list.get());
}
#endif  // BUILDFLAG(IS_COBALT)

}  // namespace viz
