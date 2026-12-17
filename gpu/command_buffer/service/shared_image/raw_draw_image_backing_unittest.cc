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

#include "gpu/command_buffer/service/shared_image/raw_draw_image_backing.h"

#include <memory>
#include <optional>
#include <utility>

#include "base/functional/bind.h"
#include "build/build_config.h"
#include "cc/paint/paint_op.h"
#include "cc/paint/paint_op_buffer.h"
#include "components/viz/common/resources/shared_image_format.h"
#include "gpu/command_buffer/common/mailbox.h"
#include "gpu/command_buffer/common/shared_image_usage.h"
#include "gpu/command_buffer/service/memory_tracking.h"
#include "gpu/command_buffer/service/shared_context_state.h"
#include "gpu/command_buffer/service/shared_image/shared_image_manager.h"
#include "gpu/command_buffer/service/shared_image/shared_image_representation.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "third_party/skia/include/core/SkAlphaType.h"
#include "third_party/skia/include/core/SkBlendMode.h"
#include "third_party/skia/include/core/SkColor.h"
#include "third_party/skia/include/core/SkRect.h"
#include "third_party/skia/include/core/SkSurfaceProps.h"
#include "third_party/skia/include/gpu/ganesh/GrTypes.h"
#include "ui/gfx/color_space.h"
#include "ui/gfx/geometry/size.h"

