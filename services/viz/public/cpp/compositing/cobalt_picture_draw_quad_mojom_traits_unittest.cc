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

#include <algorithm>
#include <cstdint>
#include <memory>
#include <vector>

#include "base/compiler_specific.h"
#include "base/containers/span.h"
#include "base/memory/scoped_refptr.h"
#include "base/test/metrics/histogram_tester.h"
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

  base::HistogramTester histogram_tester;
  PictureDrawQuad output_quad;
  EXPECT_EQ(CobaltPictureQuadConsumeResult::kInvalidNonce,
            ConsumeCobaltInProcessPictureQuadPayload(
                payload_id, /*process_nonce=*/0u, &output_quad));
  EXPECT_EQ(CobaltPictureQuadConsumeResult::kInvalidNonce,
            ConsumeCobaltInProcessPictureQuadPayload(
                payload_id, valid_nonce ^ 1u, &output_quad));
  EXPECT_EQ(nullptr, output_quad.display_item_list.get());

  // Valid process nonce still consumes the untouched payload cleanly.
  EXPECT_EQ(CobaltPictureQuadConsumeResult::kConsumed,
            ConsumeCobaltInProcessPictureQuadPayload(payload_id, valid_nonce,
                                                     &output_quad));
  EXPECT_EQ(display_list.get(), output_quad.display_item_list.get());

  // A second consume must fail so consumed payloads cannot leak until eviction.
  EXPECT_EQ(CobaltPictureQuadConsumeResult::kMissingPayload,
            ConsumeCobaltInProcessPictureQuadPayload(payload_id, valid_nonce,
                                                     &output_quad));
  histogram_tester.ExpectBucketCount(
      "Cobalt.DirectPicture.PayloadConsumeResult",
      CobaltPictureQuadConsumeResult::kInvalidNonce, 2);
  histogram_tester.ExpectBucketCount(
      "Cobalt.DirectPicture.PayloadConsumeResult",
      CobaltPictureQuadConsumeResult::kConsumed, 1);
  histogram_tester.ExpectBucketCount(
      "Cobalt.DirectPicture.PayloadConsumeResult",
      CobaltPictureQuadConsumeResult::kMissingPayload, 1);
}

// Covers the user journey where two frame sinks submit direct-mode
// PictureDrawQuads concurrently and one sink's frame is consumed after more
// than kCobaltMaxPendingPictureQuadPayloads subsequent quads have been
// registered and consumed: the older live payload must remain consumable
// instead of being prematurely evicted, while genuinely unconsumed orphan
// payloads remain bounded at kCobaltMaxPendingPictureQuadPayloads entries.
TEST(PictureDrawQuadMojomTraitsTest,
     OutOfOrderConsumptionPreservesLivePayloadAndBoundsUnconsumedOrphans) {
  SharedQuadState sqs;
  auto display_list = base::MakeRefCounted<cc::DisplayItemList>();
  display_list->StartPaint();
  display_list->EndPaintOfUnpaired(gfx::Rect(0, 0, 64, 64));
  display_list->Finalize();

  PictureDrawQuad input_quad;
  input_quad.SetNew(&sqs, gfx::Rect(0, 0, 64, 64), gfx::Rect(0, 0, 64, 64),
                    /*needs_blending=*/false, gfx::RectF(0.f, 0.f, 64.f, 64.f),
                    gfx::Size(64, 64), /*nearest_neighbor=*/false,
                    gfx::Rect(0, 0, 64, 64), /*scale=*/1.f,
                    PictureDrawQuad::ImageAnimationMap(), display_list,
                    cc::ScrollOffsetMap());

  const uint64_t valid_nonce = GetCobaltInProcessPictureQuadProcessNonce();
  const uint64_t live_id =
      RegisterCobaltInProcessPictureQuadPayload(input_quad);

  // Register and immediately consume more than
  // kCobaltMaxPendingPictureQuadPayloads subsequent payloads out of order with
  // respect to |live_id|.
  const size_t transient_count = kCobaltMaxPendingPictureQuadPayloads + 64u;
  for (size_t i = 0; i < transient_count; ++i) {
    const uint64_t transient_id =
        RegisterCobaltInProcessPictureQuadPayload(input_quad);
    PictureDrawQuad consumed_quad;
    ASSERT_EQ(CobaltPictureQuadConsumeResult::kConsumed,
              ConsumeCobaltInProcessPictureQuadPayload(
                  transient_id, valid_nonce, &consumed_quad));
  }

  // |live_id| must still be present and consumable.
  PictureDrawQuad live_out_quad;
  ASSERT_EQ(CobaltPictureQuadConsumeResult::kConsumed,
            ConsumeCobaltInProcessPictureQuadPayload(live_id, valid_nonce,
                                                     &live_out_quad));
  EXPECT_EQ(display_list.get(), live_out_quad.display_item_list.get());

  // Verify genuinely unconsumed entries still evict the oldest entry past the
  // cap and record an eviction sample, then drain remaining entries cleanly.
  base::HistogramTester histogram_tester;
  std::vector<uint64_t> orphan_ids;
  orphan_ids.reserve(kCobaltMaxPendingPictureQuadPayloads + 1u);
  for (size_t i = 0; i < kCobaltMaxPendingPictureQuadPayloads + 1u; ++i) {
    orphan_ids.push_back(RegisterCobaltInProcessPictureQuadPayload(input_quad));
  }
  histogram_tester.ExpectUniqueSample("Cobalt.DirectPicture.PayloadEvicted",
                                      true, 1);
  PictureDrawQuad orphan_out_quad;
  EXPECT_EQ(CobaltPictureQuadConsumeResult::kMissingPayload,
            ConsumeCobaltInProcessPictureQuadPayload(
                orphan_ids.front(), valid_nonce, &orphan_out_quad));
  for (size_t i = 1; i < orphan_ids.size(); ++i) {
    EXPECT_EQ(CobaltPictureQuadConsumeResult::kConsumed,
              ConsumeCobaltInProcessPictureQuadPayload(
                  orphan_ids[i], valid_nonce, &orphan_out_quad));
  }
}

// Verifies that when an in-process PictureDrawQuad payload is evicted before
// deserialization, Mojom Read() degrades per-quad with safely initialized
// geometry fields (including contents_scale) and an empty non-null
// direct_picture_images attachment instead of failing the whole
// CompositorFrame, while a mismatched process nonce still fails Read().
TEST(PictureDrawQuadMojomTraitsTest,
     MissingPayloadDegradesPerQuadAndBadNonceFailsDeserialization) {
  auto make_pass_with_quad = []() {
    auto pass = CompositorRenderPass::Create();
    pass->SetNew(CompositorRenderPassId{9}, gfx::Rect(0, 0, 100, 100),
                 gfx::Rect(0, 0, 100, 100), gfx::Transform());
    SharedQuadState* sqs = pass->CreateAndAppendSharedQuadState();
    auto display_list = base::MakeRefCounted<cc::DisplayItemList>();
    display_list->StartPaint();
    display_list->EndPaintOfUnpaired(gfx::Rect(0, 0, 100, 100));
    display_list->Finalize();
    PictureDrawQuad* quad = pass->CreateAndAppendDrawQuad<PictureDrawQuad>();
    quad->SetNew(sqs, gfx::Rect(0, 0, 100, 100), gfx::Rect(0, 0, 100, 100),
                 /*needs_blending=*/false, gfx::RectF(0.f, 0.f, 100.f, 100.f),
                 gfx::Size(100, 100), /*nearest_neighbor=*/true,
                 gfx::Rect(0, 0, 100, 100), /*scale=*/2.f,
                 PictureDrawQuad::ImageAnimationMap(), display_list,
                 cc::ScrollOffsetMap());
    quad->direct_picture_images =
        base::MakeRefCounted<CobaltDirectPictureImagePayload>();
    return pass;
  };

  auto input = make_pass_with_quad();
  mojo::Message message =
      mojom::CompositorRenderPass::SerializeAsMessage(&input);
  mojo::ScopedMessageHandle handle = message.TakeMojoMessage();
  message = mojo::Message::CreateFromMessageHandle(&handle);
  ASSERT_FALSE(message.IsNull());

  // Evict the serialized payload by filling the cap, then drain orphans.
  SharedQuadState sqs;
  PictureDrawQuad dummy;
  dummy.SetNew(
      &sqs, gfx::Rect(0, 0, 1, 1), gfx::Rect(0, 0, 1, 1),
      /*needs_blending=*/false, gfx::RectF(0.f, 0.f, 1.f, 1.f), gfx::Size(1, 1),
      /*nearest_neighbor=*/false, gfx::Rect(0, 0, 1, 1), /*scale=*/1.f,
      PictureDrawQuad::ImageAnimationMap(), nullptr, cc::ScrollOffsetMap());
  std::vector<uint64_t> filler_ids;
  filler_ids.reserve(kCobaltMaxPendingPictureQuadPayloads);
  for (size_t i = 0; i < kCobaltMaxPendingPictureQuadPayloads; ++i) {
    filler_ids.push_back(RegisterCobaltInProcessPictureQuadPayload(dummy));
  }
  const uint64_t valid_nonce = GetCobaltInProcessPictureQuadProcessNonce();
  PictureDrawQuad drained;
  for (uint64_t id : filler_ids) {
    ConsumeCobaltInProcessPictureQuadPayload(id, valid_nonce, &drained);
  }

  base::HistogramTester histogram_tester;
  std::unique_ptr<CompositorRenderPass> output;
  ASSERT_TRUE(mojom::CompositorRenderPass::DeserializeFromMessage(
      std::move(message), &output));
  ASSERT_EQ(1u, output->quad_list.size());
  const PictureDrawQuad* out_quad =
      PictureDrawQuad::MaterialCast(output->quad_list.front());
  EXPECT_EQ(nullptr, out_quad->display_item_list.get());
  ASSERT_NE(nullptr, out_quad->direct_picture_images.get());
  EXPECT_TRUE(out_quad->direct_picture_images->image_bindings.empty());
  EXPECT_TRUE(out_quad->direct_picture_images->skipped_images.empty());
  EXPECT_EQ(gfx::RectF(), out_quad->tex_coord_rect);
  EXPECT_EQ(gfx::Size(), out_quad->texture_size);
  EXPECT_EQ(gfx::Rect(), out_quad->content_rect);
  EXPECT_FLOAT_EQ(1.f, out_quad->contents_scale);
  EXPECT_FALSE(out_quad->nearest_neighbor);
  EXPECT_FALSE(out_quad->force_anti_aliasing_off);
  histogram_tester.ExpectUniqueSample(
      "Cobalt.DirectPicture.PayloadConsumeResult",
      CobaltPictureQuadConsumeResult::kMissingPayload, 1);

  // Confirm a bad nonce still rejects deserialization at StructTraits::Read()
  // and leaves the valid local payload intact.
  const uint64_t prev_id = RegisterCobaltInProcessPictureQuadPayload(dummy);
  ASSERT_EQ(
      CobaltPictureQuadConsumeResult::kConsumed,
      ConsumeCobaltInProcessPictureQuadPayload(prev_id, valid_nonce, &drained));
  auto bad_nonce_input = make_pass_with_quad();
  mojo::Message bad_message =
      mojom::CompositorRenderPass::SerializeAsMessage(&bad_nonce_input);
  mojo::ScopedMessageHandle bad_handle = bad_message.TakeMojoMessage();
  bad_message = mojo::Message::CreateFromMessageHandle(&bad_handle);
  ASSERT_FALSE(bad_message.IsNull());
  auto nonce_bytes = base::as_bytes(base::span_from_ref(valid_nonce));
  auto bad_span = base::as_writable_bytes(UNSAFE_TODO(base::span(
      bad_message.mutable_payload(), bad_message.payload_num_bytes())));
  auto match = std::search(bad_span.begin(), bad_span.end(),
                           nonce_bytes.begin(), nonce_bytes.end());
  ASSERT_NE(match, bad_span.end());
  *match ^= uint8_t{1};
  std::unique_ptr<CompositorRenderPass> bad_output;
  EXPECT_FALSE(mojom::CompositorRenderPass::DeserializeFromMessage(
      std::move(bad_message), &bad_output));

  // Verify the rejected bad-nonce attempt left the local entry intact and
  // drain it so the global registry stays empty for subsequent tests.
  EXPECT_EQ(CobaltPictureQuadConsumeResult::kConsumed,
            ConsumeCobaltInProcessPictureQuadPayload(prev_id + 1u, valid_nonce,
                                                     &drained));
}

}  // namespace viz