namespace gpu {
namespace {

constexpr SharedImageUsageSet kRawDrawUsage =
    SHARED_IMAGE_USAGE_DISPLAY_READ | SHARED_IMAGE_USAGE_RASTER_WRITE |
    SHARED_IMAGE_USAGE_OOP_RASTERIZATION | SHARED_IMAGE_USAGE_RAW_DRAW;

std::unique_ptr<RawDrawImageBacking> CreateBacking(const Mailbox& mailbox) {
  return std::make_unique<RawDrawImageBacking>(
      mailbox, viz::SinglePlaneFormat::kRGBA_8888, gfx::Size(64, 64),
      gfx::ColorSpace::CreateSRGB(), kTopLeft_GrSurfaceOrigin,
      kPremul_SkAlphaType, kRawDrawUsage, "TestRawDraw");
}

#if BUILDFLAG(IS_COBALT)
TEST(RawDrawImageBackingTest, NeedsBackdropIsolationRespectsSaveLayerDepth) {
  cc::PaintOpBuffer empty;
  EXPECT_FALSE(RawDrawImageBacking::NeedsBackdropIsolation(empty));

  cc::PaintOpBuffer src_over;
  cc::PaintFlags flags;
  flags.setBlendMode(SkBlendMode::kSrcOver);
  src_over.push<cc::DrawRectOp>(SkRect::MakeWH(10, 10), flags);
  src_over.push<cc::SaveLayerAlphaOp>(0.5f);
  src_over.push<cc::DrawRectOp>(SkRect::MakeWH(5, 5), flags);
  src_over.push<cc::RestoreOp>();
  EXPECT_FALSE(RawDrawImageBacking::NeedsBackdropIsolation(src_over));

  // Non-SrcOver inside an isolating SaveLayer does not read the outer backdrop.
  cc::PaintOpBuffer isolated_mask;
  cc::PaintFlags dst_in;
  dst_in.setBlendMode(SkBlendMode::kDstIn);
  isolated_mask.push<cc::SaveLayerOp>(flags);
  isolated_mask.push<cc::DrawRectOp>(SkRect::MakeWH(10, 10), dst_in);
  isolated_mask.push<cc::RestoreOp>();
  EXPECT_FALSE(RawDrawImageBacking::NeedsBackdropIsolation(isolated_mask));

  // Top-level Save does not isolate; subsequent kMultiply reads backdrop.
  cc::PaintOpBuffer multiply;
  cc::PaintFlags mult_flags;
  mult_flags.setBlendMode(SkBlendMode::kMultiply);
  multiply.push<cc::SaveOp>();
  multiply.push<cc::DrawRectOp>(SkRect::MakeWH(10, 10), mult_flags);
  multiply.push<cc::RestoreOp>();
  EXPECT_TRUE(RawDrawImageBacking::NeedsBackdropIsolation(multiply));

  // Top-level DrawColorOp with kSrc reads/overwrites backdrop.
  cc::PaintOpBuffer src_color;
  src_color.push<cc::DrawColorOp>(SkColors::kTransparent, SkBlendMode::kSrc);
  EXPECT_TRUE(RawDrawImageBacking::NeedsBackdropIsolation(src_color));

  // SaveLayerOp whose own blend mode is non-SrcOver requires isolation.
  cc::PaintOpBuffer blended_layer;
  blended_layer.push<cc::SaveLayerOp>(mult_flags);
  blended_layer.push<cc::RestoreOp>();
  EXPECT_TRUE(RawDrawImageBacking::NeedsBackdropIsolation(blended_layer));

  // SaveLayerFiltersOp at depth 0 requires isolation, but not inside SaveLayer.
  cc::PaintOpBuffer nested_filters;
  nested_filters.push<cc::SaveLayerOp>(flags);
  nested_filters.push<cc::SaveLayerFiltersOp>(
      std::vector<sk_sp<cc::PaintFilter>>{}, flags);
  nested_filters.push<cc::RestoreOp>();
  nested_filters.push<cc::RestoreOp>();
  EXPECT_FALSE(RawDrawImageBacking::NeedsBackdropIsolation(nested_filters));

  cc::PaintOpBuffer top_filters;
  top_filters.push<cc::SaveLayerFiltersOp>(
      std::vector<sk_sp<cc::PaintFilter>>{}, flags);
  top_filters.push<cc::RestoreOp>();
  EXPECT_TRUE(RawDrawImageBacking::NeedsBackdropIsolation(top_filters));

  // Nested DrawRecordOp propagates top-level non-SrcOver ops.
  cc::PaintOpBuffer inner;
  inner.push<cc::DrawColorOp>(SkColors::kBlack, SkBlendMode::kClear);
  cc::PaintOpBuffer outer;
  outer.push<cc::DrawRecordOp>(inner.ReleaseAsRecord());
  EXPECT_TRUE(RawDrawImageBacking::NeedsBackdropIsolation(outer));
}

TEST(RawDrawImageBackingTest, MsaaTileIsNotReplayed) {
  SharedImageManager manager(/*thread_safe=*/true);
  MemoryTypeTracker tracker(nullptr);
  Mailbox mailbox = Mailbox::Generate();
  auto ref = manager.Register(CreateBacking(mailbox), &tracker);
  auto repr = manager.ProduceRaster(mailbox, &tracker);
  ASSERT_TRUE(repr);

  {
    // Not visible, so no texture is created during the write.
    auto write = repr->BeginScopedWriteAccess(
        /*context_state=*/nullptr, /*final_msaa_count=*/4, SkSurfaceProps(),
        SkColors::kTransparent, /*visible=*/false);
    ASSERT_TRUE(write);
    write->paint_op_buffer()->push<cc::DrawRectOp>(SkRect::MakeWH(4, 4),
                                                   cc::PaintFlags());
  }

  // A tile cc wanted multisampled is drawn from a texture, so its paint ops
  // are not handed out for replay.
  EXPECT_EQ(repr->BeginScopedReadAccess(), nullptr);
}
#endif  // BUILDFLAG(IS_COBALT)

TEST(RawDrawImageBackingTest, BeginScopedWriteAccessRejectsConcurrentAccess) {
  SharedImageManager manager(/*thread_safe=*/true);
  MemoryTypeTracker tracker(nullptr);
  Mailbox mailbox = Mailbox::Generate();
  auto ref = manager.Register(CreateBacking(mailbox), &tracker);
  auto repr = manager.ProduceRaster(mailbox, &tracker);
  ASSERT_TRUE(repr);

  {
    auto write1 = repr->BeginScopedWriteAccess(
        /*context_state=*/nullptr, /*final_msaa_count=*/1, SkSurfaceProps(),
        SkColors::kTransparent, /*visible=*/true);
    ASSERT_TRUE(write1);
    EXPECT_NE(write1->paint_op_buffer(), nullptr);

    // Concurrent write must return null instead of a ScopedWriteAccess with a
    // null paint_op_buffer.
    auto write2 = repr->BeginScopedWriteAccess(
        /*context_state=*/nullptr, /*final_msaa_count=*/1, SkSurfaceProps(),
        SkColors::kTransparent, /*visible=*/true);
    EXPECT_EQ(write2, nullptr);

    cc::PaintFlags flags;
    flags.setBlendMode(SkBlendMode::kClear);
    write1->paint_op_buffer()->push<cc::DrawRectOp>(SkRect::MakeWH(4, 4),
                                                    flags);
  }

  bool released = false;
  {
    auto read = repr->BeginScopedReadAccess();
    ASSERT_TRUE(read);
#if BUILDFLAG(IS_COBALT)
    EXPECT_TRUE(read->needs_backdrop_isolation());
#endif  // BUILDFLAG(IS_COBALT)

    // Write while a reader is active must return null.
    auto write_during_read = repr->BeginScopedWriteAccess(
        /*context_state=*/nullptr, /*final_msaa_count=*/1, SkSurfaceProps(),
        SkColors::kTransparent, /*visible=*/true);
    EXPECT_EQ(write_during_read, nullptr);
  }

  // Subsequent write with only SrcOver ops clears needs_backdrop_isolation and
  // invokes the release callback when reset on teardown.
  {
    auto write3 = repr->BeginScopedWriteAccess(
        /*context_state=*/nullptr, /*final_msaa_count=*/1, SkSurfaceProps(),
        std::nullopt, /*visible=*/true);
    ASSERT_TRUE(write3);
    write3->set_callback(
        base::BindOnce([](bool* flag) { *flag = true; }, &released));
    cc::PaintFlags src_over;
    write3->paint_op_buffer()->push<cc::DrawRectOp>(SkRect::MakeWH(4, 4),
                                                    src_over);
  }
  {
    auto read2 = repr->BeginScopedReadAccess();
    ASSERT_TRUE(read2);
#if BUILDFLAG(IS_COBALT)
    EXPECT_FALSE(read2->needs_backdrop_isolation());
#endif  // BUILDFLAG(IS_COBALT)
  }
  repr.reset();
  ref.reset();
  EXPECT_TRUE(released);
}

}  // namespace
}  // namespace gpu
