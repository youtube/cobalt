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

#include <stddef.h>

#include <limits>
#include <memory>
#include <optional>
#include <set>
#include <utility>
#include <vector>

#include "base/features.h"
#include "base/functional/callback.h"
#include "base/functional/callback_helpers.h"
#include "base/memory/raw_ptr.h"
#include "base/run_loop.h"
#include "base/task/single_thread_task_runner.h"
#include "base/test/null_task_runner.h"
#include "base/test/scoped_feature_list.h"
#include "base/test/simple_test_tick_clock.h"
#include "base/test/test_mock_time_task_runner.h"
#include "base/time/time.h"
#include "base/unguessable_token.h"
#include "cc/animation/animation.h"
#include "cc/animation/animation_host.h"
#include "cc/animation/animation_id_provider.h"
#include "cc/animation/animation_timeline.h"
#include "cc/animation/keyframe_model.h"
#include "cc/cobalt/async_checker_image_policy.h"
#include "cc/cobalt/direct_picture_tile_coordinator.h"
#include "cc/cobalt/direct_tiling_controller.h"
#include "cc/cobalt/direct_tiling_geometry.h"
#include "cc/layers/append_quads_context.h"
#include "cc/layers/append_quads_data.h"
#include "cc/layers/picture_layer_impl.h"
#include "cc/layers/solid_color_layer_impl.h"
#include "cc/layers/surface_layer_impl.h"
#include "cc/layers/tile_size_calculator.h"
#include "cc/paint/cobalt_in_process_image_registry.h"
#include "cc/paint/image_transfer_cache_entry.h"
#include "cc/paint/paint_image_builder.h"
#include "cc/paint/paint_op_writer.h"
#include "cc/scheduler/commit_earlyout_reason.h"
#include "cc/test/animation_test_common.h"
#include "cc/test/fake_impl_task_runner_provider.h"
#include "cc/test/fake_layer_tree_frame_sink.h"
#include "cc/test/fake_layer_tree_host_impl.h"
#include "cc/test/fake_picture_layer_impl.h"
#include "cc/test/fake_raster_buffer_provider.h"
#include "cc/test/fake_raster_source.h"
#include "cc/test/fake_recording_source.h"
#include "cc/test/fake_rendering_stats_instrumentation.h"
#include "cc/test/layer_test_common.h"
#include "cc/test/skia_common.h"
#include "cc/test/stub_decode_cache.h"
#include "cc/test/test_layer_tree_host_base.h"
#include "cc/test/test_paint_worklet_input.h"
#include "cc/test/test_task_graph_runner.h"
#include "cc/test/test_tile_task_runner.h"
#include "cc/test/transfer_cache_test_helper.h"
#include "cc/tiles/gpu_image_decode_cache.h"
#include "cc/tiles/tile_manager.h"
#include "cc/tiles/tile_task_manager.h"
#include "cc/tiles/tiling_set_eviction_queue.h"
#include "cc/tiles/tiling_set_raster_queue_all.h"
#include "cc/tiles/tiling_set_raster_queue_required.h"
#include "cc/trees/layer_tree_impl.h"
#include "cc/trees/swap_promise.h"
#include "components/viz/common/quads/draw_quad.h"
#include "components/viz/common/quads/picture_draw_quad.h"
#include "components/viz/common/surfaces/frame_sink_id.h"
#include "components/viz/common/surfaces/local_surface_id.h"
#include "components/viz/common/surfaces/surface_id.h"
#include "components/viz/common/surfaces/surface_range.h"
#include "components/viz/test/begin_frame_args_test.h"
#include "components/viz/test/test_context_provider.h"
#include "components/viz/test/test_context_support.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "ui/gfx/animation/keyframe/keyframed_animation_curve.h"
#include "ui/gfx/geometry/transform_operations.h"

namespace cc::cobalt {
namespace {

class CobaltDirectPictureQuadModeTest : public TestLayerTreeHostBase {
 protected:
  void SetUp() override {
    TestLayerTreeHostBase::SetUp();
    host_impl()->active_tree()->SetDeviceViewportRect(gfx::Rect(10000, 10000));
  }

  LayerTreeSettings CreateSettings() override {
    LayerTreeSettings settings = TestLayerTreeHostBase::CreateSettings();
    settings.commit_to_active_tree = false;
    settings.create_low_res_tiling = true;
    settings.single_tile_visible_interest_area =
        single_tile_visible_interest_area_;
    settings.single_tile_visible_only = single_tile_visible_only_;
    settings.disallow_non_exact_resource_reuse =
        disallow_non_exact_resource_reuse_;
    settings.use_direct_picture_quads_when_static =
        use_direct_picture_quads_when_static_;
    return settings;
  }

  std::unique_ptr<LayerTreeFrameSink> CreateLayerTreeFrameSink() override {
    return FakeLayerTreeFrameSink::Create3dForGpuRasterization();
  }

  static scoped_refptr<FakeRasterSource> CreateNonSolidRasterSource(
      const gfx::Size& bounds) {
    FakeRecordingSource recording(bounds);
    PaintFlags red_flags;
    red_flags.setColor(SK_ColorRED);
    recording.add_draw_rect_with_flags(
        gfx::Rect(0, 0, bounds.width(), bounds.height()), red_flags);
    PaintFlags blue_flags;
    blue_flags.setColor(SK_ColorBLUE);
    recording.add_draw_rect_with_flags(
        gfx::Rect(0, 0, bounds.width() / 2, bounds.height() / 2), blue_flags);
    recording.Rerecord();
    return base::MakeRefCounted<FakeRasterSource>(recording);
  }

  bool single_tile_visible_interest_area_ = true;
  bool single_tile_visible_only_ = true;
  bool disallow_non_exact_resource_reuse_ = true;
  bool use_direct_picture_quads_when_static_ = true;
};

class CobaltDirectPictureQuadDefaultOffTest
    : public CobaltDirectPictureQuadModeTest {
 public:
  CobaltDirectPictureQuadDefaultOffTest() {
    single_tile_visible_interest_area_ = false;
    single_tile_visible_only_ = false;
    disallow_non_exact_resource_reuse_ = false;
    use_direct_picture_quads_when_static_ = false;
  }
};

// Verifies the user experience when Cobalt direct tiling flags remain at their
// default disabled state: neither DirectTilingController nor
// DirectPictureTileCoordinator nor async/parallel image helpers are allocated,
// sub-viewport shelves keep standard Chromium GPU strip tiling without merging,
// and static layers rasterize into standard viz::TileDrawQuad textures.
TEST_F(CobaltDirectPictureQuadDefaultOffTest,
       DefaultOffHasNullControllersAndMatchesUpstreamTiledBehavior) {
  EXPECT_EQ(nullptr, host_impl()->direct_tiling_controller_for_testing());
  EXPECT_EQ(
      nullptr,
      host_impl()->tile_manager()->direct_picture_coordinator_for_testing());
  EXPECT_EQ(nullptr, host_impl()
                         ->tile_manager()
                         ->checker_image_tracker()
                         .async_policy_for_testing());

  const gfx::Size kViewportSize(1920, 1080);
  const gfx::Size kTwoStripSize(1920, 500);
  host_impl()->active_tree()->SetDeviceViewportRect(gfx::Rect(kViewportSize));

  // Paint non-solid content across both vertical 1920x288 strips so neither
  // strip collapses to SOLID_COLOR_MODE.
  FakeRecordingSource recording(kTwoStripSize);
  PaintFlags red_flags;
  red_flags.setColor(SK_ColorRED);
  recording.add_draw_rect_with_flags(gfx::Rect(kTwoStripSize), red_flags);
  PaintFlags blue_flags;
  blue_flags.setColor(SK_ColorBLUE);
  recording.add_draw_rect_with_flags(
      gfx::Rect(0, 0, kTwoStripSize.width() / 2, kTwoStripSize.height()),
      blue_flags);
  recording.Rerecord();
  auto raster_source = base::MakeRefCounted<FakeRasterSource>(recording);
  SetupPendingTree(raster_source);
  host_impl()->pending_tree()->SetDeviceViewportRect(gfx::Rect(kViewportSize));
  pending_layer()->SetBounds(kTwoStripSize);
  pending_layer()->SetDrawsContent(true);
  CreateTransformNode(pending_layer());
  CreateEffectNode(pending_layer());
  UpdateDrawProperties(host_impl()->pending_tree());
  ActivateTree();

  LayerTreeImpl* tree = host_impl()->active_tree();
  FakePictureLayerImpl* layer = active_layer();
  layer->set_gpu_raster_max_texture_size(kViewportSize);
  layer->ResetRasterScale();
  UpdateDrawProperties(tree);

  ASSERT_NE(nullptr, layer->HighResTiling());
  EXPECT_TRUE(layer->ShouldCacheTileInTexture());
  EXPECT_TRUE(layer->HighResTiling()->is_caching_in_texture());
  // Default OFF keeps upstream 1920x288 GPU strips instead of merging to 500.
  EXPECT_EQ(gfx::Size(1920, 288), layer->HighResTiling()->tile_size());

  ManagedMemoryPolicy policy(
      64 * 1024 * 1024, gpu::MemoryAllocation::CUTOFF_ALLOW_EVERYTHING, 64);
  host_impl()->SetMemoryPolicy(policy);
  host_impl()->SetTreePriority(SAME_PRIORITY_FOR_BOTH_TREES);

  host_impl()->PrepareTiles();
  task_graph_runner()->RunTasksUntilIdleForTest();
  host_impl()->tile_manager()->PrepareToDraw();

  EXPECT_GT(host_impl()->resource_pool()->GetTotalMemoryUsageForTesting(), 0u);
  auto render_pass = viz::CompositorRenderPass::Create();
  AppendQuadsData data;
  layer->WillDraw(DRAW_MODE_HARDWARE, nullptr);
  layer->AppendQuads(AppendQuadsContext{DRAW_MODE_HARDWARE, {}, false},
                     render_pass.get(), &data);
  layer->DidDraw(nullptr);
  EXPECT_EQ(0, data.num_missing_tiles);
  ASSERT_FALSE(render_pass->quad_list.empty());
  for (const viz::DrawQuad* quad : render_pass->quad_list) {
    EXPECT_EQ(viz::DrawQuad::Material::kTiledContent, quad->material);
  }
}

// Verifies the user experience on a TV home screen in direct tiling mode when
// one shelf layer animates (transform or opacity) while surrounding shelf
// layers remain stationary: static layers keep texture caching disabled,
// whereas only the actively animating layer enables tile texture caching.
TEST_F(CobaltDirectPictureQuadModeTest,
       DirectModeCachesAnimatedLayersAndKeepsStaticLayersUncached) {
  auto raster_source = CreateNonSolidRasterSource(gfx::Size(200, 200));
  SetupPendingTree(raster_source);

  LayerTreeImpl* tree = host_impl()->pending_tree();
  FakePictureLayerImpl* static_layer = pending_layer();
  FakePictureLayerImpl* anim_layer =
      AddLayer<FakePictureLayerImpl>(tree, raster_source);

  static_layer->SetBounds(gfx::Size(200, 200));
  static_layer->SetDrawsContent(true);
  anim_layer->SetBounds(gfx::Size(100, 100));
  anim_layer->SetDrawsContent(true);

  CopyProperties(static_layer, anim_layer);
  CreateTransformNode(static_layer);
  CreateEffectNode(static_layer);
  CreateTransformNode(anim_layer);
  CreateEffectNode(anim_layer);

  UpdateDrawProperties(tree);
  EXPECT_FALSE(static_layer->ShouldCacheTileInTexture());
  EXPECT_FALSE(static_layer->HighResTiling()->is_caching_in_texture());
  EXPECT_FALSE(anim_layer->ShouldCacheTileInTexture());
  EXPECT_FALSE(anim_layer->HighResTiling()->is_caching_in_texture());

  // Start a transform animation on anim_layer.
  GetTransformNode(anim_layer)->has_potential_animation = true;
  SetLocalTransformChanged(anim_layer);
  UpdateDrawProperties(tree);

  EXPECT_TRUE(anim_layer->ShouldCacheTileInTexture());
  EXPECT_TRUE(anim_layer->HighResTiling()->is_caching_in_texture());
  EXPECT_FALSE(static_layer->ShouldCacheTileInTexture());
  EXPECT_FALSE(static_layer->HighResTiling()->is_caching_in_texture());

  // End transform animation and start an opacity animation on static_layer.
  GetTransformNode(anim_layer)->has_potential_animation = false;
  SetLocalTransformChanged(anim_layer);
  GetEffectNode(static_layer)->has_potential_opacity_animation = true;
  UpdateDrawProperties(tree);

  EXPECT_FALSE(anim_layer->ShouldCacheTileInTexture());
  EXPECT_FALSE(anim_layer->HighResTiling()->is_caching_in_texture());
  EXPECT_TRUE(static_layer->ShouldCacheTileInTexture());
  EXPECT_TRUE(static_layer->HighResTiling()->is_caching_in_texture());
}

// Verifies the user experience across a complete Row-to-Row shelf transition
// (Static -> Frame-0 Animating -> Mid-Animation -> Settled Static) in direct
// tiling mode:
// 1. While stationary, the shelf emits viz::PictureDrawQuad with zero missing
//    tiles and zero bytes allocated in ResourcePool.
// 2. At Frame 0 when a scroll animation begins before the tile texture finishes
//    rasterizing, AppendQuads seamlessly falls back to viz::PictureDrawQuad
//    with zero missing tiles so no blank or background flash appears.
// 3. Once PrepareTiles completes rasterization during the animation, the shelf
//    draws from a cached viz::TileDrawQuad texture.
// 4. When the scroll animation settles, PrepareTiles switches the shelf back to
//    viz::PictureDrawQuad and immediately evicts the idle ResourcePool backing
//    to zero bytes.
TEST_F(
    CobaltDirectPictureQuadModeTest,
    StaticToAnimatingFrameZeroFallsBackToPictureDrawQuadWithoutFlashAndSettlesToZeroMemory) {
  const gfx::Size kLayerSize(320, 180);
  host_impl()->active_tree()->SetDeviceViewportRect(gfx::Rect(1920, 1080));

  auto raster_source = CreateNonSolidRasterSource(kLayerSize);
  SetupPendingTree(raster_source);
  host_impl()->pending_tree()->SetDeviceViewportRect(gfx::Rect(1920, 1080));
  pending_layer()->SetBounds(kLayerSize);
  pending_layer()->SetDrawsContent(true);
  CreateTransformNode(pending_layer());
  CreateEffectNode(pending_layer());
  UpdateDrawProperties(host_impl()->pending_tree());
  ActivateTree();

  LayerTreeImpl* tree = host_impl()->active_tree();
  FakePictureLayerImpl* layer = active_layer();
  layer->set_gpu_raster_max_texture_size(gfx::Size(1920, 1080));
  UpdateDrawProperties(tree);

  ManagedMemoryPolicy policy(
      64 * 1024 * 1024, gpu::MemoryAllocation::CUTOFF_ALLOW_EVERYTHING, 64);
  host_impl()->SetMemoryPolicy(policy);
  host_impl()->SetTreePriority(SAME_PRIORITY_FOR_BOTH_TREES);

  // 1. Settled static state: PictureDrawQuad and 0 bytes in ResourcePool.
  host_impl()->PrepareTiles();
  EXPECT_EQ(0u, host_impl()->resource_pool()->GetTotalMemoryUsageForTesting());
  {
    auto render_pass = viz::CompositorRenderPass::Create();
    AppendQuadsData data;
    layer->WillDraw(DRAW_MODE_HARDWARE, nullptr);
    layer->AppendQuads(AppendQuadsContext{DRAW_MODE_HARDWARE, {}, false},
                       render_pass.get(), &data);
    layer->DidDraw(nullptr);
    EXPECT_EQ(0, data.num_missing_tiles);
    ASSERT_EQ(1u, render_pass->quad_list.size());
    EXPECT_EQ(viz::DrawQuad::Material::kPictureContent,
              render_pass->quad_list.front()->material);
  }

  // 2. Frame 0 of Static -> Animating before PrepareTiles rasterizes the new
  // texture: tile is not yet ReadyToDraw, so AppendQuads falls back to
  // viz::PictureDrawQuad with zero missing tiles (zero flash).
  GetTransformNode(layer)->has_potential_animation = true;
  SetLocalTransformChanged(layer);
  UpdateDrawProperties(tree);
  ASSERT_TRUE(layer->HighResTiling()->is_caching_in_texture());
  Tile* tile = layer->HighResTiling()->TileAt(0, 0);
  ASSERT_NE(nullptr, tile);
  EXPECT_FALSE(tile->draw_info().IsReadyToDraw());
  {
    auto render_pass = viz::CompositorRenderPass::Create();
    AppendQuadsData data;
    layer->WillDraw(DRAW_MODE_HARDWARE, nullptr);
    layer->AppendQuads(AppendQuadsContext{DRAW_MODE_HARDWARE, {}, false},
                       render_pass.get(), &data);
    layer->DidDraw(nullptr);
    EXPECT_EQ(0, data.num_missing_tiles);
    ASSERT_EQ(1u, render_pass->quad_list.size());
    EXPECT_EQ(viz::DrawQuad::Material::kPictureContent,
              render_pass->quad_list.front()->material);
  }

  // 3. Mid-animation after PrepareTiles rasterizes the tile: draws via cached
  // viz::TileDrawQuad texture in ResourcePool.
  host_impl()->PrepareTiles();
  EXPECT_GT(host_impl()->resource_pool()->GetTotalMemoryUsageForTesting(), 0u);
  task_graph_runner()->RunTasksUntilIdleForTest();
  host_impl()->tile_manager()->PrepareToDraw();
  {
    auto render_pass = viz::CompositorRenderPass::Create();
    AppendQuadsData data;
    layer->WillDraw(DRAW_MODE_HARDWARE, nullptr);
    layer->AppendQuads(AppendQuadsContext{DRAW_MODE_HARDWARE, {}, false},
                       render_pass.get(), &data);
    layer->DidDraw(nullptr);
    EXPECT_EQ(0, data.num_missing_tiles);
    ASSERT_EQ(1u, render_pass->quad_list.size());
    EXPECT_EQ(viz::DrawQuad::Material::kTiledContent,
              render_pass->quad_list.front()->material);
  }

  // 4. Animation settles back to Static: PrepareTiles switches back to
  // viz::PictureDrawQuad and immediately reclaims ResourcePool memory to 0 B.
  GetTransformNode(layer)->has_potential_animation = false;
  SetLocalTransformChanged(layer);
  UpdateDrawProperties(tree);
  EXPECT_FALSE(layer->HighResTiling()->is_caching_in_texture());
  host_impl()->PrepareTiles();
  EXPECT_EQ(0u, host_impl()->resource_pool()->GetTotalMemoryUsageForTesting());
  {
    auto render_pass = viz::CompositorRenderPass::Create();
    AppendQuadsData data;
    layer->WillDraw(DRAW_MODE_HARDWARE, nullptr);
    layer->AppendQuads(AppendQuadsContext{DRAW_MODE_HARDWARE, {}, false},
                       render_pass.get(), &data);
    layer->DidDraw(nullptr);
    EXPECT_EQ(0, data.num_missing_tiles);
    ASSERT_EQ(1u, render_pass->quad_list.size());
    EXPECT_EQ(viz::DrawQuad::Material::kPictureContent,
              render_pass->quad_list.front()->material);
  }
}

// Verifies the user experience when a main-thread commit activates a pending
// tree that starts a transform animation on a previously static shelf layer
// without any paint invalidation: the pending tiling enables texture caching,
// marks its visible tile required for activation, and transfers texture-caching
// state cleanly to the active tree on activation.
TEST_F(CobaltDirectPictureQuadModeTest,
       PendingToActiveActivationTransitionsTileCacheMode) {
  auto raster_source = CreateNonSolidRasterSource(gfx::Size(200, 200));
  SetupPendingTree(raster_source);
  pending_layer()->SetBounds(gfx::Size(200, 200));
  pending_layer()->SetDrawsContent(true);
  CreateTransformNode(pending_layer());
  CreateEffectNode(pending_layer());

  UpdateDrawProperties(host_impl()->pending_tree());
  ASSERT_NE(nullptr, pending_layer()->HighResTiling());
  EXPECT_FALSE(pending_layer()->HighResTiling()->is_caching_in_texture());
  EXPECT_TRUE(pending_layer()->HighResTiling()->has_tiles());

  ActivateTree();
  ASSERT_NE(nullptr, active_layer()->HighResTiling());
  EXPECT_FALSE(active_layer()->HighResTiling()->is_caching_in_texture());
  EXPECT_TRUE(active_layer()->HighResTiling()->has_tiles());

  // Commit again without any raster invalidation, but with a potential
  // transform animation starting on the layer.
  SetupPendingTree(raster_source);
  GetTransformNode(pending_layer())->has_potential_animation = true;
  SetLocalTransformChanged(pending_layer());
  UpdateDrawProperties(host_impl()->pending_tree());

  ASSERT_NE(nullptr, pending_layer()->HighResTiling());
  EXPECT_TRUE(pending_layer()->HighResTiling()->is_caching_in_texture());
  ASSERT_TRUE(pending_layer()->HighResTiling()->has_tiles());
  Tile* pending_tile = pending_layer()->HighResTiling()->TileAt(0, 0);
  ASSERT_NE(nullptr, pending_tile);
  EXPECT_TRUE(pending_layer()->HighResTiling()->IsTileRequiredForActivation(
      pending_tile));

  ActivateTree();
  EXPECT_TRUE(active_layer()->HighResTiling()->is_caching_in_texture());
  EXPECT_TRUE(active_layer()->HighResTiling()->has_tiles());
}

// Verifies the user experience when scrolling a YouTube TV shelf row
// (1920x320 on a 1920x1080 viewport) into, across, and out of the screen:
// the shelf row allocates a single 1920x320 tile as soon as its top edge
// enters the viewport, retains the same Tile instance across every scroll step
// without resetting or resizing, and releases the tile once scrolled offscreen.
TEST_F(CobaltDirectPictureQuadModeTest,
       SubViewportShelfLayerDoesNotResetOrResizeAcrossScroll) {
  const gfx::Size kViewportSize(1920, 1080);
  const gfx::Size kShelfSize(1920, 320);
  host_impl()->active_tree()->SetDeviceViewportRect(gfx::Rect(kViewportSize));

  auto raster_source = FakeRasterSource::CreateFilled(kShelfSize);
  SetupPendingTree(raster_source);
  host_impl()->pending_tree()->SetDeviceViewportRect(gfx::Rect(kViewportSize));
  ActivateTree();

  FakePictureLayerImpl* layer = active_layer();
  layer->SetBounds(kShelfSize);
  layer->SetDrawsContent(true);
  layer->set_gpu_raster_max_texture_size(kViewportSize);

  PictureLayerTiling* tiling = layer->HighResTiling();
  ASSERT_NE(nullptr, tiling);
  EXPECT_EQ(gfx::Rect(kShelfSize), tiling->tiling_rect());
  EXPECT_EQ(gfx::Size(1920, 320), tiling->tile_size());

  // Step 1: Shelf row partially enters the bottom of the viewport (18px
  // visible). A single 1920x320 tile is created.
  tiling->ComputeTilePriorityRects(
      /*visible_rect_in_layer_space=*/gfx::Rect(0, 0, 1920, 18),
      /*skewport_rect_in_layer_space=*/gfx::Rect(0, 0, 1920, 180),
      /*soon_border_rect_in_layer_space=*/gfx::Rect(0, 0, 1920, 320),
      /*eventually_rect_in_layer_space=*/gfx::Rect(0, 0, 1920, 320),
      /*ideal_contents_scale=*/1.0f, Occlusion());
  Tile* initial_tile = tiling->TileAt(0, 0);
  ASSERT_NE(nullptr, initial_tile);
  EXPECT_EQ(1u, tiling->AllTilesForTesting().size());

  // Step 2: Shelf row scrolls further into view (160px visible, then 320px
  // fully visible, then 80px visible at top edge). The exact same Tile*
  // instance and tile size are preserved without Reset().
  for (const gfx::Rect& visible_rect :
       {gfx::Rect(0, 0, 1920, 160), gfx::Rect(0, 0, 1920, 320),
        gfx::Rect(0, 240, 1920, 80)}) {
    tiling->ComputeTilePriorityRects(
        visible_rect, visible_rect, gfx::Rect(kShelfSize),
        gfx::Rect(kShelfSize), /*ideal_contents_scale=*/1.0f, Occlusion());
    EXPECT_EQ(gfx::Rect(kShelfSize), tiling->tiling_rect());
    EXPECT_EQ(gfx::Size(1920, 320), tiling->tile_size());
    EXPECT_EQ(initial_tile, tiling->TileAt(0, 0));
    EXPECT_EQ(1u, tiling->AllTilesForTesting().size());
  }

  // Step 3: Shelf row scrolls completely offscreen. The tile is evicted.
  tiling->ComputeTilePriorityRects(
      /*visible_rect_in_layer_space=*/gfx::Rect(),
      /*skewport_rect_in_layer_space=*/gfx::Rect(),
      /*soon_border_rect_in_layer_space=*/gfx::Rect(),
      /*eventually_rect_in_layer_space=*/gfx::Rect(),
      /*ideal_contents_scale=*/1.0f, Occlusion());
  EXPECT_EQ(nullptr, tiling->TileAt(0, 0));
  EXPECT_TRUE(tiling->AllTilesForTesting().empty());
}

// Verifies the user experience when scrolling a tall vertical container layer
// (1920x4000 on a 1920x1080 viewport) during row-to-row navigation: the layer
// partitions into 1920x288 strip tiles rather than a full-container mega-tile,
// preserves overlapping visible strip tiles across scroll frames without
// calling Reset(), and evicts strips that scroll out of the visible viewport.
TEST_F(CobaltDirectPictureQuadModeTest,
       OversizedScrollContainerUsesStripTilesAndEvictsOffscreenStrips) {
  const gfx::Size kViewportSize(1920, 1080);
  const gfx::Size kContainerSize(1920, 4000);
  host_impl()->active_tree()->SetDeviceViewportRect(gfx::Rect(kViewportSize));

  auto raster_source = FakeRasterSource::CreateFilled(kContainerSize);
  SetupPendingTree(raster_source);
  host_impl()->pending_tree()->SetDeviceViewportRect(gfx::Rect(kViewportSize));
  ActivateTree();

  FakePictureLayerImpl* layer = active_layer();
  layer->SetBounds(kContainerSize);
  layer->SetDrawsContent(true);
  layer->set_gpu_raster_max_texture_size(kViewportSize);
  layer->ResetRasterScale();
  layer->UpdateTiles();

  PictureLayerTiling* tiling = layer->HighResTiling();
  ASSERT_NE(nullptr, tiling);
  EXPECT_EQ(gfx::Rect(kContainerSize), tiling->tiling_rect());
  EXPECT_EQ(gfx::Size(1920, 288), tiling->tile_size());

  // Initial viewport at y = 0..1080: only the 4 visible strips (j = 0..3) are
  // created; offscreen strips (j >= 4) are not allocated.
  tiling->ComputeTilePriorityRects(
      /*visible_rect_in_layer_space=*/gfx::Rect(0, 0, 1920, 1080),
      /*skewport_rect_in_layer_space=*/gfx::Rect(0, 0, 1920, 2000),
      /*soon_border_rect_in_layer_space=*/gfx::Rect(0, 0, 1920, 2500),
      /*eventually_rect_in_layer_space=*/gfx::Rect(0, 0, 1920, 4000),
      /*ideal_contents_scale=*/1.0f, Occlusion());
  Tile* strip_0 = tiling->TileAt(0, 0);
  Tile* strip_1 = tiling->TileAt(0, 1);
  Tile* strip_2 = tiling->TileAt(0, 2);
  Tile* strip_3 = tiling->TileAt(0, 3);
  EXPECT_NE(nullptr, strip_0);
  EXPECT_NE(nullptr, strip_1);
  EXPECT_NE(nullptr, strip_2);
  EXPECT_NE(nullptr, strip_3);
  EXPECT_EQ(nullptr, tiling->TileAt(0, 4));

  // Scroll down to y = 320..1400: strip (0, 0) (y = 0..288) has scrolled above
  // the viewport and is evicted, while overlapping strips (0, 1)..(0, 3) retain
  // their exact Tile* pointers without Reset(), newly exposed strip (0, 4)
  // (y = 1145..1431) is created, and offscreen strip (0, 5) (y = 1431..1717)
  // remains unallocated.
  tiling->ComputeTilePriorityRects(
      /*visible_rect_in_layer_space=*/gfx::Rect(0, 320, 1920, 1080),
      /*skewport_rect_in_layer_space=*/gfx::Rect(0, 320, 1920, 2000),
      /*soon_border_rect_in_layer_space=*/gfx::Rect(0, 320, 1920, 2500),
      /*eventually_rect_in_layer_space=*/gfx::Rect(0, 0, 1920, 4000),
      /*ideal_contents_scale=*/1.0f, Occlusion());
  EXPECT_EQ(nullptr, tiling->TileAt(0, 0));
  EXPECT_EQ(strip_1, tiling->TileAt(0, 1));
  EXPECT_EQ(strip_2, tiling->TileAt(0, 2));
  EXPECT_EQ(strip_3, tiling->TileAt(0, 3));
  EXPECT_NE(nullptr, tiling->TileAt(0, 4));
  EXPECT_EQ(nullptr, tiling->TileAt(0, 5));
}

// Verifies the user experience when the compositor evaluates layers of
// different heights and content densities on a 1920x1080 viewport: densely
// painted 2-strip (1920x500) and 3-strip (1920x708) sub-viewport rows merge
// into a single exact-sized tile when merged height does not exceed the total
// height of non-solid strips, while sparse multi-strip overlays with empty or
// solid strips (1920x500 or 1920x700) and full-screen layers (1920x1080) stay
// tiled in 1920x288 strips so solid strips and offscreen strips are culled.
TEST_F(CobaltDirectPictureQuadModeTest,
       AutomaticOptimalSubViewportMultiStripAndSolidStripDetection) {
  const gfx::Size kViewportSize(1920, 1080);
  const gfx::Size kTwoStripSize(1920, 500);
  const gfx::Size kThreeStripDenseSize(1920, 708);
  const gfx::Size kThreeStripHollowSize(1920, 700);
  host_impl()->active_tree()->SetDeviceViewportRect(gfx::Rect(kViewportSize));

  // Case 1: Densely painted 2-strip layer (1920x500) merges into 1 exact tile.
  auto dense_raster = FakeRasterSource::CreateFilled(kTwoStripSize);
  SetupPendingTree(dense_raster);
  host_impl()->pending_tree()->SetDeviceViewportRect(gfx::Rect(kViewportSize));
  ActivateTree();

  FakePictureLayerImpl* layer = active_layer();
  layer->SetBounds(kTwoStripSize);
  layer->SetDrawsContent(true);
  layer->set_gpu_raster_max_texture_size(kViewportSize);
  layer->ResetRasterScale();
  layer->UpdateTiles();
  ASSERT_NE(nullptr, layer->HighResTiling());
  EXPECT_EQ(gfx::Size(1920, 500), layer->HighResTiling()->tile_size());

  // Case 2: 2-strip layer (1920x500) where the top strip (y = 0..100) has
  // non-solid blended content and the bottom strip (y = 286..500) is a solid
  // color uses 1920x288 strips so the bottom strip can be culled to 0 bytes.
  FakeRecordingSource sparse_recording(kTwoStripSize);
  PaintFlags red_flags;
  red_flags.setColor(SK_ColorRED);
  sparse_recording.add_draw_rect_with_flags(gfx::Rect(0, 0, 1920, 500),
                                            red_flags);
  PaintFlags blend_flags;
  blend_flags.setColor(SK_ColorBLUE);
  blend_flags.setBlendMode(SkBlendMode::kMultiply);
  blend_flags.setAlphaf(0.5f);
  sparse_recording.add_draw_rect_with_flags(gfx::Rect(0, 0, 1920, 100),
                                            blend_flags);
  sparse_recording.Rerecord();
  auto sparse_raster = base::MakeRefCounted<FakeRasterSource>(sparse_recording);

  SetupPendingTree(sparse_raster);
  host_impl()->pending_tree()->SetDeviceViewportRect(gfx::Rect(kViewportSize));
  ActivateTree();
  layer = active_layer();
  layer->SetBounds(kTwoStripSize);
  layer->SetDrawsContent(true);
  layer->set_gpu_raster_max_texture_size(kViewportSize);
  layer->ResetRasterScale();
  layer->UpdateTiles();
  ASSERT_NE(nullptr, layer->HighResTiling());
  EXPECT_EQ(gfx::Size(1920, 288), layer->HighResTiling()->tile_size());

  // Case 3: Densely painted 3-strip sub-viewport row (1920x708, 708 <= 3 * 288)
  // merges into 1 exact 1920x708 tile using less memory than 3 strip textures.
  auto dense_three_strip = FakeRasterSource::CreateFilled(kThreeStripDenseSize);
  SetupPendingTree(dense_three_strip);
  host_impl()->pending_tree()->SetDeviceViewportRect(gfx::Rect(kViewportSize));
  ActivateTree();
  layer = active_layer();
  layer->SetBounds(kThreeStripDenseSize);
  layer->SetDrawsContent(true);
  layer->set_gpu_raster_max_texture_size(kViewportSize);
  layer->ResetRasterScale();
  layer->UpdateTiles();
  ASSERT_NE(nullptr, layer->HighResTiling());
  EXPECT_EQ(gfx::Size(1920, 708), layer->HighResTiling()->tile_size());

  // Case 4: Sparse 3-strip overlay (1920x700) with top header (y = 0..80),
  // solid middle strip (y = 286..574), and bottom footer (y = 620..700) has
  // only 2 non-solid strips (700 > 2 * 288), so it stays in 1920x288 strips.
  FakeRecordingSource hollow_recording(kThreeStripHollowSize);
  hollow_recording.add_draw_rect_with_flags(gfx::Rect(0, 0, 1920, 700),
                                            red_flags);
  hollow_recording.add_draw_rect_with_flags(gfx::Rect(0, 0, 1920, 80),
                                            blend_flags);
  hollow_recording.add_draw_rect_with_flags(gfx::Rect(0, 620, 1920, 80),
                                            blend_flags);
  hollow_recording.Rerecord();
  auto hollow_raster = base::MakeRefCounted<FakeRasterSource>(hollow_recording);
  SetupPendingTree(hollow_raster);
  host_impl()->pending_tree()->SetDeviceViewportRect(gfx::Rect(kViewportSize));
  ActivateTree();
  layer = active_layer();
  layer->SetBounds(kThreeStripHollowSize);
  layer->SetDrawsContent(true);
  layer->set_gpu_raster_max_texture_size(kViewportSize);
  layer->ResetRasterScale();
  layer->UpdateTiles();
  ASSERT_NE(nullptr, layer->HighResTiling());
  EXPECT_EQ(gfx::Size(1920, 288), layer->HighResTiling()->tile_size());

  // Case 5: Full-viewport layer (1920x1080) stays tiled in 1920x288 strips.
  auto full_viewport_raster = FakeRasterSource::CreateFilled(kViewportSize);
  SetupPendingTree(full_viewport_raster);
  host_impl()->pending_tree()->SetDeviceViewportRect(gfx::Rect(kViewportSize));
  ActivateTree();
  layer = active_layer();
  layer->SetBounds(kViewportSize);
  layer->SetDrawsContent(true);
  layer->set_gpu_raster_max_texture_size(kViewportSize);
  layer->ResetRasterScale();
  layer->UpdateTiles();
  ASSERT_NE(nullptr, layer->HighResTiling());
  EXPECT_EQ(gfx::Size(1920, 288), layer->HighResTiling()->tile_size());
}

class CobaltDirectPictureQuadCheckerTest
    : public CobaltDirectPictureQuadModeTest {
 protected:
  class DeferringSyncTokenContextSupport : public viz::TestContextSupport {
   public:
    void set_defer_signal_sync_token(bool defer) {
      defer_signal_sync_token_ = defer;
    }

    void SignalSyncToken(const gpu::SyncToken& sync_token,
                         base::OnceClosure callback) override {
      last_signaled_sync_token_ = sync_token;
      if (defer_signal_sync_token_) {
        deferred_sync_token_callbacks_.push_back(std::move(callback));
        return;
      }
      viz::TestContextSupport::SignalSyncToken(sync_token, std::move(callback));
    }

    const gpu::SyncToken& last_signaled_sync_token() const {
      return last_signaled_sync_token_;
    }

    size_t deferred_callback_count() const {
      return deferred_sync_token_callbacks_.size();
    }

    void RunDeferredCallbacks() {
      std::vector<base::OnceClosure> callbacks;
      callbacks.swap(deferred_sync_token_callbacks_);
      for (auto& cb : callbacks) {
        std::move(cb).Run();
      }
    }

   private:
    bool defer_signal_sync_token_ = false;
    gpu::SyncToken last_signaled_sync_token_;
    std::vector<base::OnceClosure> deferred_sync_token_callbacks_;
  };

  class InProcessTransferCacheTestContextSupport
      : public viz::TestContextSupport {
   public:
    explicit InProcessTransferCacheTestContextSupport(
        TransferCacheTestHelper* helper)
        : helper_(helper) {}

    ~InProcessTransferCacheTestContextSupport() override = default;

    void set_suppress_registry_registration(bool suppress) {
      suppress_registry_registration_ = suppress;
    }

    void* MapTransferCacheEntry(uint32_t serialized_size) override {
      mapped_entry_size_ = serialized_size;
      mapped_entry_ =
          PaintOpWriter::AllocateAlignedBuffer<uint8_t>(serialized_size);
      return mapped_entry_.get();
    }

    void UnmapAndCreateTransferCacheEntry(uint32_t type, uint32_t id) override {
      const auto entry_type = static_cast<TransferCacheEntryType>(type);
      const auto key = std::make_pair(entry_type, id);
      helper_->CreateEntryDirect(
          key,
          UNSAFE_TODO(base::span(mapped_entry_.get(), mapped_entry_size_)));
      mapped_entry_.reset();
      mapped_entry_size_ = 0;
      if (!suppress_registry_registration_ &&
          entry_type == TransferCacheEntryType::kImage) {
        if (auto* entry = static_cast<ServiceImageTransferCacheEntry*>(
                helper_->GetEntryInternal(entry_type, id))) {
          std::optional<base::SingleThreadTaskRunner::CurrentDefaultHandle>
              task_runner_handle;
          if (!base::SingleThreadTaskRunner::HasCurrentDefault()) {
            // TestTaskGraphRunner has no default task runner; entries created
            // by TransferCacheTestHelper are software-backed, and
            // NullTaskRunner returns true for BelongsToCurrentThread() so
            // release runs inline.
            task_runner_handle.emplace(
                base::MakeRefCounted<base::NullTaskRunner>());
          }
          entry->RegisterInProcessImageIfApplicable(id);
        }
      }
    }

    bool ThreadsafeLockTransferCacheEntry(uint32_t type, uint32_t id) override {
      return helper_->LockEntryDirect(
          std::make_pair(static_cast<TransferCacheEntryType>(type), id));
    }

    void UnlockTransferCacheEntries(
        const std::vector<std::pair<uint32_t, uint32_t>>& entries) override {
      std::vector<std::pair<TransferCacheEntryType, uint32_t>> keys;
      keys.reserve(entries.size());
      for (const auto& entry : entries) {
        keys.emplace_back(static_cast<TransferCacheEntryType>(entry.first),
                          entry.second);
      }
      helper_->UnlockEntriesDirect(keys);
    }

    void DeleteTransferCacheEntry(uint32_t type, uint32_t id) override {
      helper_->DeleteEntryDirect(
          std::make_pair(static_cast<TransferCacheEntryType>(type), id));
    }

   private:
    raw_ptr<TransferCacheTestHelper> helper_;
    bool suppress_registry_registration_ = false;
    size_t mapped_entry_size_ = 0;
    std::unique_ptr<uint8_t, base::AlignedFreeDeleter> mapped_entry_;
  };

  LayerTreeSettings CreateSettings() override {
    LayerTreeSettings settings =
        CobaltDirectPictureQuadModeTest::CreateSettings();
    settings.enable_checker_imaging = true;
    settings.min_image_bytes_to_checker = 24 * 1024;
    settings.only_checker_images_with_gpu_raster = true;
    settings.checker_images_without_async_hint = true;
    return settings;
  }

  std::unique_ptr<LayerTreeFrameSink> CreateLayerTreeFrameSink() override {
    auto compositor_support =
        std::make_unique<DeferringSyncTokenContextSupport>();
    compositor_context_support_ = compositor_support.get();
    auto compositor_context =
        viz::TestContextProvider::CreateRaster(std::move(compositor_support));
    compositor_context->UnboundTestRasterInterface()->set_gpu_rasterization(
        true);

    auto worker_support =
        std::make_unique<InProcessTransferCacheTestContextSupport>(
            &transfer_cache_helper_);
    worker_context_support_ = worker_support.get();
    auto worker_context =
        viz::TestContextProvider::CreateWorker(std::move(worker_support));
    worker_context->UnboundTestRasterInterface()->set_gpu_rasterization(true);
    return FakeLayerTreeFrameSink::Create3d(std::move(compositor_context),
                                            std::move(worker_context));
  }

  std::unique_ptr<FakeLayerTreeHostImpl> CreateHostImpl(
      const LayerTreeSettings& settings,
      TaskRunnerProvider* task_runner_provider,
      TaskGraphRunner* task_graph_runner) override {
    return std::make_unique<FakeLayerTreeHostImpl>(
        settings, task_runner_provider, task_graph_runner,
        base::SingleThreadTaskRunner::GetCurrentDefault());
  }

  void SetUp() override {
    registry_producer_.emplace();
    CobaltDirectPictureQuadModeTest::SetUp();
  }

  void TearDown() override {
    compositor_context_support_ = nullptr;
    worker_context_support_ = nullptr;
    CobaltDirectPictureQuadModeTest::TearDown();
    registry_producer_.reset();
  }

  std::optional<CobaltInProcessImageRegistry::ScopedProducer>
      registry_producer_;
  TransferCacheTestHelper transfer_cache_helper_;
  raw_ptr<DeferringSyncTokenContextSupport> compositor_context_support_ =
      nullptr;
  raw_ptr<InProcessTransferCacheTestContextSupport> worker_context_support_ =
      nullptr;
};

// Verifies the user experience when scrolling a YouTube TV row in direct tiling
// mode while a cold 640x360 CSS background-image thumbnail
// (DecodingMode::kSync,
// >= 24 kB) finishes decoding mid-animation:
// 1. During the scroll animation, the shelf tile checkers the cold CSS
//    thumbnail without blocking tile rasterization, and when the worker decode
//    completes mid-scroll, LayerTreeHostImpl suppresses impl-side pending-tree
//    invalidation so no mid-scroll re-rasterization or tree activation occurs.
// 2. When the scroll animation settles (UpdateAnimationState), the deferred
//    checker invalidation drains directly into PICTURE_QUAD_MODE on the active
//    tree without creating a pending tree, evicts the temporary ResourcePool
//    tile texture to 0 bytes, releases the temporary CheckerImageTracker decode
//    lock, marks layer damage for redraw, and stops checkering the decoded
//    thumbnail.
TEST_F(
    CobaltDirectPictureQuadCheckerTest,
    DefersCheckerImageInvalidationDuringAnimationAndBindsOnSettleWithoutPendingTree) {
  const gfx::Size kViewportSize(1920, 1080);
  const gfx::Size kShelfSize(640, 360);
  base::SimpleTestTickClock clock;
  clock.SetNowTicks(base::TimeTicks() + base::Seconds(1));
  host_impl()->SetDirectTileCacheHoldoffTickClockForTesting(&clock);
  host_impl()->active_tree()->SetDeviceViewportRect(gfx::Rect(kViewportSize));

  const PaintImage::Id image_id = PaintImage::GetNextId();
  PaintImage css_thumbnail =
      PaintImageBuilder::WithDefault()
          .set_id(image_id)
          .set_paint_image_generator(CreatePaintImageGenerator(kShelfSize))
          .set_animation_type(PaintImage::AnimationType::kStatic)
          .set_completion_state(PaintImage::CompletionState::kDone)
          .set_decoding_mode(PaintImage::DecodingMode::kSync)
          .TakePaintImage();

  FakeRecordingSource recording(kShelfSize);
  PaintFlags bg_flags;
  bg_flags.setColor(SK_ColorDKGRAY);
  recording.add_draw_rect_with_flags(gfx::Rect(kShelfSize), bg_flags);
  recording.add_draw_image(css_thumbnail, gfx::Point(0, 0));
  recording.Rerecord();
  auto raster_source = base::MakeRefCounted<FakeRasterSource>(recording);

  SetupPendingTree(raster_source);
  host_impl()->pending_tree()->SetDeviceViewportRect(gfx::Rect(kViewportSize));
  pending_layer()->SetBounds(kShelfSize);
  pending_layer()->SetDrawsContent(true);
  CreateTransformNode(pending_layer());
  CreateEffectNode(pending_layer());
  UpdateDrawProperties(host_impl()->pending_tree());
  ActivateTree();

  host_impl()->UpdateImageDecodingHints(
      {{image_id, PaintImage::DecodingMode::kSync}});

  LayerTreeImpl* tree = host_impl()->active_tree();
  FakePictureLayerImpl* layer = active_layer();
  layer->set_gpu_raster_max_texture_size(kViewportSize);

  ManagedMemoryPolicy policy(
      64 * 1024 * 1024, gpu::MemoryAllocation::CUTOFF_ALLOW_EVERYTHING, 64);
  host_impl()->SetMemoryPolicy(policy);
  host_impl()->SetTreePriority(SAME_PRIORITY_FOR_BOTH_TREES);
  host_impl()->client()->reset_did_request_impl_side_invalidation();

  // 1. Start a scroll transform animation on the shelf layer: PrepareTiles
  // rasterizes the animated texture tile without blocking on css_thumbnail
  // (checker-imaged) and queues the async worker decode.
  GetTransformNode(layer)->has_potential_animation = true;
  SetLocalTransformChanged(layer);
  UpdateDrawProperties(tree);
  ASSERT_TRUE(layer->HighResTiling()->is_caching_in_texture());

  host_impl()->PrepareTiles();
  task_graph_runner()->RunTasksUntilIdleForTest();
  host_impl()->tile_manager()->PrepareToDraw();

  Tile* animated_tile = layer->HighResTiling()->TileAt(0, 0);
  ASSERT_NE(nullptr, animated_tile);
  EXPECT_TRUE(animated_tile->draw_info().IsReadyToDraw());
  EXPECT_TRUE(animated_tile->draw_info().is_checker_imaged());
  EXPECT_GT(host_impl()->resource_pool()->GetTotalMemoryUsageForTesting(), 0u);

  // While the finite scroll animation starts, async decode dispatch is paused
  // up to kMaxAsyncDecodePauseDuration. Advance past the 750 ms pause cap so
  // the worker decode completes while the animation is still active, then
  // verify LayerTreeHostImpl suppresses SetNeedsImplSideInvalidation
  // mid-scroll.
  base::RunLoop().RunUntilIdle();
  EXPECT_TRUE(host_impl()->tile_manager()->IsAsyncCheckerDecodesPaused());
  EXPECT_FALSE(host_impl()->tile_manager()->HasPendingCheckerInvalidations());

  clock.Advance(AsyncCheckerImagePolicy::kMaxAsyncDecodePauseDuration);
  host_impl()->tile_manager()->ResumeAsyncCheckerDecodesIfPauseExpired();
  base::RunLoop().RunUntilIdle();
  task_graph_runner()->RunTasksUntilIdleForTest();
  base::RunLoop().RunUntilIdle();

  EXPECT_TRUE(host_impl()->tile_manager()->HasPendingCheckerInvalidations());
  EXPECT_TRUE(host_impl()
                  ->tile_manager()
                  ->checker_image_tracker()
                  .has_locked_decodes_for_testing());
  EXPECT_FALSE(host_impl()->client()->did_request_impl_side_invalidation());
  EXPECT_FALSE(host_impl()->HasPendingTree());

  // 2. Clear previous frame damage and settle the scroll animation:
  // UpdateAnimationState drains the pending checker invalidation directly into
  // PICTURE_QUAD_MODE without requesting an impl-side pending tree.
  layer->ResetChangeTracking();
  ASSERT_TRUE(layer->GetDamageRect().IsEmpty());

  GetTransformNode(layer)->has_potential_animation = false;
  SetLocalTransformChanged(layer);
  tree->set_needs_update_draw_properties();
  host_impl()->UpdateAnimationState(/*start_ready_animations=*/true);

  EXPECT_FALSE(host_impl()->client()->did_request_impl_side_invalidation());
  EXPECT_FALSE(host_impl()->HasPendingTree());
  // UpdateAnimationState schedules PrepareTiles instead of running it
  // synchronously inside the draw/animation pass.
  EXPECT_TRUE(host_impl()->prepare_tiles_needed());
  EXPECT_TRUE(host_impl()->tile_manager()->HasPendingCheckerInvalidations());

  host_impl()->PrepareTiles();
  EXPECT_FALSE(host_impl()->client()->did_request_impl_side_invalidation());
  EXPECT_FALSE(host_impl()->HasPendingTree());
  EXPECT_FALSE(host_impl()->tile_manager()->HasPendingCheckerInvalidations());
  EXPECT_FALSE(host_impl()
                   ->tile_manager()
                   ->checker_image_tracker()
                   .has_locked_decodes_for_testing());
  EXPECT_FALSE(layer->HighResTiling()->is_caching_in_texture());
  // Zero-flash handoff retains the animated tile resource until the scheduled
  // direct_picture_images transfer-cache upload task completes.
  EXPECT_GT(host_impl()->resource_pool()->GetTotalMemoryUsageForTesting(), 0u);

  task_graph_runner()->RunTasksUntilIdleForTest();
  host_impl()->tile_manager()->PrepareToDraw();
  base::RunLoop().RunUntilIdle();

  EXPECT_FALSE(host_impl()->client()->did_request_impl_side_invalidation());
  EXPECT_FALSE(host_impl()->HasPendingTree());
  EXPECT_EQ(0u, host_impl()->resource_pool()->GetTotalMemoryUsageForTesting());
  EXPECT_FALSE(layer->GetDamageRect().IsEmpty());

  DrawImage settled_draw_image(
      css_thumbnail, /*use_dark_mode=*/false, SkIRect::MakeWH(640, 360),
      PaintFlags::FilterQuality::kLow, SkM44(), PaintImage::kDefaultFrameIndex,
      host_impl()->GetTargetColorParams(gfx::ContentColorUsage::kSRGB));
  EXPECT_FALSE(
      host_impl()->tile_manager()->checker_image_tracker().ShouldCheckerImage(
          settled_draw_image, WhichTree::ACTIVE_TREE));

  auto render_pass = viz::CompositorRenderPass::Create();
  AppendQuadsData append_quads_data;
  layer->WillDraw(DRAW_MODE_HARDWARE, nullptr);
  layer->AppendQuads(AppendQuadsContext{DRAW_MODE_HARDWARE, {}, false},
                     render_pass.get(), &append_quads_data);
  layer->DidDraw(nullptr);
  EXPECT_EQ(0, append_quads_data.num_missing_tiles);
  ASSERT_EQ(1u, render_pass->quad_list.size());
  EXPECT_EQ(viz::DrawQuad::Material::kPictureContent,
            render_pass->quad_list.front()->material);
  const auto* picture_quad =
      viz::PictureDrawQuad::MaterialCast(render_pass->quad_list.front());
  ASSERT_NE(nullptr, picture_quad->direct_picture_images);
  EXPECT_EQ(1u, picture_quad->direct_picture_images->image_bindings.size());
}

// Verifies the user experience on a YouTube TV page when a continuous UI
// loading spinner animates on its own layer while a stationary shelf row
// finishes decoding a cold 640x360 CSS background-image thumbnail
// (DecodingMode::kSync, >= 24 kB): the unrelated spinner animation does not
// starve the static shelf's checker invalidation or force an impl-side
// pending tree, allowing the static shelf to bind the uploaded thumbnail
// directly into viz::PictureDrawQuad while the spinner keeps drawing its
// cached viz::TileDrawQuad texture.
TEST_F(CobaltDirectPictureQuadCheckerTest,
       UnrelatedAnimatingLayerDoesNotBlockStaticLayerCheckerDrain) {
  const gfx::Size kViewportSize(1920, 1080);
  const gfx::Size kShelfSize(640, 360);
  const gfx::Size kSpinnerSize(120, 120);
  host_impl()->active_tree()->SetDeviceViewportRect(gfx::Rect(kViewportSize));

  const PaintImage::Id image_id = PaintImage::GetNextId();
  PaintImage css_thumbnail =
      PaintImageBuilder::WithDefault()
          .set_id(image_id)
          .set_paint_image_generator(CreatePaintImageGenerator(kShelfSize))
          .set_animation_type(PaintImage::AnimationType::kStatic)
          .set_completion_state(PaintImage::CompletionState::kDone)
          .set_decoding_mode(PaintImage::DecodingMode::kSync)
          .TakePaintImage();

  FakeRecordingSource shelf_recording(kShelfSize);
  PaintFlags bg_flags;
  bg_flags.setColor(SK_ColorDKGRAY);
  shelf_recording.add_draw_rect_with_flags(gfx::Rect(kShelfSize), bg_flags);
  shelf_recording.add_draw_image(css_thumbnail, gfx::Point(0, 0));
  shelf_recording.Rerecord();
  auto shelf_raster = base::MakeRefCounted<FakeRasterSource>(shelf_recording);
  auto spinner_raster = CreateNonSolidRasterSource(kSpinnerSize);

  SetupPendingTree(shelf_raster);
  LayerTreeImpl* pending_tree = host_impl()->pending_tree();
  pending_tree->SetDeviceViewportRect(gfx::Rect(kViewportSize));

  FakePictureLayerImpl* pending_shelf = pending_layer();
  pending_shelf->SetBounds(kShelfSize);
  pending_shelf->SetDrawsContent(true);
  CreateTransformNode(pending_shelf);
  CreateEffectNode(pending_shelf);

  FakePictureLayerImpl* pending_spinner =
      AddLayer<FakePictureLayerImpl>(pending_tree, spinner_raster);
  pending_spinner->SetBounds(kSpinnerSize);
  pending_spinner->SetDrawsContent(true);
  const int spinner_layer_id = pending_spinner->id();
  CopyProperties(pending_shelf, pending_spinner);
  TransformNode& spinner_transform = CreateTransformNode(pending_spinner);
  spinner_transform.element_id = ElementId(9101);
  spinner_transform.has_potential_animation = true;
  spinner_transform.is_currently_animating = true;
  CreateEffectNode(pending_spinner);

  scoped_refptr<AnimationTimeline> timeline =
      AnimationTimeline::Create(AnimationIdProvider::NextTimelineId());
  host_impl()->animation_host()->AddAnimationTimeline(timeline);
  auto spinner_anim = Animation::Create(AnimationIdProvider::NextAnimationId());
  timeline->AttachAnimation(spinner_anim);
  spinner_anim->AttachElement(ElementId(9101));
  auto spinner_curve = gfx::KeyframedTransformAnimationCurve::Create();
  gfx::TransformOperations from;
  from.AppendRotate(0.f, 0.f, 1.f, 0.f);
  gfx::TransformOperations to;
  to.AppendRotate(0.f, 0.f, 1.f, 360.f);
  spinner_curve->AddKeyframe(
      gfx::TransformKeyframe::Create(base::TimeDelta(), from, nullptr));
  spinner_curve->AddKeyframe(
      gfx::TransformKeyframe::Create(base::Seconds(1), to, nullptr));
  auto spinner_model = KeyframeModel::Create(
      std::move(spinner_curve), AnimationIdProvider::NextKeyframeModelId(),
      AnimationIdProvider::NextGroupId(),
      KeyframeModel::TargetPropertyId(TargetProperty::TRANSFORM));
  spinner_model->set_iterations(std::numeric_limits<double>::infinity());
  spinner_anim->AddKeyframeModel(std::move(spinner_model));

  pending_tree->property_trees()->set_needs_rebuild(false);
  UpdateDrawProperties(pending_tree);
  ActivateTree();

  host_impl()->UpdateImageDecodingHints(
      {{image_id, PaintImage::DecodingMode::kSync}});

  LayerTreeImpl* tree = host_impl()->active_tree();
  FakePictureLayerImpl* shelf_layer = active_layer();
  auto* spinner_layer =
      static_cast<FakePictureLayerImpl*>(tree->LayerById(spinner_layer_id));
  ASSERT_NE(nullptr, spinner_layer);
  shelf_layer->set_gpu_raster_max_texture_size(kViewportSize);
  spinner_layer->set_gpu_raster_max_texture_size(kViewportSize);
  UpdateDrawProperties(tree);

  ASSERT_TRUE(host_impl()->mutator_host()->NeedsTickAnimations());
  ASSERT_FALSE(shelf_layer->HighResTiling()->is_caching_in_texture());
  ASSERT_TRUE(spinner_layer->HighResTiling()->is_caching_in_texture());

  ManagedMemoryPolicy policy(
      64 * 1024 * 1024, gpu::MemoryAllocation::CUTOFF_ALLOW_EVERYTHING, 64);
  host_impl()->SetMemoryPolicy(policy);
  host_impl()->SetTreePriority(SAME_PRIORITY_FOR_BOTH_TREES);
  host_impl()->client()->reset_did_request_impl_side_invalidation();

  // 1. Initial PrepareTiles: spinner rasterizes its cached texture tile while
  // the stationary shelf checkers css_thumbnail onto CheckerImageTracker.
  host_impl()->PrepareTiles();
  task_graph_runner()->RunTasksUntilIdleForTest();
  host_impl()->tile_manager()->PrepareToDraw();
  shelf_layer->ResetChangeTracking();
  ASSERT_TRUE(shelf_layer->GetDamageRect().IsEmpty());

  // 2. Flush the async worker decode while spinner_layer continues animating:
  // RequestImplSideInvalidationForCheckerImagedTiles schedules PrepareTiles
  // without requesting a pending tree, and the subsequent PrepareTiles drains
  // the static shelf's checker invalidation directly into PICTURE_QUAD_MODE.
  base::RunLoop().RunUntilIdle();
  EXPECT_TRUE(host_impl()->prepare_tiles_needed());
  host_impl()->PrepareTiles();
  task_graph_runner()->RunTasksUntilIdleForTest();
  host_impl()->tile_manager()->PrepareToDraw();
  base::RunLoop().RunUntilIdle();

  EXPECT_TRUE(host_impl()->mutator_host()->NeedsTickAnimations());
  EXPECT_FALSE(host_impl()->client()->did_request_impl_side_invalidation());
  EXPECT_FALSE(host_impl()->HasPendingTree());
  EXPECT_FALSE(host_impl()->tile_manager()->HasPendingCheckerInvalidations());
  EXPECT_FALSE(host_impl()
                   ->tile_manager()
                   ->checker_image_tracker()
                   .has_locked_decodes_for_testing());
  EXPECT_FALSE(shelf_layer->GetDamageRect().IsEmpty());
  EXPECT_TRUE(spinner_layer->HighResTiling()->is_caching_in_texture());

  auto shelf_pass = viz::CompositorRenderPass::Create();
  AppendQuadsData shelf_quads_data;
  shelf_layer->WillDraw(DRAW_MODE_HARDWARE, nullptr);
  shelf_layer->AppendQuads(AppendQuadsContext{DRAW_MODE_HARDWARE, {}, false},
                           shelf_pass.get(), &shelf_quads_data);
  shelf_layer->DidDraw(nullptr);
  EXPECT_EQ(0, shelf_quads_data.num_missing_tiles);
  ASSERT_EQ(1u, shelf_pass->quad_list.size());
  EXPECT_EQ(viz::DrawQuad::Material::kPictureContent,
            shelf_pass->quad_list.front()->material);
  const auto* picture_quad =
      viz::PictureDrawQuad::MaterialCast(shelf_pass->quad_list.front());
  ASSERT_NE(nullptr, picture_quad->direct_picture_images);
  EXPECT_EQ(1u, picture_quad->direct_picture_images->image_bindings.size());

  auto spinner_pass = viz::CompositorRenderPass::Create();
  AppendQuadsData spinner_quads_data;
  spinner_layer->WillDraw(DRAW_MODE_HARDWARE, nullptr);
  spinner_layer->AppendQuads(AppendQuadsContext{DRAW_MODE_HARDWARE, {}, false},
                             spinner_pass.get(), &spinner_quads_data);
  spinner_layer->DidDraw(nullptr);
  EXPECT_EQ(0, spinner_quads_data.num_missing_tiles);
  ASSERT_EQ(1u, spinner_pass->quad_list.size());
  EXPECT_EQ(viz::DrawQuad::Material::kTiledContent,
            spinner_pass->quad_list.front()->material);
}

// Verifies the user experience during GPU context or LayerTreeFrameSink loss
// while direct-picture image uploads are in flight: releasing the frame sink
// immediately unrefs all locked direct images before clearing ImageDecodeCache
// and invalidates any pending SignalSyncToken callback so a stale GPU callback
// arriving after re-initialization cannot corrupt the new frame sink.
TEST_F(CobaltDirectPictureQuadCheckerTest,
       FrameSinkLossCleansUpLockedImagesAndInvalidatesPendingSyncToken) {
  const gfx::Size kViewportSize(1920, 1080);
  const gfx::Size kShelfSize(640, 360);
  host_impl()->active_tree()->SetDeviceViewportRect(gfx::Rect(kViewportSize));

  const PaintImage::Id image_id = PaintImage::GetNextId();
  PaintImage thumbnail =
      PaintImageBuilder::WithDefault()
          .set_id(image_id)
          .set_paint_image_generator(CreatePaintImageGenerator(kShelfSize))
          .set_animation_type(PaintImage::AnimationType::kStatic)
          .set_completion_state(PaintImage::CompletionState::kDone)
          .TakePaintImage();

  FakeRecordingSource recording(kShelfSize);
  PaintFlags bg_flags;
  bg_flags.setColor(SK_ColorDKGRAY);
  recording.add_draw_rect_with_flags(gfx::Rect(kShelfSize), bg_flags);
  recording.add_draw_image(thumbnail, gfx::Point(0, 0));
  recording.Rerecord();
  auto raster_source = base::MakeRefCounted<FakeRasterSource>(recording);

  SetupPendingTree(raster_source);
  host_impl()->pending_tree()->SetDeviceViewportRect(gfx::Rect(kViewportSize));
  pending_layer()->SetBounds(kShelfSize);
  pending_layer()->SetDrawsContent(true);
  CreateTransformNode(pending_layer());
  CreateEffectNode(pending_layer());
  UpdateDrawProperties(host_impl()->pending_tree());
  ActivateTree();

  LayerTreeImpl* tree = host_impl()->active_tree();
  FakePictureLayerImpl* layer = active_layer();
  layer->set_gpu_raster_max_texture_size(kViewportSize);
  UpdateDrawProperties(tree);

  ManagedMemoryPolicy policy(
      64 * 1024 * 1024, gpu::MemoryAllocation::CUTOFF_ALLOW_EVERYTHING, 64);
  host_impl()->SetMemoryPolicy(policy);
  host_impl()->SetTreePriority(SAME_PRIORITY_FOR_BOTH_TREES);

  // Prevent immediate registry registration and defer SignalSyncToken so the
  // coordinator enters the waiting-on-worker-GPU-commands state with locked
  // direct images and a pending SyncToken callback.
  ASSERT_NE(nullptr, compositor_context_support_);
  ASSERT_NE(nullptr, worker_context_support_);
  compositor_context_support_->set_defer_signal_sync_token(true);
  worker_context_support_->set_suppress_registry_registration(true);
  host_impl()->tile_manager()->SetCheckerImagingForceDisabled(true);

  host_impl()->PrepareTiles();
  task_graph_runner()->RunTasksUntilIdleForTest();
  host_impl()->tile_manager()->PrepareToDraw();
  base::RunLoop().RunUntilIdle();

  const DirectPictureTileCoordinator* coordinator =
      host_impl()->tile_manager()->direct_picture_coordinator_for_testing();
  ASSERT_NE(nullptr, coordinator);
  EXPECT_TRUE(coordinator->HasLockedImages());
  EXPECT_EQ(1u, compositor_context_support_->deferred_callback_count());
  EXPECT_TRUE(
      compositor_context_support_->last_signaled_sync_token().verified_flush());

  // Retain the old compositor context provider across ReleaseLayerTreeFrameSink
  // so we can fire its deferred SyncToken callback after re-initializing a new
  // frame sink and verify CleanUp() invalidated the stale weak callback.
  DeferringSyncTokenContextSupport* old_support =
      compositor_context_support_.get();
  scoped_refptr<viz::RasterContextProvider> retained_compositor_context(
      host_impl()->layer_tree_frame_sink()->context_provider());

  compositor_context_support_ = nullptr;
  worker_context_support_ = nullptr;
  host_impl()->ReleaseLayerTreeFrameSink();
  EXPECT_FALSE(coordinator->HasLockedImages());
  EXPECT_FALSE(coordinator->HasPendingDirectPictureImageUpdates());

  auto replacement_sink = CreateLayerTreeFrameSink();
  ASSERT_TRUE(host_impl()->InitializeFrameSink(replacement_sink.get()));
  host_impl()->SetMemoryPolicy(policy);
  layer->ResetChangeTracking();

  // Firing the stale SyncToken callback from the lost frame sink must be a
  // no-op (invalidated weak pointer) and must not damage the active layer.
  old_support->RunDeferredCallbacks();
  EXPECT_TRUE(layer->GetDamageRect().IsEmpty());

  retained_compositor_context.reset();
  // Release replacement sink before its local unique_ptr goes out of scope.
  compositor_context_support_ = nullptr;
  worker_context_support_ = nullptr;
  host_impl()->ReleaseLayerTreeFrameSink();
}

// Verifies the user experience when the TV app is concealed/backgrounded
// (SetVisible(false), switching TileMemoryLimitPolicy to ALLOW_NOTHING) while
// direct-mode shelves have locked decoded thumbnails: ProcessDirectPictureTiles
// releases all direct_picture_locked_images_ and skips scheduling new decode
// work while invisible, then cleanly re-locks thumbnails when foregrounded.
TEST_F(CobaltDirectPictureQuadCheckerTest,
       SetVisibleFalseUnlocksDirectPictureImagesAndSkipsScheduling) {
  const gfx::Size kViewportSize(1920, 1080);
  const gfx::Size kShelfSize(640, 360);
  host_impl()->active_tree()->SetDeviceViewportRect(gfx::Rect(kViewportSize));

  const PaintImage::Id image_id = PaintImage::GetNextId();
  PaintImage thumbnail =
      PaintImageBuilder::WithDefault()
          .set_id(image_id)
          .set_paint_image_generator(CreatePaintImageGenerator(kShelfSize))
          .set_animation_type(PaintImage::AnimationType::kStatic)
          .set_completion_state(PaintImage::CompletionState::kDone)
          .TakePaintImage();

  FakeRecordingSource recording(kShelfSize);
  PaintFlags bg_flags;
  bg_flags.setColor(SK_ColorDKGRAY);
  recording.add_draw_rect_with_flags(gfx::Rect(kShelfSize), bg_flags);
  recording.add_draw_image(thumbnail, gfx::Point(0, 0));
  recording.Rerecord();
  auto raster_source = base::MakeRefCounted<FakeRasterSource>(recording);

  SetupPendingTree(raster_source);
  host_impl()->pending_tree()->SetDeviceViewportRect(gfx::Rect(kViewportSize));
  pending_layer()->SetBounds(kShelfSize);
  pending_layer()->SetDrawsContent(true);
  CreateTransformNode(pending_layer());
  CreateEffectNode(pending_layer());
  UpdateDrawProperties(host_impl()->pending_tree());
  ActivateTree();

  LayerTreeImpl* tree = host_impl()->active_tree();
  FakePictureLayerImpl* layer = active_layer();
  layer->set_gpu_raster_max_texture_size(kViewportSize);
  UpdateDrawProperties(tree);

  ManagedMemoryPolicy policy(
      64 * 1024 * 1024, gpu::MemoryAllocation::CUTOFF_ALLOW_EVERYTHING, 64);
  host_impl()->SetMemoryPolicy(policy);
  host_impl()->SetTreePriority(SAME_PRIORITY_FOR_BOTH_TREES);
  host_impl()->tile_manager()->SetCheckerImagingForceDisabled(true);

  host_impl()->PrepareTiles();
  task_graph_runner()->RunTasksUntilIdleForTest();
  host_impl()->tile_manager()->PrepareToDraw();
  base::RunLoop().RunUntilIdle();

  const DirectPictureTileCoordinator* coordinator =
      host_impl()->tile_manager()->direct_picture_coordinator_for_testing();
  ASSERT_NE(nullptr, coordinator);
  EXPECT_TRUE(coordinator->HasLockedImages());

  // Backgrounding sets ALLOW_NOTHING and calls PrepareTiles(): direct-picture
  // locked images must be unreffed immediately so the image decode cache can
  // reclaim memory while hidden, without queuing new decode tasks.
  host_impl()->SetVisible(false);
  EXPECT_FALSE(coordinator->HasLockedImages());
  EXPECT_FALSE(coordinator->HasPendingDirectPictureImageUpdates());

  // Additional PrepareTiles() while invisible must keep images unlocked.
  host_impl()->PrepareTiles();
  EXPECT_FALSE(coordinator->HasLockedImages());
  EXPECT_FALSE(coordinator->HasPendingDirectPictureImageUpdates());

  // Returning to foreground restores normal direct-picture image locking.
  host_impl()->SetVisible(true);
  host_impl()->PrepareTiles();
  task_graph_runner()->RunTasksUntilIdleForTest();
  host_impl()->tile_manager()->PrepareToDraw();
  base::RunLoop().RunUntilIdle();
  EXPECT_TRUE(coordinator->HasLockedImages());
}

class CobaltDirectPictureQuadSmallPersistentCacheTest
    : public CobaltDirectPictureQuadCheckerTest {
 protected:
  LayerTreeSettings CreateSettings() override {
    LayerTreeSettings settings =
        CobaltDirectPictureQuadCheckerTest::CreateSettings();
    settings.decoded_image_persistent_cache_budget_count = 2;
    return settings;
  }
};

// Verifies the user experience on a TV device with a small persistent
// decoded-image cache cap when a visible YouTube TV shelf with an already
// uploaded 640x360 CSS thumbnail scrolls across the screen while offscreen or
// incoming thumbnails churn through GpuImageDecodeCache: keeping visible
// animating direct-mode images pinned in direct_picture_locked_images_ prevents
// persistent-cache eviction mid-scroll so the shelf switches straight back to
// viz::PictureDrawQuad on settle with 0 bytes in ResourcePool and no settle
// re-checkering or lingering handoff tile texture.
TEST_F(
    CobaltDirectPictureQuadSmallPersistentCacheTest,
    RetainsVisibleShelfImagesInCacheDuringScrollAnimationWithoutSettleRechecker) {
  const gfx::Size kViewportSize(1920, 1080);
  const gfx::Size kShelfSize(640, 360);
  host_impl()->active_tree()->SetDeviceViewportRect(gfx::Rect(kViewportSize));

  const PaintImage::Id shelf_image_id = PaintImage::GetNextId();
  PaintImage shelf_thumbnail =
      PaintImageBuilder::WithDefault()
          .set_id(shelf_image_id)
          .set_paint_image_generator(CreatePaintImageGenerator(kShelfSize))
          .set_animation_type(PaintImage::AnimationType::kStatic)
          .set_completion_state(PaintImage::CompletionState::kDone)
          .set_decoding_mode(PaintImage::DecodingMode::kSync)
          .TakePaintImage();

  FakeRecordingSource recording(kShelfSize);
  PaintFlags bg_flags;
  bg_flags.setColor(SK_ColorDKGRAY);
  recording.add_draw_rect_with_flags(gfx::Rect(kShelfSize), bg_flags);
  recording.add_draw_image(shelf_thumbnail, gfx::Point(0, 0));
  recording.Rerecord();
  auto raster_source = base::MakeRefCounted<FakeRasterSource>(recording);

  SetupPendingTree(raster_source);
  LayerTreeImpl* pending_tree = host_impl()->pending_tree();
  pending_tree->SetDeviceViewportRect(gfx::Rect(kViewportSize));
  FakePictureLayerImpl* pending_shelf = pending_layer();
  pending_shelf->SetBounds(kShelfSize);
  pending_shelf->SetDrawsContent(true);
  TransformNode& pending_transform = CreateTransformNode(pending_shelf);
  const int transform_node_id = pending_transform.id;
  pending_transform.element_id = ElementId(9201);
  CreateEffectNode(pending_shelf);
  pending_tree->property_trees()->set_needs_rebuild(false);
  UpdateDrawProperties(pending_tree);
  ActivateTree();

  host_impl()->UpdateImageDecodingHints(
      {{shelf_image_id, PaintImage::DecodingMode::kSync}});

  LayerTreeImpl* tree = host_impl()->active_tree();
  FakePictureLayerImpl* shelf_layer = active_layer();
  shelf_layer->set_gpu_raster_max_texture_size(kViewportSize);
  UpdateDrawProperties(tree);

  ManagedMemoryPolicy policy(
      64 * 1024 * 1024, gpu::MemoryAllocation::CUTOFF_ALLOW_EVERYTHING, 64);
  host_impl()->SetMemoryPolicy(policy);
  host_impl()->SetTreePriority(SAME_PRIORITY_FOR_BOTH_TREES);

  // 1. Stationary shelf: decode and upload shelf_thumbnail into
  // PICTURE_QUAD_MODE.
  host_impl()->PrepareTiles();
  base::RunLoop().RunUntilIdle();
  host_impl()->PrepareTiles();
  task_graph_runner()->RunTasksUntilIdleForTest();
  host_impl()->tile_manager()->PrepareToDraw();
  base::RunLoop().RunUntilIdle();

  ASSERT_FALSE(shelf_layer->HighResTiling()->is_caching_in_texture());
  ASSERT_EQ(0u, host_impl()->resource_pool()->memory_usage_bytes());
  ASSERT_FALSE(host_impl()->tile_manager()->HasPendingCheckerInvalidations());

  // 2. Start a compositor scroll animation on shelf_layer and finish
  // rasterizing its temporary TileDrawQuad texture (which releases the
  // per-raster-task image reference).
  scoped_refptr<AnimationTimeline> timeline =
      AnimationTimeline::Create(AnimationIdProvider::NextTimelineId());
  host_impl()->animation_host()->AddAnimationTimeline(timeline);
  AddAnimatedTransformToElementWithAnimation(ElementId(9201), timeline, 0.3, 0,
                                             -120);
  TransformTree& transform_tree =
      tree->property_trees()->transform_tree_mutable();
  TransformNode* shelf_transform = transform_tree.Node(transform_node_id);
  shelf_transform->has_potential_animation = true;
  shelf_transform->is_currently_animating = true;
  transform_tree.set_needs_update(true);
  tree->set_needs_update_draw_properties();
  UpdateDrawProperties(tree);
  ASSERT_TRUE(shelf_layer->HighResTiling()->is_caching_in_texture());

  host_impl()->PrepareTiles();
  task_graph_runner()->RunTasksUntilIdleForTest();
  host_impl()->tile_manager()->PrepareToDraw();
  EXPECT_GT(host_impl()->resource_pool()->memory_usage_bytes(), 0u);

  // 3. Churn three additional 640x360 thumbnails through GpuImageDecodeCache
  // while persistent_cache_ is capped at 2 unreferenced items.
  ImageDecodeCache* decode_cache = host_impl()->GetImageDecodeCache();
  ASSERT_NE(nullptr, decode_cache);
  const ImageDecodeCache::ClientId extra_client_id =
      decode_cache->GenerateClientId();
  for (int i = 0; i < 3; ++i) {
    PaintImage churn_paint_image =
        PaintImageBuilder::WithDefault()
            .set_id(PaintImage::GetNextId())
            .set_paint_image_generator(CreatePaintImageGenerator(kShelfSize))
            .set_animation_type(PaintImage::AnimationType::kStatic)
            .set_completion_state(PaintImage::CompletionState::kDone)
            .TakePaintImage();
    DrawImage churn_draw_image(
        churn_paint_image, /*use_dark_mode=*/false,
        SkIRect::MakeWH(kShelfSize.width(), kShelfSize.height()),
        PaintFlags::FilterQuality::kLow, SkM44(),
        PaintImage::kDefaultFrameIndex, TargetColorParams());
    ImageDecodeCache::TaskResult task_result =
        decode_cache->GetTaskForImageAndRef(
            extra_client_id, churn_draw_image,
            ImageDecodeCache::TracingInfo(1, TilePriority::NOW));
    ASSERT_TRUE(task_result.need_unref);
    if (task_result.task) {
      for (auto& dep : task_result.task->dependencies()) {
        TestTileTaskRunner::ProcessTask(dep.get());
      }
      TestTileTaskRunner::ProcessTask(task_result.task.get());
    }
    decode_cache->UnrefImage(churn_draw_image);
    base::RunLoop().RunUntilIdle();
  }

  // 4. Settle the scroll animation: because shelf_thumbnail remained pinned in
  // direct_picture_locked_images_ during the animation, PrepareTiles switches
  // immediately to PICTURE_QUAD_MODE and frees the temporary ResourcePool
  // texture on the exact settle frame without re-checkering.
  host_impl()->animation_host()->RemoveAnimationTimeline(timeline);
  shelf_transform = transform_tree.Node(transform_node_id);
  shelf_transform->local.MakeIdentity();
  shelf_transform->local.Translate(0.f, -120.f);
  shelf_transform->needs_local_transform_update = true;
  shelf_transform->SetTransformChanged(DamageReason::kUntracked);
  shelf_transform->has_potential_animation = false;
  shelf_transform->is_currently_animating = false;
  transform_tree.set_needs_update(true);
  tree->set_needs_update_draw_properties();

  const viz::BeginFrameArgs prev_args = tree->CurrentBeginFrameArgs();
  host_impl()->DidFinishImplFrame(prev_args);
  host_impl()->WillBeginImplFrame(viz::CreateBeginFrameArgsForTesting(
      BEGINFRAME_FROM_HERE, 0, 2,
      prev_args.frame_time + base::Milliseconds(350)));
  UpdateDrawProperties(tree);
  ASSERT_FALSE(shelf_layer->HighResTiling()->is_caching_in_texture());

  host_impl()->PrepareTiles();
  EXPECT_EQ(0u, host_impl()->resource_pool()->memory_usage_bytes());
  EXPECT_FALSE(host_impl()->tile_manager()->HasPendingCheckerInvalidations());

  auto settle_pass = viz::CompositorRenderPass::Create();
  AppendQuadsData settle_quads_data;
  shelf_layer->WillDraw(DRAW_MODE_HARDWARE, nullptr);
  shelf_layer->AppendQuads(AppendQuadsContext{DRAW_MODE_HARDWARE, {}, false},
                           settle_pass.get(), &settle_quads_data);
  shelf_layer->DidDraw(nullptr);
  EXPECT_EQ(0, settle_quads_data.num_missing_tiles);
  ASSERT_EQ(1u, settle_pass->quad_list.size());
  EXPECT_EQ(viz::DrawQuad::Material::kPictureContent,
            settle_pass->quad_list.front()->material);
  const auto* picture_quad =
      viz::PictureDrawQuad::MaterialCast(settle_pass->quad_list.front());
  ASSERT_NE(nullptr, picture_quad->direct_picture_images);
  EXPECT_EQ(1u, picture_quad->direct_picture_images->image_bindings.size());
}

class CobaltSingleTileVisibleTest : public CobaltDirectPictureQuadModeTest {
 public:
  CobaltSingleTileVisibleTest() {
    use_direct_picture_quads_when_static_ = false;
  }
};

// Verifies the user experience during a compositor-driven vertical scroll
// transition with nested animated TransformNodes on a 1920x1080 viewport:
// at frame 0 of the transition, incoming strip tiles on a tall container
// (1920x1557) and the merged tile of an initially offscreen incoming row
// (1920x705 at y = 1410) are immediately queued by TilingSetRasterQueueAll at
// TilePriority::NOW without blocking tree activation or draw, mid-animation
// commits do not overwrite already-rasterized lookahead tiles on activation,
// AppendQuads reports zero missing tiles when the row enters the viewport, a
// row two shelves down (y = 2115) allocates zero tiles, and scrolled-past
// strip tiles are evicted as soon as the transition finishes.
TEST_F(
    CobaltSingleTileVisibleTest,
    ActiveTransformAnimationTrajectoryPreRastersDestinationAndEvictsAfterScroll) {
  const gfx::Size kViewportSize(1920, 1080);
  const gfx::Size kContainerSize(1920, 1557);
  const gfx::Size kShelfSize(1920, 705);

  auto container_raster = FakeRasterSource::CreateFilled(kContainerSize);
  auto shelf_raster = FakeRasterSource::CreateFilled(kShelfSize);
  SetupPendingTree(container_raster);
  LayerTreeImpl* pending_tree = host_impl()->pending_tree();
  pending_tree->SetDeviceViewportRect(gfx::Rect(kViewportSize));

  FakePictureLayerImpl* pending_container = pending_layer();
  pending_container->SetBounds(kContainerSize);
  pending_container->SetDrawsContent(true);
  pending_container->set_gpu_raster_max_texture_size(kViewportSize);

  FakePictureLayerImpl* pending_incoming_shelf =
      AddLayer<FakePictureLayerImpl>(pending_tree, shelf_raster);
  pending_incoming_shelf->SetBounds(kShelfSize);
  pending_incoming_shelf->SetDrawsContent(true);
  pending_incoming_shelf->set_gpu_raster_max_texture_size(kViewportSize);
  const int incoming_shelf_id = pending_incoming_shelf->id();

  FakePictureLayerImpl* pending_far_shelf =
      AddLayer<FakePictureLayerImpl>(pending_tree, shelf_raster);
  pending_far_shelf->SetBounds(kShelfSize);
  pending_far_shelf->SetDrawsContent(true);
  pending_far_shelf->set_gpu_raster_max_texture_size(kViewportSize);
  const int far_shelf_id = pending_far_shelf->id();

  // Build nested TransformNodes: outer (-400 px) -> inner (-305 px) = -705 px.
  TransformNode& pending_outer = CreateTransformNode(pending_container);
  const int outer_node_id = pending_outer.id;
  pending_outer.element_id = ElementId(9001);
  pending_outer.has_potential_animation = true;
  pending_outer.is_currently_animating = true;

  TransformTree& pending_transform_tree =
      pending_tree->property_trees()->transform_tree_mutable();
  int inner_node_id =
      pending_transform_tree.Insert(TransformNode(), outer_node_id);
  TransformNode* pending_inner = pending_transform_tree.Node(inner_node_id);
  pending_inner->element_id = ElementId(9002);
  pending_inner->has_potential_animation = true;
  pending_inner->is_currently_animating = true;
  pending_transform_tree.set_needs_update(true);

  pending_container->SetTransformTreeIndex(inner_node_id);
  CopyProperties(pending_container, pending_incoming_shelf);
  pending_incoming_shelf->SetOffsetToTransformParent(
      gfx::Vector2dF(0.f, 1410.f));
  CopyProperties(pending_container, pending_far_shelf);
  pending_far_shelf->SetOffsetToTransformParent(gfx::Vector2dF(0.f, 2115.f));

  scoped_refptr<AnimationTimeline> timeline =
      AnimationTimeline::Create(AnimationIdProvider::NextTimelineId());
  host_impl()->animation_host()->AddAnimationTimeline(timeline);
  AddAnimatedTransformToElementWithAnimation(ElementId(9001), timeline, 0.3, 0,
                                             -400);
  AddAnimatedTransformToElementWithAnimation(ElementId(9002), timeline, 0.3, 0,
                                             -305);

  pending_tree->property_trees()->set_needs_rebuild(false);
  UpdateDrawProperties(pending_tree);
  ActivateTree();

  ManagedMemoryPolicy policy(
      64 * 1024 * 1024, gpu::MemoryAllocation::CUTOFF_ALLOW_REQUIRED_ONLY, 64);
  host_impl()->SetMemoryPolicy(policy);
  host_impl()->SetTreePriority(SAME_PRIORITY_FOR_BOTH_TREES);

  LayerTreeImpl* tree = host_impl()->active_tree();
  tree->SetDeviceViewportRect(gfx::Rect(kViewportSize));
  FakePictureLayerImpl* container_layer = active_layer();
  auto* incoming_shelf =
      static_cast<FakePictureLayerImpl*>(tree->LayerById(incoming_shelf_id));
  auto* far_offscreen_shelf =
      static_cast<FakePictureLayerImpl*>(tree->LayerById(far_shelf_id));
  UpdateDrawProperties(tree);

  // 1. Tall container (1920x1557 -> 6 strips of 1920x288):
  // TilingSetRasterQueueAll visits both visible strips 0..3 and incoming
  // lookahead strips 4..5 at TilePriority::NOW without blocking activation or
  // draw.
  PictureLayerTiling* container_tiling = container_layer->HighResTiling();
  ASSERT_NE(nullptr, container_tiling);
  EXPECT_EQ(gfx::Size(1920, 288), container_tiling->tile_size());
  Tile* incoming_strip_4 = container_tiling->TileAt(0, 4);
  Tile* incoming_strip_5 = container_tiling->TileAt(0, 5);
  ASSERT_NE(nullptr, incoming_strip_4);
  ASSERT_NE(nullptr, incoming_strip_5);

  std::unique_ptr<TilingSetRasterQueueAll> container_queue =
      TilingSetRasterQueueAll::Create(
          container_layer->picture_layer_tiling_set(),
          /*prioritize_low_res=*/false,
          container_layer->contributes_to_drawn_render_surface());
  ASSERT_NE(nullptr, container_queue);
  std::set<const Tile*> queued_container_now_tiles;
  while (!container_queue->IsEmpty()) {
    const PrioritizedTile& pt = container_queue->Top();
    if (pt.priority().priority_bin == TilePriority::NOW) {
      queued_container_now_tiles.insert(pt.tile());
      if (pt.tile() == incoming_strip_4 || pt.tile() == incoming_strip_5) {
        EXPECT_GT(pt.priority().distance_to_visible, 0.f);
        EXPECT_TRUE(container_tiling->IsSkewportLookaheadTile(pt.tile()));
      } else {
        EXPECT_EQ(0.f, pt.priority().distance_to_visible);
      }
    }
    container_queue->Pop();
  }
  EXPECT_EQ(6u, queued_container_now_tiles.size());
  EXPECT_TRUE(queued_container_now_tiles.contains(incoming_strip_4));
  EXPECT_TRUE(queued_container_now_tiles.contains(incoming_strip_5));
  EXPECT_FALSE(incoming_strip_4->required_for_activation());
  EXPECT_FALSE(incoming_strip_4->required_for_draw());

  // 2. Initially offscreen incoming shelf (y = 1410 -> y = 705) pre-creates its
  // merged 4px-aligned 1920x708 tile at t = 0 ms, TilingSetRasterQueueAll
  // schedules it at TilePriority::NOW (not latching all_tiles_done), and
  // TilingSetRasterQueueRequired remains empty for both activation and draw.
  EXPECT_TRUE(incoming_shelf->visible_layer_rect().IsEmpty());
  PictureLayerTiling* incoming_tiling = incoming_shelf->HighResTiling();
  ASSERT_NE(nullptr, incoming_tiling);
  EXPECT_EQ(gfx::Size(1920, 708), incoming_tiling->tile_size());
  Tile* precreated_shelf_tile = incoming_tiling->TileAt(0, 0);
  ASSERT_NE(nullptr, precreated_shelf_tile);
  EXPECT_FALSE(incoming_tiling->all_tiles_done());

  std::unique_ptr<TilingSetRasterQueueAll> incoming_queue =
      TilingSetRasterQueueAll::Create(
          incoming_shelf->picture_layer_tiling_set(),
          /*prioritize_low_res=*/false,
          incoming_shelf->contributes_to_drawn_render_surface());
  ASSERT_NE(nullptr, incoming_queue);
  ASSERT_FALSE(incoming_queue->IsEmpty());
  EXPECT_EQ(precreated_shelf_tile, incoming_queue->Top().tile());
  EXPECT_EQ(TilePriority::NOW, incoming_queue->Top().priority().priority_bin);
  EXPECT_GT(incoming_queue->Top().priority().distance_to_visible, 0.f);
  EXPECT_TRUE(incoming_tiling->IsSkewportLookaheadTile(precreated_shelf_tile));
  EXPECT_TRUE(incoming_queue->Top().should_decode_checkered_images_for_tile());
  EXPECT_FALSE(incoming_queue->Top().is_process_for_images_only());
  EXPECT_FALSE(precreated_shelf_tile->required_for_activation());
  EXPECT_FALSE(precreated_shelf_tile->required_for_draw());
  incoming_queue->Pop();
  EXPECT_TRUE(incoming_queue->IsEmpty());

  std::unique_ptr<TilingSetRasterQueueRequired> required_activation_queue =
      TilingSetRasterQueueRequired::Create(
          incoming_shelf->picture_layer_tiling_set(),
          RasterTilePriorityQueue::Type::REQUIRED_FOR_ACTIVATION);
  EXPECT_TRUE(!required_activation_queue ||
              required_activation_queue->IsEmpty());
  std::unique_ptr<TilingSetRasterQueueRequired> required_draw_queue =
      TilingSetRasterQueueRequired::Create(
          incoming_shelf->picture_layer_tiling_set(),
          RasterTilePriorityQueue::Type::REQUIRED_FOR_DRAW);
  EXPECT_TRUE(!required_draw_queue || required_draw_queue->IsEmpty());

  // 3. Two-shelves-down row (y = 2115 -> y = 1410, still > 1080) creates 0
  // tiles.
  if (PictureLayerTiling* far_tiling = far_offscreen_shelf->HighResTiling()) {
    EXPECT_TRUE(far_tiling->AllTilesForTesting().empty());
  }

  // 4. Mark the offscreen lookahead tile rasterized on ACTIVE_TREE, then
  // simulate a mid-animation main-thread commit (PENDING_TREE -> ActivateTree)
  // without invalidation: PENDING_TREE must not allocate an unrasterized
  // duplicate tile, ShouldDecodeCheckeredImagesForTile stays enabled on
  // ACTIVE_TREE, and activation preserves the rasterized tile untouched.
  precreated_shelf_tile->draw_info().SetSolidColorForTesting(SkColors::kGreen);
  ASSERT_TRUE(precreated_shelf_tile->draw_info().IsReadyToDraw());

  // Verify TilingSetEvictionQueue also agrees with PENDING_VISIBLE_RECT.
  TilingSetEvictionQueue eviction_queue(
      incoming_shelf->picture_layer_tiling_set(), /*is_drawing_layer=*/false);
  EXPECT_TRUE(eviction_queue.IsEmpty());

  SetupPendingTree(container_raster);
  LayerTreeImpl* mid_pending_tree = host_impl()->pending_tree();
  mid_pending_tree->SetDeviceViewportRect(gfx::Rect(kViewportSize));

  auto* mid_pending_incoming = static_cast<FakePictureLayerImpl*>(
      mid_pending_tree->LayerById(incoming_shelf_id));
  ASSERT_NE(nullptr, mid_pending_incoming);
  mid_pending_incoming->SetRasterSource(shelf_raster, Region());
  mid_pending_incoming->SetNeedsPushProperties();
  mid_pending_tree->set_needs_update_draw_properties();
  UpdateDrawProperties(mid_pending_tree);

  PictureLayerTiling* mid_pending_tiling =
      mid_pending_incoming->HighResTiling();
  ASSERT_NE(nullptr, mid_pending_tiling);
  EXPECT_TRUE(mid_pending_tiling->AllTilesForTesting().empty());
  EXPECT_TRUE(incoming_tiling->ShouldDecodeCheckeredImagesForTile(
      precreated_shelf_tile));

  ActivateTree();
  tree = host_impl()->active_tree();
  container_layer = active_layer();
  incoming_shelf =
      static_cast<FakePictureLayerImpl*>(tree->LayerById(incoming_shelf_id));
  far_offscreen_shelf =
      static_cast<FakePictureLayerImpl*>(tree->LayerById(far_shelf_id));
  container_tiling = container_layer->HighResTiling();
  incoming_tiling = incoming_shelf->HighResTiling();
  ASSERT_EQ(precreated_shelf_tile, incoming_tiling->TileAt(0, 0));
  EXPECT_TRUE(precreated_shelf_tile->draw_info().IsReadyToDraw());

  // 5. Advance transforms to the settled end state (-400 px and -305 px = -705
  // px) and finish the timeline: scrolled-past container strips (0, 0) and
  // (0, 1) evict immediately while the incoming shelf reuses its ready
  // pre-rasterized tile with zero missing tiles in AppendQuads.
  host_impl()->animation_host()->RemoveAnimationTimeline(timeline);
  TransformTree& transform_tree =
      tree->property_trees()->transform_tree_mutable();
  TransformNode* mutable_outer = transform_tree.Node(outer_node_id);
  mutable_outer->local.MakeIdentity();
  mutable_outer->local.Translate(0.f, -400.f);
  mutable_outer->needs_local_transform_update = true;
  mutable_outer->SetTransformChanged(DamageReason::kUntracked);
  mutable_outer->has_potential_animation = false;
  mutable_outer->is_currently_animating = false;

  TransformNode* inner_node = transform_tree.Node(inner_node_id);
  inner_node->local.MakeIdentity();
  inner_node->local.Translate(0.f, -305.f);
  inner_node->needs_local_transform_update = true;
  inner_node->SetTransformChanged(DamageReason::kUntracked);
  inner_node->has_potential_animation = false;
  inner_node->is_currently_animating = false;
  transform_tree.set_needs_update(true);
  tree->set_needs_update_draw_properties();

  const viz::BeginFrameArgs prev_args = tree->CurrentBeginFrameArgs();
  host_impl()->DidFinishImplFrame(prev_args);
  base::TimeTicks end_ticks = prev_args.frame_time + base::Milliseconds(350);
  host_impl()->WillBeginImplFrame(viz::CreateBeginFrameArgsForTesting(
      BEGINFRAME_FROM_HERE, 0, 2, end_ticks));
  UpdateDrawProperties(tree);

  EXPECT_EQ(nullptr, container_tiling->TileAt(0, 0));
  EXPECT_EQ(nullptr, container_tiling->TileAt(0, 1));
  EXPECT_NE(nullptr, container_tiling->TileAt(0, 2));
  EXPECT_EQ(incoming_strip_4, container_tiling->TileAt(0, 4));
  EXPECT_EQ(incoming_strip_5, container_tiling->TileAt(0, 5));
  EXPECT_EQ(precreated_shelf_tile, incoming_tiling->TileAt(0, 0));
  EXPECT_FALSE(incoming_shelf->visible_layer_rect().IsEmpty());

  auto render_pass = viz::CompositorRenderPass::Create();
  AppendQuadsData append_quads_data;
  incoming_shelf->WillDraw(DRAW_MODE_HARDWARE, nullptr);
  incoming_shelf->AppendQuads(AppendQuadsContext{DRAW_MODE_HARDWARE, {}, false},
                              render_pass.get(), &append_quads_data);
  incoming_shelf->DidDraw(nullptr);
  EXPECT_EQ(0, append_quads_data.num_missing_tiles);

  if (PictureLayerTiling* far_tiling = far_offscreen_shelf->HighResTiling()) {
    EXPECT_TRUE(far_tiling->AllTilesForTesting().empty());
  }
}

class CobaltDirectPictureQuadHoldoffTest
    : public CobaltDirectPictureQuadModeTest {
 protected:
  void TearDown() override {
    ClearLayersAndHost();
    holdoff_task_runner_provider_.reset();
    holdoff_task_runner_.reset();
    CobaltDirectPictureQuadModeTest::TearDown();
  }

  LayerTreeSettings CreateSettings() override {
    LayerTreeSettings settings =
        CobaltDirectPictureQuadModeTest::CreateSettings();
    settings.use_occlusion_for_tile_prioritization = true;
    settings.direct_picture_quad_cache_holdoff = base::Milliseconds(400);
    return settings;
  }

  std::unique_ptr<FakeLayerTreeHostImpl> CreateHostImpl(
      const LayerTreeSettings& settings,
      TaskRunnerProvider* /*task_runner_provider*/,
      TaskGraphRunner* task_graph_runner) override {
    holdoff_task_runner_ = base::MakeRefCounted<base::TestMockTimeTaskRunner>();
    holdoff_task_runner_provider_ =
        std::make_unique<FakeImplTaskRunnerProvider>(holdoff_task_runner_);
    auto host = std::make_unique<FakeLayerTreeHostImpl>(
        settings, holdoff_task_runner_provider_.get(), task_graph_runner);
    host->SetDirectTileCacheHoldoffTickClockForTesting(
        holdoff_task_runner_->GetMockTickClock());
    return host;
  }

  scoped_refptr<base::TestMockTimeTaskRunner> holdoff_task_runner_;
  std::unique_ptr<FakeImplTaskRunnerProvider> holdoff_task_runner_provider_;
};

// Verifies the user experience during rapid horizontal tile-to-tile navigation
// across a TV home screen when direct_picture_quad_cache_holdoff is 400 ms:
// animating only the small focus ring caches visible sibling shelf layers in
// TileDrawQuad textures (keeping offscreen shelves uncached at 0 B), retains
// those textures across < 400 ms gaps between consecutive moves without
// re-rasterizing, and automatically evicts all static TileDrawQuad textures
// back to 0 B PictureDrawQuad via the impl-thread timer once 400 ms of idle
// time elapses with no new BeginImplFrame.
TEST_F(CobaltDirectPictureQuadHoldoffTest,
       CachesVisibleSiblingShelvesAcrossInteractionBurstAndEvictsOnIdleTimer) {
  const gfx::Size kViewportSize(1920, 1080);
  const gfx::Size kShelfSize(1920, 300);
  const gfx::Size kFocusSize(320, 180);

  auto shelf_raster = CreateNonSolidRasterSource(kShelfSize);
  auto focus_raster = CreateNonSolidRasterSource(kFocusSize);
  SetupPendingTree(shelf_raster);
  LayerTreeImpl* pending_tree = host_impl()->pending_tree();
  pending_tree->SetDeviceViewportRect(gfx::Rect(kViewportSize));

  FakePictureLayerImpl* pending_shelf = pending_layer();
  pending_shelf->SetBounds(kShelfSize);
  pending_shelf->SetDrawsContent(true);
  pending_shelf->set_gpu_raster_max_texture_size(kViewportSize);

  FakePictureLayerImpl* pending_focus =
      AddLayer<FakePictureLayerImpl>(pending_tree, focus_raster);
  pending_focus->SetBounds(kFocusSize);
  pending_focus->SetDrawsContent(true);
  pending_focus->set_gpu_raster_max_texture_size(kViewportSize);
  const int focus_id = pending_focus->id();

  FakePictureLayerImpl* pending_offscreen =
      AddLayer<FakePictureLayerImpl>(pending_tree, shelf_raster);
  pending_offscreen->SetBounds(kShelfSize);
  pending_offscreen->SetDrawsContent(true);
  pending_offscreen->set_gpu_raster_max_texture_size(kViewportSize);
  const int offscreen_id = pending_offscreen->id();

  CreateTransformNode(pending_shelf);
  CreateEffectNode(pending_shelf);

  CopyProperties(pending_shelf, pending_focus);
  CreateTransformNode(pending_focus);
  CreateEffectNode(pending_focus);

  CopyProperties(pending_shelf, pending_offscreen);
  TransformNode& offscreen_transform = CreateTransformNode(pending_offscreen);
  offscreen_transform.local.Translate(0.f, 1400.f);
  offscreen_transform.needs_local_transform_update = true;
  CreateEffectNode(pending_offscreen);

  UpdateDrawProperties(pending_tree);
  ActivateTree();

  LayerTreeImpl* tree = host_impl()->active_tree();
  tree->SetDeviceViewportRect(gfx::Rect(kViewportSize));
  FakePictureLayerImpl* shelf_layer = active_layer();
  auto* focus_layer =
      static_cast<FakePictureLayerImpl*>(tree->LayerById(focus_id));
  auto* offscreen_layer =
      static_cast<FakePictureLayerImpl*>(tree->LayerById(offscreen_id));
  shelf_layer->set_gpu_raster_max_texture_size(kViewportSize);
  focus_layer->set_gpu_raster_max_texture_size(kViewportSize);
  offscreen_layer->set_gpu_raster_max_texture_size(kViewportSize);
  UpdateDrawProperties(tree);

  ManagedMemoryPolicy policy(
      64 * 1024 * 1024, gpu::MemoryAllocation::CUTOFF_ALLOW_EVERYTHING, 64);
  host_impl()->SetMemoryPolicy(policy);
  host_impl()->SetTreePriority(SAME_PRIORITY_FOR_BOTH_TREES);

  // 1. Stationary home screen: zero texture memory across all layers.
  host_impl()->PrepareTiles();
  EXPECT_FALSE(shelf_layer->HighResTiling()->is_caching_in_texture());
  EXPECT_FALSE(focus_layer->HighResTiling()->is_caching_in_texture());
  EXPECT_FALSE(offscreen_layer->ShouldCacheTileInTexture());
  EXPECT_EQ(0u, host_impl()->resource_pool()->memory_usage_bytes());

  // 2. First TileToTile move: only focus_layer animates, yet visible
  // shelf_layer also caches in a TileDrawQuad texture while offscreen_layer
  // stays at 0 B.
  TransformTree& transform_tree =
      tree->property_trees()->transform_tree_mutable();
  TransformNode* focus_transform = GetTransformNode(focus_layer);
  focus_transform->has_potential_animation = true;
  focus_transform->is_currently_animating = true;
  transform_tree.set_needs_update(true);
  tree->set_needs_update_draw_properties();
  UpdateDrawProperties(tree);

  EXPECT_TRUE(focus_layer->ShouldCacheTileInTexture());
  EXPECT_TRUE(shelf_layer->ShouldCacheTileInTexture());
  EXPECT_TRUE(shelf_layer->HighResTiling()->is_caching_in_texture());
  EXPECT_FALSE(offscreen_layer->ShouldCacheTileInTexture());

  host_impl()->PrepareTiles();
  task_graph_runner()->RunTasksUntilIdleForTest();
  host_impl()->tile_manager()->PrepareToDraw();
  const size_t burst_vram_bytes =
      host_impl()->resource_pool()->memory_usage_bytes();
  EXPECT_GT(burst_vram_bytes, 0u);

  // 3. First TileToTile move finishes: during a 250 ms pause (< 400 ms
  // holdoff), shelf_layer retains its TileDrawQuad texture without evicting.
  focus_transform = GetTransformNode(focus_layer);
  focus_transform->has_potential_animation = false;
  focus_transform->is_currently_animating = false;
  transform_tree.set_needs_update(true);
  tree->set_needs_update_draw_properties();
  UpdateDrawProperties(tree);
  host_impl()->PrepareTiles();

  holdoff_task_runner_->FastForwardBy(base::Milliseconds(250));
  EXPECT_TRUE(shelf_layer->ShouldCacheTileInTexture());
  EXPECT_TRUE(shelf_layer->HighResTiling()->is_caching_in_texture());
  EXPECT_EQ(burst_vram_bytes,
            host_impl()->resource_pool()->memory_usage_bytes());

  // 4. Second TileToTile move at t = 250 ms extends the 400 ms holdoff window.
  focus_transform = GetTransformNode(focus_layer);
  focus_transform->has_potential_animation = true;
  focus_transform->is_currently_animating = true;
  transform_tree.set_needs_update(true);
  tree->set_needs_update_draw_properties();
  UpdateDrawProperties(tree);
  host_impl()->PrepareTiles();

  focus_transform = GetTransformNode(focus_layer);
  focus_transform->has_potential_animation = false;
  focus_transform->is_currently_animating = false;
  transform_tree.set_needs_update(true);
  tree->set_needs_update_draw_properties();
  UpdateDrawProperties(tree);
  host_impl()->PrepareTiles();

  // Advancing 250 ms after the second move (500 ms total since move 1 ended,
  // 250 ms since move 2 ended) keeps the texture alive.
  holdoff_task_runner_->FastForwardBy(base::Milliseconds(250));
  EXPECT_TRUE(shelf_layer->ShouldCacheTileInTexture());
  EXPECT_TRUE(shelf_layer->HighResTiling()->is_caching_in_texture());
  EXPECT_EQ(burst_vram_bytes,
            host_impl()->resource_pool()->memory_usage_bytes());

  // 5. Advancing the remaining 150 ms to 400 ms idle fires the impl-thread
  // holdoff timer, scheduling PrepareTiles via DidModifyTilePriorities rather
  // than running PrepareTiles synchronously; the scheduled PrepareTiles then
  // evicts all static tile textures back to 0 B PictureDrawQuad.
  holdoff_task_runner_->FastForwardBy(base::Milliseconds(150));
  EXPECT_FALSE(shelf_layer->ShouldCacheTileInTexture());
  EXPECT_TRUE(host_impl()->prepare_tiles_needed());
  EXPECT_EQ(burst_vram_bytes,
            host_impl()->resource_pool()->memory_usage_bytes());

  host_impl()->PrepareTiles();
  EXPECT_FALSE(shelf_layer->HighResTiling()->is_caching_in_texture());
  EXPECT_FALSE(focus_layer->HighResTiling()->is_caching_in_texture());
  EXPECT_EQ(0u, host_impl()->resource_pool()->memory_usage_bytes());
}

// Verifies the user experience when the TV app is concealed/backgrounded
// (SetVisible(false)) mid-holdoff right after a navigation animation: the
// 400 ms holdoff timer is canceled immediately, static shelves leave texture
// caching mode, and all held tile VRAM drops to 0 bytes without waiting for
// the idle timer.
TEST_F(CobaltDirectPictureQuadHoldoffTest,
       SetVisibleFalseCancelsActiveHoldoffImmediately) {
  const gfx::Size kViewportSize(1920, 1080);
  const gfx::Size kShelfSize(1920, 300);
  const gfx::Size kFocusSize(320, 180);

  auto shelf_raster = CreateNonSolidRasterSource(kShelfSize);
  auto focus_raster = CreateNonSolidRasterSource(kFocusSize);
  SetupPendingTree(shelf_raster);
  LayerTreeImpl* pending_tree = host_impl()->pending_tree();
  pending_tree->SetDeviceViewportRect(gfx::Rect(kViewportSize));

  FakePictureLayerImpl* pending_shelf = pending_layer();
  pending_shelf->SetBounds(kShelfSize);
  pending_shelf->SetDrawsContent(true);
  pending_shelf->set_gpu_raster_max_texture_size(kViewportSize);

  FakePictureLayerImpl* pending_focus =
      AddLayer<FakePictureLayerImpl>(pending_tree, focus_raster);
  pending_focus->SetBounds(kFocusSize);
  pending_focus->SetDrawsContent(true);
  pending_focus->set_gpu_raster_max_texture_size(kViewportSize);
  const int focus_id = pending_focus->id();

  CreateTransformNode(pending_shelf);
  CreateEffectNode(pending_shelf);
  CopyProperties(pending_shelf, pending_focus);
  CreateTransformNode(pending_focus);
  CreateEffectNode(pending_focus);

  UpdateDrawProperties(pending_tree);
  ActivateTree();

  LayerTreeImpl* tree = host_impl()->active_tree();
  tree->SetDeviceViewportRect(gfx::Rect(kViewportSize));
  FakePictureLayerImpl* shelf_layer = active_layer();
  auto* focus_layer =
      static_cast<FakePictureLayerImpl*>(tree->LayerById(focus_id));
  shelf_layer->set_gpu_raster_max_texture_size(kViewportSize);
  focus_layer->set_gpu_raster_max_texture_size(kViewportSize);
  UpdateDrawProperties(tree);

  ManagedMemoryPolicy policy(
      64 * 1024 * 1024, gpu::MemoryAllocation::CUTOFF_ALLOW_EVERYTHING, 64);
  host_impl()->SetMemoryPolicy(policy);
  host_impl()->SetTreePriority(SAME_PRIORITY_FOR_BOTH_TREES);

  // Trigger an animation and settle into the 400 ms holdoff window.
  TransformTree& transform_tree =
      tree->property_trees()->transform_tree_mutable();
  TransformNode* focus_transform = GetTransformNode(focus_layer);
  focus_transform->has_potential_animation = true;
  focus_transform->is_currently_animating = true;
  transform_tree.set_needs_update(true);
  tree->set_needs_update_draw_properties();
  UpdateDrawProperties(tree);

  host_impl()->PrepareTiles();
  task_graph_runner()->RunTasksUntilIdleForTest();
  host_impl()->tile_manager()->PrepareToDraw();
  ASSERT_GT(host_impl()->resource_pool()->memory_usage_bytes(), 0u);

  focus_transform = GetTransformNode(focus_layer);
  focus_transform->has_potential_animation = false;
  focus_transform->is_currently_animating = false;
  transform_tree.set_needs_update(true);
  tree->set_needs_update_draw_properties();
  UpdateDrawProperties(tree);
  host_impl()->PrepareTiles();

  const DirectTilingController* controller =
      host_impl()->direct_tiling_controller_for_testing();
  ASSERT_NE(nullptr, controller);
  EXPECT_TRUE(controller->is_holdoff_active_for_testing());
  EXPECT_TRUE(controller->is_holdoff_timer_armed_for_testing());
  EXPECT_TRUE(shelf_layer->HighResTiling()->is_caching_in_texture());

  // Backgrounding immediately cancels holdoff and evicts held tile textures.
  host_impl()->SetVisible(false);
  EXPECT_FALSE(controller->is_holdoff_active_for_testing());
  EXPECT_FALSE(controller->is_holdoff_timer_armed_for_testing());
  EXPECT_FALSE(shelf_layer->ShouldCacheTileInTexture());
  EXPECT_FALSE(shelf_layer->HighResTiling()->is_caching_in_texture());
  EXPECT_EQ(0u, host_impl()->resource_pool()->memory_usage_bytes());
}

// Verifies the user experience when the TV app is concealed/backgrounded
// (SetVisible(false)) while an animation (such as a loading spinner or
// mid-scroll transition) is still marked active: holdoff is canceled rather
// than immediately re-armed inside PrepareTiles(), held tile VRAM drops to
// 0 bytes, no 400 ms timer loop runs while invisible, and caching resumes
// normally once the app becomes visible again.
TEST_F(CobaltDirectPictureQuadHoldoffTest,
       SetVisibleFalseWhileAnimatingDoesNotRearmHoldoffTimer) {
  const gfx::Size kViewportSize(1920, 1080);
  const gfx::Size kShelfSize(1920, 300);
  const gfx::Size kFocusSize(320, 180);

  auto shelf_raster = CreateNonSolidRasterSource(kShelfSize);
  auto focus_raster = CreateNonSolidRasterSource(kFocusSize);
  SetupPendingTree(shelf_raster);
  LayerTreeImpl* pending_tree = host_impl()->pending_tree();
  pending_tree->SetDeviceViewportRect(gfx::Rect(kViewportSize));

  FakePictureLayerImpl* pending_shelf = pending_layer();
  pending_shelf->SetBounds(kShelfSize);
  pending_shelf->SetDrawsContent(true);
  pending_shelf->set_gpu_raster_max_texture_size(kViewportSize);

  FakePictureLayerImpl* pending_focus =
      AddLayer<FakePictureLayerImpl>(pending_tree, focus_raster);
  pending_focus->SetBounds(kFocusSize);
  pending_focus->SetDrawsContent(true);
  pending_focus->set_gpu_raster_max_texture_size(kViewportSize);
  const int focus_id = pending_focus->id();

  CreateTransformNode(pending_shelf);
  CreateEffectNode(pending_shelf);
  CopyProperties(pending_shelf, pending_focus);
  CreateTransformNode(pending_focus);
  CreateEffectNode(pending_focus);

  UpdateDrawProperties(pending_tree);
  ActivateTree();

  LayerTreeImpl* tree = host_impl()->active_tree();
  tree->SetDeviceViewportRect(gfx::Rect(kViewportSize));
  FakePictureLayerImpl* shelf_layer = active_layer();
  auto* focus_layer =
      static_cast<FakePictureLayerImpl*>(tree->LayerById(focus_id));
  shelf_layer->set_gpu_raster_max_texture_size(kViewportSize);
  focus_layer->set_gpu_raster_max_texture_size(kViewportSize);
  UpdateDrawProperties(tree);

  ManagedMemoryPolicy policy(
      64 * 1024 * 1024, gpu::MemoryAllocation::CUTOFF_ALLOW_EVERYTHING, 64);
  host_impl()->SetMemoryPolicy(policy);
  host_impl()->SetTreePriority(SAME_PRIORITY_FOR_BOTH_TREES);

  // Start an active animation and keep it active across SetVisible(false).
  TransformTree& transform_tree =
      tree->property_trees()->transform_tree_mutable();
  TransformNode* focus_transform = GetTransformNode(focus_layer);
  focus_transform->has_potential_animation = true;
  focus_transform->is_currently_animating = true;
  transform_tree.set_needs_update(true);
  tree->set_needs_update_draw_properties();
  UpdateDrawProperties(tree);

  host_impl()->PrepareTiles();
  task_graph_runner()->RunTasksUntilIdleForTest();
  host_impl()->tile_manager()->PrepareToDraw();

  const DirectTilingController* controller =
      host_impl()->direct_tiling_controller_for_testing();
  ASSERT_NE(nullptr, controller);
  EXPECT_TRUE(controller->is_holdoff_active_for_testing());
  EXPECT_TRUE(controller->is_holdoff_timer_armed_for_testing());
  EXPECT_TRUE(shelf_layer->ShouldCacheTileInTexture());
  EXPECT_GT(host_impl()->resource_pool()->memory_usage_bytes(), 0u);

  // Background while the animation node is still active: PrepareTiles() inside
  // SetVisible(false) must not re-arm the holdoff timer or keep static shelves
  // cached in textures.
  host_impl()->SetVisible(false);
  EXPECT_FALSE(controller->is_holdoff_active_for_testing());
  EXPECT_FALSE(controller->is_holdoff_timer_armed_for_testing());
  EXPECT_FALSE(shelf_layer->ShouldCacheTileInTexture());
  EXPECT_FALSE(shelf_layer->HighResTiling()->is_caching_in_texture());
  EXPECT_EQ(0u, host_impl()->resource_pool()->memory_usage_bytes());

  // Advancing well past multiple 400 ms intervals while invisible must not
  // re-arm the timer or allocate tile memory.
  holdoff_task_runner_->FastForwardBy(base::Milliseconds(1200));
  EXPECT_FALSE(controller->is_holdoff_active_for_testing());
  EXPECT_FALSE(controller->is_holdoff_timer_armed_for_testing());
  EXPECT_EQ(0u, host_impl()->resource_pool()->memory_usage_bytes());

  // Returning to foreground while the animation is active re-enables caching.
  host_impl()->SetVisible(true);
  host_impl()->PrepareTiles();
  EXPECT_TRUE(controller->is_holdoff_active_for_testing());
  EXPECT_TRUE(controller->is_holdoff_timer_armed_for_testing());
  EXPECT_TRUE(shelf_layer->ShouldCacheTileInTexture());
}

// Verifies the user experience when transitioning from Home Browse into Watch
// video playback: while an animation is actively running, static UI layers stay
// cached in textures even with an unoccluded video SurfaceLayerImpl visible,
// and the instant the animation finishes an unoccluded video layer immediately
// suppresses post-animation holdoff so static UI layers drop to 0 B
// PictureDrawQuad without waiting for the holdoff timer, whereas a singleton
// video layer occluded behind an opaque Browse background retains holdoff.
TEST_F(CobaltDirectPictureQuadHoldoffTest,
       ActiveUnoccludedVideoLayerSuppressesHoldoffToMinimizeWatchPeakMemory) {
  const gfx::Size kViewportSize(1920, 1080);
  const gfx::Size kShelfSize(1920, 300);
  const gfx::Size kSpinnerSize(64, 64);

  auto shelf_raster = CreateNonSolidRasterSource(kShelfSize);
  auto spinner_raster = CreateNonSolidRasterSource(kSpinnerSize);

  SetupPendingTree(nullptr);
  LayerTreeImpl* pending_tree = host_impl()->pending_tree();
  pending_tree->SetDeviceViewportRect(gfx::Rect(kViewportSize));

  // Add a video SurfaceLayerImpl underneath an opaque Browse backdrop first.
  SurfaceLayerImpl* pending_video = AddLayer<SurfaceLayerImpl>(pending_tree);
  pending_video->SetBounds(kViewportSize);
  pending_video->SetDrawsContent(true);
  pending_video->SetMayContainVideo(true);
  const viz::SurfaceId video_surface_id(
      viz::FrameSinkId(1, 1),
      viz::LocalSurfaceId(1, base::UnguessableToken::Create()));
  pending_video->SetRange(viz::SurfaceRange(std::nullopt, video_surface_id),
                          std::nullopt);
  const int video_id = pending_video->id();

  SolidColorLayerImpl* pending_backdrop =
      AddLayer<SolidColorLayerImpl>(pending_tree);
  pending_backdrop->SetBounds(kViewportSize);
  pending_backdrop->SetDrawsContent(true);
  pending_backdrop->SetContentsOpaque(true);
  pending_backdrop->SetBackgroundColor(SkColors::kBlack);
  const int backdrop_id = pending_backdrop->id();

  // Move pending_shelf and pending_spinner above the opaque backdrop.
  FakePictureLayerImpl* pending_shelf =
      AddLayer<FakePictureLayerImpl>(pending_tree, shelf_raster);
  pending_shelf->SetBounds(kShelfSize);
  pending_shelf->SetDrawsContent(true);
  pending_shelf->set_gpu_raster_max_texture_size(kViewportSize);
  const int shelf_id = pending_shelf->id();

  FakePictureLayerImpl* pending_spinner =
      AddLayer<FakePictureLayerImpl>(pending_tree, spinner_raster);
  pending_spinner->SetBounds(kSpinnerSize);
  pending_spinner->SetDrawsContent(true);
  pending_spinner->set_gpu_raster_max_texture_size(kViewportSize);
  const int spinner_id = pending_spinner->id();

  pending_layer()->SetDrawsContent(false);
  CreateTransformNode(pending_layer());
  CreateEffectNode(pending_layer());

  CopyProperties(pending_layer(), pending_video);
  CopyProperties(pending_layer(), pending_backdrop);
  CopyProperties(pending_layer(), pending_shelf);
  CopyProperties(pending_layer(), pending_spinner);
  CreateTransformNode(pending_spinner);
  CreateEffectNode(pending_spinner);

  UpdateDrawProperties(pending_tree);
  ActivateTree();

  LayerTreeImpl* tree = host_impl()->active_tree();
  tree->SetDeviceViewportRect(gfx::Rect(kViewportSize));
  auto* video_layer = static_cast<SurfaceLayerImpl*>(tree->LayerById(video_id));
  auto* backdrop_layer =
      static_cast<SolidColorLayerImpl*>(tree->LayerById(backdrop_id));
  auto* shelf_layer =
      static_cast<FakePictureLayerImpl*>(tree->LayerById(shelf_id));
  auto* spinner_layer =
      static_cast<FakePictureLayerImpl*>(tree->LayerById(spinner_id));
  shelf_layer->set_gpu_raster_max_texture_size(kViewportSize);
  spinner_layer->set_gpu_raster_max_texture_size(kViewportSize);

  ManagedMemoryPolicy policy(
      64 * 1024 * 1024, gpu::MemoryAllocation::CUTOFF_ALLOW_EVERYTHING, 64);
  host_impl()->SetMemoryPolicy(policy);
  host_impl()->SetTreePriority(SAME_PRIORITY_FOR_BOTH_TREES);

  // 1. On Browse, video_layer is completely occluded behind opaque
  // backdrop_layer, so animating spinner_layer caches shelf_layer in a texture.
  TransformTree& transform_tree =
      tree->property_trees()->transform_tree_mutable();
  TransformNode* spinner_transform = GetTransformNode(spinner_layer);
  spinner_transform->has_potential_animation = true;
  spinner_transform->is_currently_animating = true;
  transform_tree.set_needs_update(true);
  tree->set_needs_update_draw_properties();
  UpdateDrawProperties(tree);

  ASSERT_NE(nullptr, video_layer);
  EXPECT_TRUE(shelf_layer->ShouldCacheTileInTexture());
  EXPECT_TRUE(shelf_layer->HighResTiling()->is_caching_in_texture());

  host_impl()->PrepareTiles();
  task_graph_runner()->RunTasksUntilIdleForTest();
  host_impl()->tile_manager()->PrepareToDraw();
  EXPECT_GT(host_impl()->resource_pool()->memory_usage_bytes(), 0u);

  // 2. Entering Watch hides the opaque Browse backdrop so video_layer becomes
  // unoccluded: while spinner_layer is still actively animating, shelf_layer
  // stays cached in textures to keep animation frames smooth.
  backdrop_layer->SetDrawsContent(false);
  backdrop_layer->SetContentsOpaque(false);
  tree->set_needs_update_draw_properties();
  UpdateDrawProperties(tree);
  host_impl()->PrepareTiles();

  EXPECT_TRUE(shelf_layer->ShouldCacheTileInTexture());
  EXPECT_TRUE(shelf_layer->HighResTiling()->is_caching_in_texture());
  EXPECT_TRUE(spinner_layer->ShouldCacheTileInTexture());

  // 3. The instant spinner_layer stops animating with video_layer visible,
  // post-animation holdoff is cancelled immediately (0 ms drop) so static
  // shelf_layer returns to direct PictureDrawQuad to protect Watch peak memory.
  spinner_transform = GetTransformNode(spinner_layer);
  spinner_transform->has_potential_animation = false;
  spinner_transform->is_currently_animating = false;
  transform_tree.set_needs_update(true);
  tree->set_needs_update_draw_properties();
  UpdateDrawProperties(tree);
  host_impl()->PrepareTiles();

  EXPECT_FALSE(shelf_layer->ShouldCacheTileInTexture());
  EXPECT_FALSE(shelf_layer->HighResTiling()->is_caching_in_texture());
  EXPECT_FALSE(spinner_layer->ShouldCacheTileInTexture());
  EXPECT_EQ(0u, host_impl()->resource_pool()->memory_usage_bytes());
}

// Verifies the user experience when the TV web app tears down startup splash or
// transient wrapper DOM nodes on a subsequent commit so TransformTree and
// EffectTree shrink: activating the pending tree while direct_picture_quad
// holdoff is enabled evaluates the consistent pending tree during
// PushLayerProperties instead of crashing on sibling active layers that still
// hold pre-push property tree indices past the shrunk tree size.
TEST_F(CobaltDirectPictureQuadHoldoffTest,
       ActivatingPendingTreeWithShrunkPropertyTreesDoesNotCrash) {
  const gfx::Size kViewportSize(1920, 1080);
  const gfx::Size kShelfSize(1920, 300);
  const gfx::Size kFocusSize(320, 180);

  auto shelf_raster = CreateNonSolidRasterSource(kShelfSize);
  auto focus_raster = CreateNonSolidRasterSource(kFocusSize);
  SetupPendingTree(shelf_raster);
  LayerTreeImpl* pending_tree = host_impl()->pending_tree();
  pending_tree->SetDeviceViewportRect(gfx::Rect(kViewportSize));

  FakePictureLayerImpl* pending_shelf = pending_layer();
  pending_shelf->SetBounds(kShelfSize);
  pending_shelf->SetDrawsContent(true);
  pending_shelf->set_gpu_raster_max_texture_size(kViewportSize);

  // Add a transient splash layer and a later focus sibling layer with higher
  // TransformTree and EffectTree node indices than pending_shelf.
  FakePictureLayerImpl* pending_splash =
      AddLayer<FakePictureLayerImpl>(pending_tree, focus_raster);
  pending_splash->SetBounds(kFocusSize);
  pending_splash->SetDrawsContent(true);
  pending_splash->set_gpu_raster_max_texture_size(kViewportSize);
  const int splash_id = pending_splash->id();

  FakePictureLayerImpl* pending_focus =
      AddLayer<FakePictureLayerImpl>(pending_tree, focus_raster);
  pending_focus->SetBounds(kFocusSize);
  pending_focus->SetDrawsContent(true);
  pending_focus->set_gpu_raster_max_texture_size(kViewportSize);
  const int focus_id = pending_focus->id();

  CreateTransformNode(pending_shelf);
  CreateEffectNode(pending_shelf);

  CopyProperties(pending_shelf, pending_splash);
  CreateTransformNode(pending_splash);
  CreateEffectNode(pending_splash);

  CopyProperties(pending_splash, pending_focus);
  CreateTransformNode(pending_focus);
  CreateEffectNode(pending_focus);
  CreateTransformNode(pending_focus);
  CreateEffectNode(pending_focus);

  UpdateDrawProperties(pending_tree);
  ActivateTree();

  LayerTreeImpl* active = host_impl()->active_tree();
  auto* active_focus =
      static_cast<FakePictureLayerImpl*>(active->LayerById(focus_id));
  ASSERT_NE(nullptr, active_focus);
  const int old_focus_transform_index = active_focus->transform_tree_index();
  const int old_focus_effect_index = active_focus->effect_tree_index();

  // Commit 2 (all static): tear down the extra TransformTree and EffectTree
  // nodes so pending_tree's property trees are strictly smaller than
  // active_focus's stale pre-push indices during ActivateSyncTree().
  SetupPendingTree(shelf_raster);
  pending_tree = host_impl()->pending_tree();
  pending_shelf = pending_layer();
  pending_splash =
      static_cast<FakePictureLayerImpl*>(pending_tree->LayerById(splash_id));
  pending_focus =
      static_cast<FakePictureLayerImpl*>(pending_tree->LayerById(focus_id));
  ASSERT_NE(nullptr, pending_splash);
  ASSERT_NE(nullptr, pending_focus);

  pending_splash->SetDrawsContent(false);
  CopyProperties(pending_shelf, pending_splash);
  CopyProperties(pending_shelf, pending_focus);
  pending_splash->SetNeedsPushProperties();
  pending_focus->SetNeedsPushProperties();

  pending_tree->property_trees()->transform_tree_mutable().RemoveNodes(3);
  pending_tree->property_trees()->effect_tree_mutable().RemoveNodes(3);
  ASSERT_LT(
      static_cast<int>(pending_tree->property_trees()->transform_tree().size()),
      old_focus_transform_index);
  ASSERT_LT(
      static_cast<int>(pending_tree->property_trees()->effect_tree().size()),
      old_focus_effect_index);

  UpdateDrawProperties(pending_tree);
  ActivateTree();

  EXPECT_FALSE(active_layer()->ShouldCacheTileInTexture());

  // Commit 3 (later sibling animating on shrunk property trees): give
  // pending_focus two transform nodes, activate, then shrink one node while
  // keeping pending_focus's remaining transform node animating so
  // ActivateSyncTree() sees the incoming animation on pending_tree_.
  SetupPendingTree(shelf_raster);
  pending_tree = host_impl()->pending_tree();
  pending_shelf = pending_layer();
  pending_focus =
      static_cast<FakePictureLayerImpl*>(pending_tree->LayerById(focus_id));
  CreateTransformNode(pending_focus);
  CreateTransformNode(pending_focus);
  pending_focus->SetNeedsPushProperties();
  UpdateDrawProperties(pending_tree);
  ActivateTree();

  active_focus = static_cast<FakePictureLayerImpl*>(
      host_impl()->active_tree()->LayerById(focus_id));
  const int pre_shrink_anim_index = active_focus->transform_tree_index();

  SetupPendingTree(shelf_raster);
  pending_tree = host_impl()->pending_tree();
  pending_shelf = pending_layer();
  pending_focus =
      static_cast<FakePictureLayerImpl*>(pending_tree->LayerById(focus_id));
  pending_tree->property_trees()->transform_tree_mutable().RemoveNodes(1);
  const int shrunk_focus_index = pre_shrink_anim_index - 1;
  ASSERT_LE(
      static_cast<int>(pending_tree->property_trees()->transform_tree().size()),
      pre_shrink_anim_index);
  pending_focus->SetTransformTreeIndex(shrunk_focus_index);
  TransformNode* anim_node =
      pending_tree->property_trees()->transform_tree_mutable().Node(
          shrunk_focus_index);
  ASSERT_NE(nullptr, anim_node);
  anim_node->has_potential_animation = true;
  anim_node->is_currently_animating = true;
  pending_tree->property_trees()->transform_tree_mutable().set_needs_update(
      true);
  pending_focus->SetNeedsPushProperties();

  UpdateDrawProperties(pending_tree);
  ActivateTree();

  EXPECT_TRUE(active_layer()->ShouldCacheTileInTexture());
  EXPECT_TRUE(active_layer()->HighResTiling()->is_caching_in_texture());
}

// Verifies the user experience on an idle TV home screen when an offscreen
// below-the-fold spinner ticks a compositor animation: ticking MutatorHost
// animations on a purely offscreen layer does not arm the tree-wide
// TileDrawQuad holdoff or allocate tile VRAM for visible static shelves.
TEST_F(CobaltDirectPictureQuadHoldoffTest,
       OffscreenCompositorAnimationDoesNotArmHoldoffForVisibleShelves) {
  const gfx::Size kViewportSize(1920, 1080);
  const gfx::Size kShelfSize(1920, 300);
  const gfx::Size kSpinnerSize(64, 64);

  auto shelf_raster = CreateNonSolidRasterSource(kShelfSize);
  auto spinner_raster = CreateNonSolidRasterSource(kSpinnerSize);
  SetupPendingTree(shelf_raster);
  LayerTreeImpl* pending_tree = host_impl()->pending_tree();
  pending_tree->SetDeviceViewportRect(gfx::Rect(kViewportSize));

  FakePictureLayerImpl* pending_shelf = pending_layer();
  pending_shelf->SetBounds(kShelfSize);
  pending_shelf->SetDrawsContent(true);
  pending_shelf->set_gpu_raster_max_texture_size(kViewportSize);

  FakePictureLayerImpl* pending_offscreen =
      AddLayer<FakePictureLayerImpl>(pending_tree, spinner_raster);
  pending_offscreen->SetBounds(kSpinnerSize);
  pending_offscreen->SetDrawsContent(true);
  pending_offscreen->set_gpu_raster_max_texture_size(kViewportSize);
  const int offscreen_id = pending_offscreen->id();

  CreateTransformNode(pending_shelf);
  CreateEffectNode(pending_shelf);

  CopyProperties(pending_shelf, pending_offscreen);
  TransformNode& offscreen_transform = CreateTransformNode(pending_offscreen);
  offscreen_transform.local.Translate(0.f, 1400.f);
  offscreen_transform.needs_local_transform_update = true;
  offscreen_transform.element_id = ElementId(9301);
  CreateEffectNode(pending_offscreen);

  scoped_refptr<AnimationTimeline> timeline =
      AnimationTimeline::Create(AnimationIdProvider::NextTimelineId());
  host_impl()->animation_host()->AddAnimationTimeline(timeline);
  AddAnimatedTransformToElementWithAnimation(ElementId(9301), timeline, 1.0, 0,
                                             100);

  UpdateDrawProperties(pending_tree);
  ActivateTree();

  LayerTreeImpl* tree = host_impl()->active_tree();
  tree->SetDeviceViewportRect(gfx::Rect(kViewportSize));
  FakePictureLayerImpl* shelf_layer = active_layer();
  auto* offscreen_layer =
      static_cast<FakePictureLayerImpl*>(tree->LayerById(offscreen_id));
  shelf_layer->set_gpu_raster_max_texture_size(kViewportSize);
  offscreen_layer->set_gpu_raster_max_texture_size(kViewportSize);

  ManagedMemoryPolicy policy(
      64 * 1024 * 1024, gpu::MemoryAllocation::CUTOFF_ALLOW_EVERYTHING, 64);
  host_impl()->SetMemoryPolicy(policy);
  host_impl()->SetTreePriority(SAME_PRIORITY_FOR_BOTH_TREES);

  host_impl()->ActivateAnimations();
  host_impl()->Animate();
  host_impl()->UpdateAnimationState(/*start_ready_animations=*/true);
  UpdateDrawProperties(tree);
  host_impl()->PrepareTiles();

  EXPECT_TRUE(host_impl()->mutator_host()->NeedsTickAnimations());
  EXPECT_TRUE(offscreen_layer->visible_layer_rect().IsEmpty());
  EXPECT_FALSE(shelf_layer->ShouldCacheTileInTexture());
  EXPECT_FALSE(shelf_layer->HighResTiling()->is_caching_in_texture());
  EXPECT_EQ(0u, host_impl()->resource_pool()->memory_usage_bytes());
}

class CobaltDirectPictureQuadSoftwareRasterTest
    : public CobaltDirectPictureQuadModeTest {
 protected:
  std::unique_ptr<LayerTreeFrameSink> CreateLayerTreeFrameSink() override {
    return FakeLayerTreeFrameSink::CreateSoftware();
  }
};

// Verifies the user experience when Cobalt direct tiling flags are enabled on a
// software-rasterized frame sink (no GPU OOP-R transfer cache): direct
// PictureDrawQuad mode automatically disables itself so static shelves keep
// standard TileDrawQuad rasterization rather than emitting blank
// PictureDrawQuads.
TEST_F(CobaltDirectPictureQuadSoftwareRasterTest,
       SoftwareRasterDisablesDirectPictureQuadModeAndFallsBackToTileDrawQuad) {
  const gfx::Size kLayerSize(320, 180);
  host_impl()->active_tree()->SetDeviceViewportRect(gfx::Rect(1920, 1080));

  auto raster_source = CreateNonSolidRasterSource(kLayerSize);
  SetupPendingTree(raster_source);
  host_impl()->pending_tree()->SetDeviceViewportRect(gfx::Rect(1920, 1080));
  pending_layer()->SetBounds(kLayerSize);
  pending_layer()->SetDrawsContent(true);
  CreateTransformNode(pending_layer());
  CreateEffectNode(pending_layer());
  UpdateDrawProperties(host_impl()->pending_tree());
  ActivateTree();

  FakePictureLayerImpl* layer = active_layer();
  UpdateDrawProperties(host_impl()->active_tree());

  EXPECT_FALSE(host_impl()->use_gpu_rasterization());
  EXPECT_FALSE(layer->IsDirectPictureQuadModeEnabled());
  EXPECT_TRUE(layer->ShouldCacheTileInTexture());
  ASSERT_NE(nullptr, layer->HighResTiling());
  EXPECT_TRUE(layer->HighResTiling()->is_caching_in_texture());

  ManagedMemoryPolicy policy(
      64 * 1024 * 1024, gpu::MemoryAllocation::CUTOFF_ALLOW_EVERYTHING, 64);
  host_impl()->SetMemoryPolicy(policy);
  host_impl()->SetTreePriority(SAME_PRIORITY_FOR_BOTH_TREES);

  host_impl()->PrepareTiles();
  task_graph_runner()->RunTasksUntilIdleForTest();
  host_impl()->tile_manager()->PrepareToDraw();

  auto render_pass = viz::CompositorRenderPass::Create();
  AppendQuadsData data;
  layer->WillDraw(DRAW_MODE_SOFTWARE, nullptr);
  layer->AppendQuads(AppendQuadsContext{DRAW_MODE_SOFTWARE, {}, false},
                     render_pass.get(), &data);
  layer->DidDraw(nullptr);
  EXPECT_EQ(0, data.num_missing_tiles);
  ASSERT_FALSE(render_pass->quad_list.empty());
  for (const viz::DrawQuad* quad : render_pass->quad_list) {
    EXPECT_EQ(viz::DrawQuad::Material::kTiledContent, quad->material);
  }
}

// Verifies the user experience when a static layer contains a CSS PaintWorklet
// image under direct tiling mode: because direct PictureDrawQuad replay cannot
// invoke PaintWorklet records, the layer disables direct picture quad mode and
// rasterizes into standard TileDrawQuad textures instead of drawing blank.
TEST_F(CobaltDirectPictureQuadModeTest,
       PaintWorkletLayerDisablesDirectPictureQuadModeAndCachesInTexture) {
  const gfx::Size kLayerSize(320, 180);
  host_impl()->active_tree()->SetDeviceViewportRect(gfx::Rect(1920, 1080));

  FakeRecordingSource recording(kLayerSize);
  PaintFlags bg_flags;
  bg_flags.setColor(SK_ColorDKGRAY);
  recording.add_draw_rect_with_flags(gfx::Rect(kLayerSize), bg_flags);
  scoped_refptr<TestPaintWorkletInput> worklet_input =
      base::MakeRefCounted<TestPaintWorkletInput>(gfx::SizeF(100, 100));
  recording.add_draw_image(CreatePaintWorkletPaintImage(worklet_input),
                           gfx::Point(10, 10));
  recording.Rerecord();
  auto raster_source = base::MakeRefCounted<FakeRasterSource>(recording);

  SetupPendingTree(raster_source);
  host_impl()->pending_tree()->SetDeviceViewportRect(gfx::Rect(1920, 1080));
  pending_layer()->SetBounds(kLayerSize);
  pending_layer()->SetDrawsContent(true);
  CreateTransformNode(pending_layer());
  CreateEffectNode(pending_layer());
  PaintRecord worklet_record;
  pending_layer()->SetPaintWorkletRecord(worklet_input, worklet_record);
  UpdateDrawProperties(host_impl()->pending_tree());
  ActivateTree();

  FakePictureLayerImpl* layer = active_layer();
  layer->set_gpu_raster_max_texture_size(gfx::Size(1920, 1080));
  UpdateDrawProperties(host_impl()->active_tree());

  ASSERT_FALSE(layer->GetPaintWorkletRecordMap().empty());
  EXPECT_FALSE(layer->IsDirectPictureQuadModeEnabled());
  EXPECT_TRUE(layer->ShouldCacheTileInTexture());
  ASSERT_NE(nullptr, layer->HighResTiling());
  EXPECT_TRUE(layer->HighResTiling()->is_caching_in_texture());

  ManagedMemoryPolicy policy(
      64 * 1024 * 1024, gpu::MemoryAllocation::CUTOFF_ALLOW_EVERYTHING, 64);
  host_impl()->SetMemoryPolicy(policy);
  host_impl()->SetTreePriority(SAME_PRIORITY_FOR_BOTH_TREES);

  // Even before raster finishes (Frame 0), AppendQuads must not fall back to
  // PictureDrawQuad for a PaintWorklet layer.
  {
    auto render_pass = viz::CompositorRenderPass::Create();
    AppendQuadsData data;
    layer->WillDraw(DRAW_MODE_HARDWARE, nullptr);
    layer->AppendQuads(AppendQuadsContext{DRAW_MODE_HARDWARE, {}, false},
                       render_pass.get(), &data);
    layer->DidDraw(nullptr);
    for (const viz::DrawQuad* quad : render_pass->quad_list) {
      EXPECT_NE(viz::DrawQuad::Material::kPictureContent, quad->material);
    }
  }

  host_impl()->PrepareTiles();
  task_graph_runner()->RunTasksUntilIdleForTest();
  host_impl()->tile_manager()->PrepareToDraw();

  auto render_pass = viz::CompositorRenderPass::Create();
  AppendQuadsData data;
  layer->WillDraw(DRAW_MODE_HARDWARE, nullptr);
  layer->AppendQuads(AppendQuadsContext{DRAW_MODE_HARDWARE, {}, false},
                     render_pass.get(), &data);
  layer->DidDraw(nullptr);
  EXPECT_EQ(0, data.num_missing_tiles);
  ASSERT_EQ(1u, render_pass->quad_list.size());
  EXPECT_EQ(viz::DrawQuad::Material::kTiledContent,
            render_pass->quad_list.front()->material);
}

// Verifies the user experience when a short shelf animation settles back to
// static before its scheduled raster task runs on a worker thread: canceling
// the in-flight raster task immediately evicts the unused ResourcePool backing
// to 0 bytes instead of retaining it until the 5-second idle timer expires.
TEST_F(CobaltDirectPictureQuadModeTest,
       CanceledRasterTaskOnSettledDirectLayerEvictsUnusedResourceImmediately) {
  const gfx::Size kLayerSize(320, 180);
  host_impl()->active_tree()->SetDeviceViewportRect(gfx::Rect(1920, 1080));

  auto raster_source = CreateNonSolidRasterSource(kLayerSize);
  SetupPendingTree(raster_source);
  host_impl()->pending_tree()->SetDeviceViewportRect(gfx::Rect(1920, 1080));
  pending_layer()->SetBounds(kLayerSize);
  pending_layer()->SetDrawsContent(true);
  CreateTransformNode(pending_layer());
  CreateEffectNode(pending_layer());
  UpdateDrawProperties(host_impl()->pending_tree());
  ActivateTree();

  LayerTreeImpl* tree = host_impl()->active_tree();
  FakePictureLayerImpl* layer = active_layer();
  layer->set_gpu_raster_max_texture_size(gfx::Size(1920, 1080));
  UpdateDrawProperties(tree);

  ManagedMemoryPolicy policy(
      64 * 1024 * 1024, gpu::MemoryAllocation::CUTOFF_ALLOW_EVERYTHING, 64);
  host_impl()->SetMemoryPolicy(policy);
  host_impl()->SetTreePriority(SAME_PRIORITY_FOR_BOTH_TREES);

  // Start animating and schedule a raster task (allocating a pool resource),
  // without running worker tasks yet.
  GetTransformNode(layer)->has_potential_animation = true;
  SetLocalTransformChanged(layer);
  UpdateDrawProperties(tree);
  ASSERT_TRUE(layer->HighResTiling()->is_caching_in_texture());

  host_impl()->PrepareTiles();
  ASSERT_GT(host_impl()->resource_pool()->GetTotalMemoryUsageForTesting(), 0u);

  // Settle back to static before the scheduled raster task executes, then
  // re-prepare tiles so the previous raster task is canceled.
  GetTransformNode(layer)->has_potential_animation = false;
  SetLocalTransformChanged(layer);
  UpdateDrawProperties(tree);
  ASSERT_FALSE(layer->HighResTiling()->is_caching_in_texture());

  host_impl()->PrepareTiles();
  task_graph_runner()->RunTasksUntilIdleForTest();
  host_impl()->tile_manager()->PrepareToDraw();

  EXPECT_EQ(0u, host_impl()->resource_pool()->GetTotalMemoryUsageForTesting());
  Tile* tile = layer->HighResTiling()->TileAt(0, 0);
  ASSERT_NE(nullptr, tile);
  EXPECT_EQ(TileDrawInfo::PICTURE_QUAD_MODE, tile->draw_info().mode());
}

// Verifies the user experience when PrepareTiles() is invoked while
// TileManager has no TileTaskManager (causing TileManager::PrepareTiles() to
// abort and return false) while decoded checker images are waiting to settle
// onto a static direct-mode shelf: pending checker invalidations are preserved
// rather than dropped, and drain cleanly once TileTaskManager is available.
TEST_F(CobaltDirectPictureQuadCheckerTest,
       PrepareTilesWithoutTileTaskManagerPreservesPendingCheckerInvalidations) {
  const gfx::Size kViewportSize(1920, 1080);
  const gfx::Size kShelfSize(640, 360);
  base::SimpleTestTickClock clock;
  clock.SetNowTicks(base::TimeTicks() + base::Seconds(1));
  host_impl()->SetDirectTileCacheHoldoffTickClockForTesting(&clock);
  host_impl()->active_tree()->SetDeviceViewportRect(gfx::Rect(kViewportSize));

  const PaintImage::Id image_id = PaintImage::GetNextId();
  PaintImage thumbnail =
      PaintImageBuilder::WithDefault()
          .set_id(image_id)
          .set_paint_image_generator(CreatePaintImageGenerator(kShelfSize))
          .set_animation_type(PaintImage::AnimationType::kStatic)
          .set_completion_state(PaintImage::CompletionState::kDone)
          .TakePaintImage();

  FakeRecordingSource recording(kShelfSize);
  PaintFlags bg_flags;
  bg_flags.setColor(SK_ColorDKGRAY);
  recording.add_draw_rect_with_flags(gfx::Rect(kShelfSize), bg_flags);
  recording.add_draw_image(thumbnail, gfx::Point(0, 0));
  recording.Rerecord();
  auto raster_source = base::MakeRefCounted<FakeRasterSource>(recording);

  SetupPendingTree(raster_source);
  host_impl()->pending_tree()->SetDeviceViewportRect(gfx::Rect(kViewportSize));
  pending_layer()->SetBounds(kShelfSize);
  pending_layer()->SetDrawsContent(true);
  CreateTransformNode(pending_layer());
  CreateEffectNode(pending_layer());
  UpdateDrawProperties(host_impl()->pending_tree());
  ActivateTree();

  LayerTreeImpl* tree = host_impl()->active_tree();
  FakePictureLayerImpl* layer = active_layer();
  layer->set_gpu_raster_max_texture_size(kViewportSize);

  ManagedMemoryPolicy policy(
      64 * 1024 * 1024, gpu::MemoryAllocation::CUTOFF_ALLOW_EVERYTHING, 64);
  host_impl()->SetMemoryPolicy(policy);
  host_impl()->SetTreePriority(SAME_PRIORITY_FOR_BOTH_TREES);

  // Animate while decoding so the decoded checker image stays queued in
  // images_pending_invalidation() instead of draining immediately once the
  // 750 ms animation decode pause expires.
  GetTransformNode(layer)->has_potential_animation = true;
  SetLocalTransformChanged(layer);
  UpdateDrawProperties(tree);

  host_impl()->PrepareTiles();
  task_graph_runner()->RunTasksUntilIdleForTest();
  host_impl()->tile_manager()->PrepareToDraw();
  clock.Advance(AsyncCheckerImagePolicy::kMaxAsyncDecodePauseDuration);
  host_impl()->tile_manager()->ResumeAsyncCheckerDecodesIfPauseExpired();
  base::RunLoop().RunUntilIdle();
  ASSERT_TRUE(host_impl()->tile_manager()->HasPendingCheckerInvalidations());

  // Settle the layer to static so the direct checker-invalidation fast path
  // becomes eligible, then clear TileTaskManager so PrepareTiles() aborts.
  GetTransformNode(layer)->has_potential_animation = false;
  SetLocalTransformChanged(layer);
  UpdateDrawProperties(tree);
  ASSERT_FALSE(layer->ShouldCacheTileInTexture());

  host_impl()->tile_manager()->SetTileTaskManagerForTesting(nullptr);
  EXPECT_FALSE(host_impl()->PrepareTiles());
  EXPECT_TRUE(host_impl()->tile_manager()->HasPendingCheckerInvalidations());

  // Restore TileTaskManager and verify the preserved invalidation now drains
  // cleanly and updates the direct-mode layer.
  host_impl()->tile_manager()->SetTileTaskManagerForTesting(
      TileTaskManagerImpl::Create(task_graph_runner(), base::DoNothing()));
  layer->ResetChangeTracking();
  EXPECT_TRUE(host_impl()->PrepareTiles());
  task_graph_runner()->RunTasksUntilIdleForTest();
  host_impl()->tile_manager()->PrepareToDraw();
  base::RunLoop().RunUntilIdle();

  EXPECT_FALSE(host_impl()->tile_manager()->HasPendingCheckerInvalidations());
  EXPECT_FALSE(layer->GetDamageRect().IsEmpty());
}

class CobaltDirectPictureQuadCheckerHoldoffTest
    : public CobaltDirectPictureQuadCheckerTest {
 protected:
  LayerTreeSettings CreateSettings() override {
    LayerTreeSettings settings =
        CobaltDirectPictureQuadCheckerTest::CreateSettings();
    settings.direct_picture_quad_cache_holdoff = base::Milliseconds(400);
    return settings;
  }
};

// Verifies the user experience on a top-level navigation (ClearCaches()) while
// direct-mode thumbnails are locked in GpuImageDecodeCache and a post-scroll
// holdoff timer is armed: ClearCaches() unlocks direct-picture images and
// cancels holdoff before clearing GpuImageDecodeCache so old-page textures are
// freed immediately rather than orphaned across the navigation.
TEST_F(CobaltDirectPictureQuadCheckerHoldoffTest,
       ClearCachesUnlocksDirectPictureImagesAndCancelsHoldoff) {
  const gfx::Size kViewportSize(1920, 1080);
  const gfx::Size kShelfSize(640, 360);
  host_impl()->active_tree()->SetDeviceViewportRect(gfx::Rect(kViewportSize));

  const PaintImage::Id image_id = PaintImage::GetNextId();
  PaintImage thumbnail =
      PaintImageBuilder::WithDefault()
          .set_id(image_id)
          .set_paint_image_generator(CreatePaintImageGenerator(kShelfSize))
          .set_animation_type(PaintImage::AnimationType::kStatic)
          .set_completion_state(PaintImage::CompletionState::kDone)
          .TakePaintImage();

  FakeRecordingSource recording(kShelfSize);
  PaintFlags bg_flags;
  bg_flags.setColor(SK_ColorDKGRAY);
  recording.add_draw_rect_with_flags(gfx::Rect(kShelfSize), bg_flags);
  recording.add_draw_image(thumbnail, gfx::Point(0, 0));
  recording.Rerecord();
  auto raster_source = base::MakeRefCounted<FakeRasterSource>(recording);

  SetupPendingTree(raster_source);
  host_impl()->pending_tree()->SetDeviceViewportRect(gfx::Rect(kViewportSize));
  pending_layer()->SetBounds(kShelfSize);
  pending_layer()->SetDrawsContent(true);
  CreateTransformNode(pending_layer());
  CreateEffectNode(pending_layer());
  UpdateDrawProperties(host_impl()->pending_tree());
  ActivateTree();

  LayerTreeImpl* tree = host_impl()->active_tree();
  FakePictureLayerImpl* layer = active_layer();
  layer->set_gpu_raster_max_texture_size(kViewportSize);

  ManagedMemoryPolicy policy(
      64 * 1024 * 1024, gpu::MemoryAllocation::CUTOFF_ALLOW_EVERYTHING, 64);
  host_impl()->SetMemoryPolicy(policy);
  host_impl()->SetTreePriority(SAME_PRIORITY_FOR_BOTH_TREES);
  host_impl()->tile_manager()->SetCheckerImagingForceDisabled(true);

  // Pin the thumbnail in direct mode, then trigger a brief animation to arm
  // the 400 ms holdoff timer.
  UpdateDrawProperties(tree);
  host_impl()->PrepareTiles();
  task_graph_runner()->RunTasksUntilIdleForTest();
  host_impl()->tile_manager()->PrepareToDraw();
  base::RunLoop().RunUntilIdle();

  const DirectPictureTileCoordinator* coordinator =
      host_impl()->tile_manager()->direct_picture_coordinator_for_testing();
  const DirectTilingController* controller =
      host_impl()->direct_tiling_controller_for_testing();
  ASSERT_NE(nullptr, coordinator);
  ASSERT_NE(nullptr, controller);
  ASSERT_TRUE(coordinator->HasLockedImages());

  GetTransformNode(layer)->has_potential_animation = true;
  SetLocalTransformChanged(layer);
  UpdateDrawProperties(tree);
  host_impl()->PrepareTiles();
  task_graph_runner()->RunTasksUntilIdleForTest();
  host_impl()->tile_manager()->PrepareToDraw();
  ASSERT_TRUE(controller->is_holdoff_active_for_testing());
  ASSERT_TRUE(controller->is_holdoff_timer_armed_for_testing());

  auto* gpu_cache =
      static_cast<GpuImageDecodeCache*>(host_impl()->GetImageDecodeCache());
  ASSERT_NE(nullptr, gpu_cache);
  ASSERT_GT(gpu_cache->GetNumCacheEntriesForTesting(), 0u);

  // Simulate navigation cache clear.
  host_impl()->ClearCaches();

  EXPECT_FALSE(coordinator->HasLockedImages());
  EXPECT_FALSE(coordinator->HasPendingDirectPictureImageUpdates());
  EXPECT_FALSE(controller->is_holdoff_active_for_testing());
  EXPECT_FALSE(controller->is_holdoff_timer_armed_for_testing());
  EXPECT_EQ(0u, gpu_cache->GetInUseCacheEntriesForTesting());
  EXPECT_EQ(0u, gpu_cache->GetNumCacheEntriesForTesting());
}

// Verifies the user experience when an app keeps a background video layer at
// opacity: 0 (not contributing to a drawn render surface, so visible_layer_rect
// can remain stale) while browsing shelves: the hidden zero-opacity video layer
// does not falsely suppress TileDrawQuad holdoff, whereas restoring opacity to
// 1.0 immediately detects active video playback and suppresses holdoff.
TEST_F(CobaltDirectPictureQuadHoldoffTest,
       ZeroOpacityVideoLayerDoesNotSuppressDirectPictureHoldoff) {
  const gfx::Size kViewportSize(1920, 1080);
  const gfx::Size kShelfSize(1920, 300);
  const gfx::Size kFocusSize(320, 180);

  auto shelf_raster = CreateNonSolidRasterSource(kShelfSize);
  auto focus_raster = CreateNonSolidRasterSource(kFocusSize);

  SetupPendingTree(nullptr);
  LayerTreeImpl* pending_tree = host_impl()->pending_tree();
  pending_tree->SetDeviceViewportRect(gfx::Rect(kViewportSize));

  SurfaceLayerImpl* pending_video = AddLayer<SurfaceLayerImpl>(pending_tree);
  pending_video->SetBounds(kViewportSize);
  pending_video->SetDrawsContent(true);
  pending_video->SetMayContainVideo(true);
  const viz::SurfaceId video_surface_id(
      viz::FrameSinkId(1, 2),
      viz::LocalSurfaceId(1, base::UnguessableToken::Create()));
  pending_video->SetRange(viz::SurfaceRange(std::nullopt, video_surface_id),
                          std::nullopt);
  const int video_id = pending_video->id();

  FakePictureLayerImpl* pending_shelf =
      AddLayer<FakePictureLayerImpl>(pending_tree, shelf_raster);
  pending_shelf->SetBounds(kShelfSize);
  pending_shelf->SetDrawsContent(true);
  pending_shelf->set_gpu_raster_max_texture_size(kViewportSize);
  const int shelf_id = pending_shelf->id();

  FakePictureLayerImpl* pending_focus =
      AddLayer<FakePictureLayerImpl>(pending_tree, focus_raster);
  pending_focus->SetBounds(kFocusSize);
  pending_focus->SetDrawsContent(true);
  pending_focus->set_gpu_raster_max_texture_size(kViewportSize);
  const int focus_id = pending_focus->id();

  pending_layer()->SetDrawsContent(false);
  CreateTransformNode(pending_layer());
  CreateEffectNode(pending_layer());

  CopyProperties(pending_layer(), pending_video);
  EffectNode& video_effect = CreateEffectNode(pending_video);
  video_effect.opacity = 1.0f;

  CopyProperties(pending_layer(), pending_shelf);
  CopyProperties(pending_layer(), pending_focus);
  CreateTransformNode(pending_focus);
  CreateEffectNode(pending_focus);

  UpdateDrawProperties(pending_tree);
  ActivateTree();

  LayerTreeImpl* tree = host_impl()->active_tree();
  tree->SetDeviceViewportRect(gfx::Rect(kViewportSize));
  auto* video_layer = static_cast<SurfaceLayerImpl*>(tree->LayerById(video_id));
  auto* shelf_layer =
      static_cast<FakePictureLayerImpl*>(tree->LayerById(shelf_id));
  auto* focus_layer =
      static_cast<FakePictureLayerImpl*>(tree->LayerById(focus_id));
  shelf_layer->set_gpu_raster_max_texture_size(kViewportSize);
  focus_layer->set_gpu_raster_max_texture_size(kViewportSize);

  // First draw with opacity 1.0 so video_layer obtains a non-empty
  // visible_layer_rect(), then drop its opacity to 0.0 (hidden).
  UpdateDrawProperties(tree);
  ASSERT_FALSE(video_layer->visible_layer_rect().IsEmpty());

  EffectTree& effect_tree = tree->property_trees()->effect_tree_mutable();
  effect_tree.Node(video_layer->effect_tree_index())->opacity = 0.0f;
  effect_tree.set_needs_update(true);
  tree->set_needs_update_draw_properties();
  UpdateDrawProperties(tree);
  ASSERT_FALSE(video_layer->contributes_to_drawn_render_surface());

  const DirectTilingController* controller =
      host_impl()->direct_tiling_controller_for_testing();
  ASSERT_NE(nullptr, controller);
  EXPECT_FALSE(controller->HasActiveVisibleVideoLayer(tree));

  // Animate focus_layer to arm holdoff, then stop the animation: hidden
  // zero-opacity video must not suppress post-animation holdoff.
  TransformTree& transform_tree =
      tree->property_trees()->transform_tree_mutable();
  TransformNode* focus_transform = GetTransformNode(focus_layer);
  focus_transform->has_potential_animation = true;
  focus_transform->is_currently_animating = true;
  transform_tree.set_needs_update(true);
  tree->set_needs_update_draw_properties();
  UpdateDrawProperties(tree);
  host_impl()->PrepareTiles();

  EXPECT_TRUE(controller->is_holdoff_active_for_testing());
  EXPECT_TRUE(controller->ShouldHoldDirectPictureTilesInTexture(tree));
  EXPECT_TRUE(shelf_layer->ShouldCacheTileInTexture());

  focus_transform = GetTransformNode(focus_layer);
  focus_transform->has_potential_animation = false;
  focus_transform->is_currently_animating = false;
  transform_tree.set_needs_update(true);
  tree->set_needs_update_draw_properties();
  UpdateDrawProperties(tree);

  EXPECT_TRUE(controller->ShouldHoldDirectPictureTilesInTexture(tree));
  EXPECT_TRUE(shelf_layer->ShouldCacheTileInTexture());

  // Restoring video opacity to 1.0 once stationary makes the video layer active
  // and immediately suppresses holdoff on static sibling shelves.
  effect_tree.Node(video_layer->effect_tree_index())->opacity = 1.0f;
  effect_tree.set_needs_update(true);
  tree->set_needs_update_draw_properties();
  UpdateDrawProperties(tree);

  EXPECT_TRUE(video_layer->contributes_to_drawn_render_surface());
  EXPECT_TRUE(controller->HasActiveVisibleVideoLayer(tree));
  EXPECT_FALSE(controller->ShouldHoldDirectPictureTilesInTexture(tree));
  EXPECT_FALSE(shelf_layer->ShouldCacheTileInTexture());
}

scoped_refptr<Animation> AddInfiniteTransformAnimation(
    ElementId element_id,
    AnimationTimeline* timeline) {
  auto animation = Animation::Create(AnimationIdProvider::NextAnimationId());
  timeline->AttachAnimation(animation);
  animation->AttachElement(element_id);
  auto curve = gfx::KeyframedTransformAnimationCurve::Create();
  gfx::TransformOperations from;
  from.AppendRotate(0.f, 0.f, 1.f, 0.f);
  gfx::TransformOperations to;
  to.AppendRotate(0.f, 0.f, 1.f, 360.f);
  curve->AddKeyframe(
      gfx::TransformKeyframe::Create(base::TimeDelta(), from, nullptr));
  curve->AddKeyframe(
      gfx::TransformKeyframe::Create(base::Seconds(1), to, nullptr));
  auto model = KeyframeModel::Create(
      std::move(curve), AnimationIdProvider::NextKeyframeModelId(),
      AnimationIdProvider::NextGroupId(),
      KeyframeModel::TargetPropertyId(TargetProperty::TRANSFORM));
  model->set_iterations(std::numeric_limits<double>::infinity());
  animation->AddKeyframeModel(std::move(model));
  return animation;
}

class CountingStubDecodeCache : public StubDecodeCache {
 public:
  bool UseCacheForDrawImage(const DrawImage& image) const override {
    return true;
  }

  std::optional<DirectPictureImageBinding>
  GetUploadedImageBindingForDirectPicture(
      const DrawImage& image) const override {
    ++uploaded_binding_lookup_count_;
    return std::nullopt;
  }

  size_t uploaded_binding_lookup_count() const {
    return uploaded_binding_lookup_count_;
  }

 private:
  mutable size_t uploaded_binding_lookup_count_ = 0;
};

class RecordingHostImplClient : public FakeLayerTreeHostImplClient {
 public:
  void SetNeedsPrepareTilesOnImplThread() override {
    ++prepare_tiles_requests_;
  }
  void SetNeedsRedrawOnImplThread() override { ++redraw_requests_; }
  void SetNeedsOneBeginImplFrameOnImplThread() override {
    ++begin_impl_frame_requests_;
  }
  bool IsInsideDraw() override { return is_inside_draw_; }

  void set_is_inside_draw(bool value) { is_inside_draw_ = value; }
  void reset_counts() {
    prepare_tiles_requests_ = 0;
    redraw_requests_ = 0;
    begin_impl_frame_requests_ = 0;
  }
  size_t prepare_tiles_requests() const { return prepare_tiles_requests_; }
  size_t redraw_requests() const { return redraw_requests_; }
  size_t begin_impl_frame_requests() const {
    return begin_impl_frame_requests_;
  }

 private:
  bool is_inside_draw_ = false;
  size_t prepare_tiles_requests_ = 0;
  size_t redraw_requests_ = 0;
  size_t begin_impl_frame_requests_ = 0;
};

class CobaltDirectPictureQuadDeferredTimerTest
    : public CobaltDirectPictureQuadCheckerTest {
 protected:
  void TearDown() override {
    if (mock_task_runner_) {
      mock_task_runner_->RunUntilIdle();
    }
    base::RunLoop().RunUntilIdle();
    CobaltDirectPictureQuadCheckerTest::TearDown();
    mock_task_runner_provider_.reset();
    mock_task_runner_.reset();
  }

  std::unique_ptr<FakeLayerTreeHostImpl> CreateHostImpl(
      const LayerTreeSettings& settings,
      TaskRunnerProvider* /*task_runner_provider*/,
      TaskGraphRunner* task_graph_runner) override {
    mock_task_runner_ = base::MakeRefCounted<base::TestMockTimeTaskRunner>();
    mock_task_runner_->AdvanceMockTickClock(base::Seconds(1));
    mock_task_runner_provider_ =
        std::make_unique<FakeImplTaskRunnerProvider>(mock_task_runner_);
    auto host = std::make_unique<FakeLayerTreeHostImpl>(
        settings, mock_task_runner_provider_.get(), task_graph_runner,
        mock_task_runner_);
    host->SetDirectTileCacheHoldoffTickClockForTesting(
        mock_task_runner_->GetMockTickClock());
    return host;
  }

  scoped_refptr<base::TestMockTimeTaskRunner> mock_task_runner_;
  std::unique_ptr<FakeImplTaskRunnerProvider> mock_task_runner_provider_;
};

class CobaltSingleTilePaddedTest : public CobaltDirectPictureQuadModeTest {
 public:
  CobaltSingleTilePaddedTest() {
    single_tile_visible_interest_area_ = true;
    single_tile_visible_only_ = false;
    use_direct_picture_quads_when_static_ = false;
  }
};

// Verifies the user experience when updating a browse screen containing many
// picture layers with direct tiling holdoff enabled: ScopedTreeScanCache keeps
// video/animation tree walks O(1) across the entire
// UpdateTiles()/PrepareTiles() pass (rather than O(L^2)), re-scans once the
// scope exits, and AnimationHost::GetTransformAnimationTarget() reads ticking
// animations and ignores removed ones.
TEST_F(CobaltDirectPictureQuadHoldoffTest,
       ScopedTreeScanCacheKeepsScanCountConstantAcrossManyLayers) {
  const gfx::Size kViewportSize(1920, 1080);
  auto raster_source = CreateNonSolidRasterSource(gfx::Size(200, 100));
  SetupPendingTree(raster_source);
  LayerTreeImpl* pending_tree = host_impl()->pending_tree();
  pending_tree->SetDeviceViewportRect(gfx::Rect(kViewportSize));
  pending_layer()->SetBounds(gfx::Size(200, 100));
  pending_layer()->SetDrawsContent(true);
  CreateTransformNode(pending_layer());
  CreateEffectNode(pending_layer());

  for (int i = 0; i < 20; ++i) {
    auto* extra = AddLayer<FakePictureLayerImpl>(pending_tree, raster_source);
    extra->SetBounds(gfx::Size(200, 100));
    extra->SetDrawsContent(true);
    CopyProperties(pending_layer(), extra);
  }
  UpdateDrawProperties(pending_tree);
  ActivateTree();

  LayerTreeImpl* tree = host_impl()->active_tree();
  tree->SetDeviceViewportRect(gfx::Rect(kViewportSize));
  const DirectTilingController* controller =
      host_impl()->direct_tiling_controller_for_testing();
  ASSERT_NE(nullptr, controller);

  ManagedMemoryPolicy policy(
      64 * 1024 * 1024, gpu::MemoryAllocation::CUTOFF_ALLOW_EVERYTHING, 64);
  host_impl()->SetMemoryPolicy(policy);
  host_impl()->SetTreePriority(SAME_PRIORITY_FOR_BOTH_TREES);

  const size_t before_prepare = controller->tree_scan_count_for_testing();
  tree->set_needs_update_tiles();
  host_impl()->PrepareTiles();
  const size_t during_prepare =
      controller->tree_scan_count_for_testing() - before_prepare;
  // At most one video scan and one animation scan for the entire 21-layer pass.
  EXPECT_GT(during_prepare, 0u);
  EXPECT_LE(during_prepare, 2u);

  // Outside the scope, querying the controller performs a fresh scan.
  const size_t before_outside = controller->tree_scan_count_for_testing();
  EXPECT_FALSE(controller->ShouldHoldDirectPictureTilesInTexture(tree));
  EXPECT_EQ(before_outside + 2u, controller->tree_scan_count_for_testing());

  // Verify GetTransformAnimationTarget() reads ticking animations and drops
  // them once the timeline is removed.
  scoped_refptr<AnimationTimeline> timeline =
      AnimationTimeline::Create(AnimationIdProvider::NextTimelineId());
  host_impl()->animation_host()->AddAnimationTimeline(timeline);
  AddAnimatedTransformToElementWithAnimation(ElementId(9501), timeline, 0.3, 0,
                                             -120);
  gfx::Transform target;
  EXPECT_TRUE(host_impl()->animation_host()->GetTransformAnimationTarget(
      ElementId(9501), ElementListType::ACTIVE, &target));
  EXPECT_FLOAT_EQ(-120.f, target.To2dTranslation().y());

  host_impl()->animation_host()->RemoveAnimationTimeline(timeline);
  EXPECT_FALSE(host_impl()->animation_host()->GetTransformAnimationTarget(
      ElementId(9501), ElementListType::ACTIVE, &target));
}

// Verifies the user experience when an infinite-iteration loading spinner
// animates alongside a stationary shelf under the 400 ms direct-tiling holdoff:
// the spinner stays cached in its own texture tile, while the infinite
// animation neither arms the holdoff timer nor pins the static shelf in VRAM. A
// finite navigation animation still activates holdoff, and once it finishes the
// shelf releases back to 0 B after 400 ms while the spinner stays cached.
TEST_F(CobaltDirectPictureQuadHoldoffTest,
       InfiniteSpinnerAnimationDoesNotPinHoldoffForStaticShelf) {
  const gfx::Size kViewportSize(1920, 1080);
  auto shelf_raster = CreateNonSolidRasterSource(gfx::Size(1920, 300));
  auto spinner_raster = CreateNonSolidRasterSource(gfx::Size(120, 120));
  SetupPendingTree(shelf_raster);
  LayerTreeImpl* pending_tree = host_impl()->pending_tree();
  pending_tree->SetDeviceViewportRect(gfx::Rect(kViewportSize));
  pending_layer()->SetBounds(gfx::Size(1920, 300));
  pending_layer()->SetDrawsContent(true);
  pending_layer()->set_gpu_raster_max_texture_size(kViewportSize);
  CreateTransformNode(pending_layer());
  CreateEffectNode(pending_layer());

  auto* pending_spinner =
      AddLayer<FakePictureLayerImpl>(pending_tree, spinner_raster);
  pending_spinner->SetBounds(gfx::Size(120, 120));
  pending_spinner->SetDrawsContent(true);
  pending_spinner->set_gpu_raster_max_texture_size(kViewportSize);
  const int spinner_id = pending_spinner->id();
  CopyProperties(pending_layer(), pending_spinner);
  TransformNode& spinner_transform = CreateTransformNode(pending_spinner);
  spinner_transform.element_id = ElementId(9601);
  spinner_transform.has_potential_animation = true;
  spinner_transform.is_currently_animating = true;
  CreateEffectNode(pending_spinner);

  scoped_refptr<AnimationTimeline> timeline =
      AnimationTimeline::Create(AnimationIdProvider::NextTimelineId());
  host_impl()->animation_host()->AddAnimationTimeline(timeline);
  scoped_refptr<Animation> spinner_anim =
      AddInfiniteTransformAnimation(ElementId(9601), timeline.get());

  UpdateDrawProperties(pending_tree);
  ActivateTree();
  LayerTreeImpl* tree = host_impl()->active_tree();
  tree->SetDeviceViewportRect(gfx::Rect(kViewportSize));
  FakePictureLayerImpl* shelf_layer = active_layer();
  auto* spinner_layer =
      static_cast<FakePictureLayerImpl*>(tree->LayerById(spinner_id));
  shelf_layer->set_gpu_raster_max_texture_size(kViewportSize);
  spinner_layer->set_gpu_raster_max_texture_size(kViewportSize);
  UpdateDrawProperties(tree);

  ManagedMemoryPolicy policy(
      64 * 1024 * 1024, gpu::MemoryAllocation::CUTOFF_ALLOW_EVERYTHING, 64);
  host_impl()->SetMemoryPolicy(policy);
  host_impl()->SetTreePriority(SAME_PRIORITY_FOR_BOTH_TREES);

  host_impl()->PrepareTiles();
  task_graph_runner()->RunTasksUntilIdleForTest();
  host_impl()->tile_manager()->PrepareToDraw();

  const DirectTilingController* controller =
      host_impl()->direct_tiling_controller_for_testing();
  ASSERT_NE(nullptr, controller);
  EXPECT_TRUE(spinner_layer->ShouldCacheTileInTexture());
  EXPECT_TRUE(spinner_layer->HighResTiling()->is_caching_in_texture());
  EXPECT_FALSE(shelf_layer->ShouldCacheTileInTexture());
  EXPECT_FALSE(shelf_layer->HighResTiling()->is_caching_in_texture());
  EXPECT_FALSE(controller->is_holdoff_active_for_testing());
  EXPECT_FALSE(controller->is_holdoff_timer_armed_for_testing());
  const size_t spinner_only_bytes =
      host_impl()->resource_pool()->memory_usage_bytes();
  EXPECT_GT(spinner_only_bytes, 0u);

  // Adding a finite animation on the same element triggers holdoff for the
  // static shelf, and dropping the finite animation lets holdoff expire back to
  // spinner-only memory after 400 ms.
  const int finite_id =
      AddAnimatedTransformToAnimation(spinner_anim.get(), 0.3, 10, 0);
  tree->set_needs_update_tiles();
  host_impl()->PrepareTiles();
  task_graph_runner()->RunTasksUntilIdleForTest();
  host_impl()->tile_manager()->PrepareToDraw();
  EXPECT_TRUE(controller->is_holdoff_active_for_testing());
  EXPECT_TRUE(shelf_layer->HighResTiling()->is_caching_in_texture());
  EXPECT_GT(host_impl()->resource_pool()->memory_usage_bytes(),
            spinner_only_bytes);

  spinner_anim->RemoveKeyframeModel(finite_id);
  holdoff_task_runner_->FastForwardBy(base::Milliseconds(400));
  EXPECT_FALSE(controller->is_holdoff_active_for_testing());
  EXPECT_FALSE(controller->is_holdoff_timer_armed_for_testing());
  host_impl()->PrepareTiles();
  EXPECT_FALSE(shelf_layer->HighResTiling()->is_caching_in_texture());
  EXPECT_TRUE(spinner_layer->HighResTiling()->is_caching_in_texture());
  EXPECT_EQ(spinner_only_bytes,
            host_impl()->resource_pool()->memory_usage_bytes());
}

// Verifies the user experience when a transition finishes on a TV home screen
// and commits a newly created visible static banner layer while direct-mode
// holdoff is still active (alongside a newly created offscreen banner):
// activating the pending tree before active-tree draw properties are
// recomputed keeps the visible banner's freshly rasterized texture instead of
// flipping it back to PictureDrawQuad, evicting it during
// CheckIfMoreTilesNeedToBePrepared(), and triggering a duplicate raster pass
// and trailing redraw, while keeping the offscreen banner uncached.
TEST_F(CobaltDirectPictureQuadHoldoffTest,
       ActivatingNewVisibleLayerPreservesTextureCacheBeforeDrawProperties) {
  const gfx::Size kViewportSize(1920, 1080);
  const gfx::Size kShelfSize(1920, 300);
  const gfx::Size kFocusSize(320, 180);
  const gfx::Size kBannerSize(1920, 288);

  auto shelf_raster = CreateNonSolidRasterSource(kShelfSize);
  auto focus_raster = CreateNonSolidRasterSource(kFocusSize);
  auto banner_raster = CreateNonSolidRasterSource(kBannerSize);

  SetupPendingTree(shelf_raster);
  LayerTreeImpl* pending_tree = host_impl()->pending_tree();
  pending_tree->SetDeviceViewportRect(gfx::Rect(kViewportSize));
  pending_layer()->SetBounds(kShelfSize);
  pending_layer()->SetDrawsContent(true);
  pending_layer()->set_gpu_raster_max_texture_size(kViewportSize);

  auto* pending_focus =
      AddLayer<FakePictureLayerImpl>(pending_tree, focus_raster);
  pending_focus->SetBounds(kFocusSize);
  pending_focus->SetDrawsContent(true);
  pending_focus->set_gpu_raster_max_texture_size(kViewportSize);
  const int focus_id = pending_focus->id();

  CreateTransformNode(pending_layer());
  CreateEffectNode(pending_layer());
  CopyProperties(pending_layer(), pending_focus);
  CreateTransformNode(pending_focus);
  CreateEffectNode(pending_focus);

  UpdateDrawProperties(pending_tree);
  ActivateTree();

  LayerTreeImpl* active_tree = host_impl()->active_tree();
  active_tree->SetDeviceViewportRect(gfx::Rect(kViewportSize));
  active_layer()->set_gpu_raster_max_texture_size(kViewportSize);
  auto* focus_layer =
      static_cast<FakePictureLayerImpl*>(active_tree->LayerById(focus_id));
  focus_layer->set_gpu_raster_max_texture_size(kViewportSize);
  UpdateDrawProperties(active_tree);

  ManagedMemoryPolicy policy(
      64 * 1024 * 1024, gpu::MemoryAllocation::CUTOFF_ALLOW_EVERYTHING, 64);
  host_impl()->SetMemoryPolicy(policy);
  host_impl()->SetTreePriority(SAME_PRIORITY_FOR_BOTH_TREES);

  // Arm the 400 ms holdoff with a brief animation on focus_layer, then stop it.
  TransformTree& active_transforms =
      active_tree->property_trees()->transform_tree_mutable();
  TransformNode* focus_transform = GetTransformNode(focus_layer);
  focus_transform->has_potential_animation = true;
  focus_transform->is_currently_animating = true;
  active_transforms.set_needs_update(true);
  active_tree->set_needs_update_draw_properties();
  UpdateDrawProperties(active_tree);
  host_impl()->PrepareTiles();
  task_graph_runner()->RunTasksUntilIdleForTest();
  host_impl()->tile_manager()->PrepareToDraw();

  focus_transform = GetTransformNode(focus_layer);
  focus_transform->has_potential_animation = false;
  focus_transform->is_currently_animating = false;
  active_transforms.set_needs_update(true);
  active_tree->set_needs_update_draw_properties();
  UpdateDrawProperties(active_tree);
  host_impl()->PrepareTiles();

  const DirectTilingController* controller =
      host_impl()->direct_tiling_controller_for_testing();
  ASSERT_NE(nullptr, controller);
  ASSERT_TRUE(controller->is_holdoff_active_for_testing());

  // Commit a brand-new visible banner and a brand-new offscreen banner while
  // holdoff is active, and rasterize the pending tree before activating.
  SetupPendingTree(shelf_raster);
  pending_tree = host_impl()->pending_tree();
  pending_tree->SetDeviceViewportRect(gfx::Rect(kViewportSize));

  auto* pending_banner =
      AddLayer<FakePictureLayerImpl>(pending_tree, banner_raster);
  pending_banner->SetBounds(kBannerSize);
  pending_banner->SetDrawsContent(true);
  pending_banner->set_gpu_raster_max_texture_size(kViewportSize);
  const int banner_id = pending_banner->id();

  auto* pending_offscreen =
      AddLayer<FakePictureLayerImpl>(pending_tree, banner_raster);
  pending_offscreen->SetBounds(kBannerSize);
  pending_offscreen->SetDrawsContent(true);
  pending_offscreen->set_gpu_raster_max_texture_size(kViewportSize);
  const int offscreen_id = pending_offscreen->id();

  CopyProperties(pending_layer(), pending_banner);
  CreateTransformNode(pending_banner);
  CreateEffectNode(pending_banner);

  CopyProperties(pending_layer(), pending_offscreen);
  TransformNode& offscreen_transform = CreateTransformNode(pending_offscreen);
  offscreen_transform.local.Translate(0.f, 1400.f);
  offscreen_transform.needs_local_transform_update = true;
  CreateEffectNode(pending_offscreen);

  pending_tree->set_needs_full_tree_sync(true);
  pending_tree->set_needs_update_draw_properties();
  UpdateDrawProperties(pending_tree);

  host_impl()->PrepareTiles();
  task_graph_runner()->RunTasksUntilIdleForTest();
  host_impl()->tile_manager()->PrepareToDraw();

  ASSERT_NE(nullptr, pending_banner->HighResTiling());
  ASSERT_TRUE(pending_banner->HighResTiling()->is_caching_in_texture());
  Tile* pending_tile = pending_banner->HighResTiling()->TileAt(0, 0);
  ASSERT_NE(nullptr, pending_tile);
  ASSERT_TRUE(pending_tile->draw_info().has_resource());
  ASSERT_EQ(TileDrawInfo::RESOURCE_MODE, pending_tile->draw_info().mode());
  const Tile::Id pending_tile_id = pending_tile->id();
  const size_t vram_before_activate =
      host_impl()->resource_pool()->memory_usage_bytes();

  // Activate without running UpdateDrawProperties(active_tree) so the newly
  // created active layer keeps its empty default visible_layer_rect().
  host_impl()->ActivateSyncTree();

  auto* active_banner =
      static_cast<FakePictureLayerImpl*>(active_tree->LayerById(banner_id));
  auto* active_offscreen =
      static_cast<FakePictureLayerImpl*>(active_tree->LayerById(offscreen_id));
  ASSERT_NE(nullptr, active_banner);
  ASSERT_NE(nullptr, active_offscreen);
  active_banner->set_gpu_raster_max_texture_size(kViewportSize);
  active_offscreen->set_gpu_raster_max_texture_size(kViewportSize);

  ASSERT_TRUE(active_banner->visible_layer_rect().IsEmpty());
  ASSERT_NE(nullptr, active_banner->HighResTiling());
  EXPECT_TRUE(active_banner->HighResTiling()->is_caching_in_texture());
  if (active_offscreen->HighResTiling()) {
    EXPECT_FALSE(active_offscreen->HighResTiling()->is_caching_in_texture());
  }

  host_impl()->tile_manager()->CheckIfMoreTilesNeedToBePreparedForTesting();
  Tile* active_tile = active_banner->HighResTiling()->TileAt(0, 0);
  ASSERT_NE(nullptr, active_tile);
  EXPECT_EQ(pending_tile_id, active_tile->id());
  EXPECT_TRUE(active_tile->draw_info().has_resource());
  EXPECT_EQ(TileDrawInfo::RESOURCE_MODE, active_tile->draw_info().mode());
  EXPECT_EQ(vram_before_activate,
            host_impl()->resource_pool()->memory_usage_bytes());

  // Updating draw properties and preparing tiles keeps the same ready tile
  // resource without scheduling a duplicate raster task.
  UpdateDrawProperties(active_tree);
  host_impl()->PrepareTiles();
  active_tile = active_banner->HighResTiling()->TileAt(0, 0);
  ASSERT_NE(nullptr, active_tile);
  EXPECT_EQ(pending_tile_id, active_tile->id());
  EXPECT_TRUE(active_tile->draw_info().has_resource());
  EXPECT_TRUE(active_tile->draw_info().IsReadyToDraw());
  EXPECT_EQ(TileDrawInfo::RESOURCE_MODE, active_tile->draw_info().mode());
  EXPECT_FALSE(active_tile->HasRasterTask());
  EXPECT_FALSE(active_offscreen->ShouldCacheTileInTexture());
}

// Verifies the user experience when single-frame (non-animated) main-thread
// commits arrive mid-navigation burst on a TV home screen: impl-side
// invalidations and commits arriving while idle do not extend or arm holdoff,
// a real commit activating during an active 400 ms holdoff extends the window
// so a stale teardown timer does not inject a redraw right after the commit,
// and repeated non-animated commits still expire at the 2x holdoff (800 ms)
// cap so static textures return to 0 B.
TEST_F(CobaltDirectPictureQuadHoldoffTest,
       MainThreadCommitExtendsActiveHoldoffWithinBoundedCap) {
  const gfx::Size kViewportSize(1920, 1080);
  const gfx::Size kShelfSize(1920, 300);
  const gfx::Size kFocusSize(320, 180);

  auto shelf_raster = CreateNonSolidRasterSource(kShelfSize);
  auto focus_raster = CreateNonSolidRasterSource(kFocusSize);

  SetupPendingTree(shelf_raster);
  LayerTreeImpl* pending_tree = host_impl()->pending_tree();
  pending_tree->SetDeviceViewportRect(gfx::Rect(kViewportSize));
  pending_tree->set_source_frame_number(1);
  pending_layer()->SetBounds(kShelfSize);
  pending_layer()->SetDrawsContent(true);
  pending_layer()->set_gpu_raster_max_texture_size(kViewportSize);

  auto* pending_focus =
      AddLayer<FakePictureLayerImpl>(pending_tree, focus_raster);
  pending_focus->SetBounds(kFocusSize);
  pending_focus->SetDrawsContent(true);
  pending_focus->set_gpu_raster_max_texture_size(kViewportSize);
  const int focus_id = pending_focus->id();

  CreateTransformNode(pending_layer());
  CreateEffectNode(pending_layer());
  CopyProperties(pending_layer(), pending_focus);
  CreateTransformNode(pending_focus);
  CreateEffectNode(pending_focus);

  UpdateDrawProperties(pending_tree);
  ActivateTree();

  LayerTreeImpl* active_tree = host_impl()->active_tree();
  active_tree->SetDeviceViewportRect(gfx::Rect(kViewportSize));
  active_layer()->set_gpu_raster_max_texture_size(kViewportSize);
  auto* focus_layer =
      static_cast<FakePictureLayerImpl*>(active_tree->LayerById(focus_id));
  focus_layer->set_gpu_raster_max_texture_size(kViewportSize);
  UpdateDrawProperties(active_tree);

  ManagedMemoryPolicy policy(
      64 * 1024 * 1024, gpu::MemoryAllocation::CUTOFF_ALLOW_EVERYTHING, 64);
  host_impl()->SetMemoryPolicy(policy);
  host_impl()->SetTreePriority(SAME_PRIORITY_FOR_BOTH_TREES);

  const DirectTilingController* controller =
      host_impl()->direct_tiling_controller_for_testing();
  ASSERT_NE(nullptr, controller);

  auto arm_holdoff = [&]() -> size_t {
    TransformTree& transforms =
        active_tree->property_trees()->transform_tree_mutable();
    TransformNode* node = GetTransformNode(focus_layer);
    node->has_potential_animation = true;
    node->is_currently_animating = true;
    transforms.set_needs_update(true);
    active_tree->set_needs_update_draw_properties();
    UpdateDrawProperties(active_tree);
    host_impl()->PrepareTiles();
    task_graph_runner()->RunTasksUntilIdleForTest();
    host_impl()->tile_manager()->PrepareToDraw();

    node = GetTransformNode(focus_layer);
    node->has_potential_animation = false;
    node->is_currently_animating = false;
    transforms.set_needs_update(true);
    active_tree->set_needs_update_draw_properties();
    UpdateDrawProperties(active_tree);
    host_impl()->PrepareTiles();
    EXPECT_TRUE(controller->is_holdoff_active_for_testing());
    const size_t bytes = host_impl()->resource_pool()->memory_usage_bytes();
    EXPECT_GT(bytes, 0u);
    return bytes;
  };

  auto commit_static_frame = [&](int source_frame_number) {
    SetupPendingTree(shelf_raster);
    host_impl()->pending_tree()->SetDeviceViewportRect(
        gfx::Rect(kViewportSize));
    host_impl()->pending_tree()->set_source_frame_number(source_frame_number);
    ActivateTree();
    active_layer()->set_gpu_raster_max_texture_size(kViewportSize);
    focus_layer->set_gpu_raster_max_texture_size(kViewportSize);
  };

  // 1. Impl-side invalidation (unchanged source_frame_number) does not extend.
  arm_holdoff();
  holdoff_task_runner_->FastForwardBy(base::Milliseconds(200));
  ASSERT_TRUE(controller->is_holdoff_active_for_testing());
  PerformImplSideInvalidation();
  ASSERT_EQ(active_tree->source_frame_number(),
            host_impl()->pending_tree()->source_frame_number());
  ActivateTree();
  holdoff_task_runner_->FastForwardBy(base::Milliseconds(200));
  EXPECT_FALSE(controller->is_holdoff_active_for_testing());
  host_impl()->PrepareTiles();
  EXPECT_EQ(0u, host_impl()->resource_pool()->memory_usage_bytes());

  // 2. A non-animated commit while idle does not arm holdoff.
  commit_static_frame(2);
  EXPECT_FALSE(controller->is_holdoff_active_for_testing());
  EXPECT_FALSE(controller->is_holdoff_timer_armed_for_testing());

  // 3. A non-animated commit at t = 200 ms extends the 400 ms holdoff to 600ms.
  const size_t burst_vram_bytes = arm_holdoff();
  holdoff_task_runner_->FastForwardBy(base::Milliseconds(200));
  commit_static_frame(3);
  holdoff_task_runner_->FastForwardBy(base::Milliseconds(250));
  EXPECT_TRUE(controller->is_holdoff_active_for_testing());
  EXPECT_EQ(burst_vram_bytes,
            host_impl()->resource_pool()->memory_usage_bytes());
  holdoff_task_runner_->FastForwardBy(base::Milliseconds(150));
  EXPECT_FALSE(controller->is_holdoff_active_for_testing());
  host_impl()->PrepareTiles();
  EXPECT_EQ(0u, host_impl()->resource_pool()->memory_usage_bytes());

  // 4. Repeated non-animated commits every 150 ms still expire at the 2x
  // holdoff cap (800 ms after the animation ended).
  arm_holdoff();
  for (int i = 0; i < 5; ++i) {
    holdoff_task_runner_->FastForwardBy(base::Milliseconds(150));
    EXPECT_TRUE(controller->is_holdoff_active_for_testing());
    commit_static_frame(4 + i);
  }
  holdoff_task_runner_->FastForwardBy(base::Milliseconds(50));
  EXPECT_FALSE(controller->is_holdoff_active_for_testing());
  host_impl()->PrepareTiles();
  EXPECT_EQ(0u, host_impl()->resource_pool()->memory_usage_bytes());
}

// Verifies the user experience on a steady-state direct-mode home screen: once
// a static shelf tile has already switched to PICTURE_QUAD_MODE with no
// remaining texture handoff, subsequent PrepareTiles() passes skip
// GetUploadedImageBindingForDirectPicture() so worker image-decode locks are
// not contended unnecessarily.
TEST_F(CobaltDirectPictureQuadModeTest,
       SettledPictureQuadTileSkipsUploadedImageBindingLookup) {
  CountingStubDecodeCache counting_cache;
  FakeRasterBufferProviderImpl raster_buffer_provider;
  host_impl()->tile_manager()->FinishTasksAndCleanUp();
  host_impl()->tile_manager()->SetResources(
      host_impl()->resource_pool(), &counting_cache, task_graph_runner(),
      &raster_buffer_provider, /*use_gpu_rasterization=*/true,
      /*pending_raster_queries=*/nullptr);

  const gfx::Size kSize(320, 180);
  PaintImage thumbnail =
      PaintImageBuilder::WithDefault()
          .set_id(PaintImage::GetNextId())
          .set_paint_image_generator(CreatePaintImageGenerator(kSize))
          .set_animation_type(PaintImage::AnimationType::kStatic)
          .set_completion_state(PaintImage::CompletionState::kDone)
          .TakePaintImage();
  FakeRecordingSource recording(kSize);
  recording.add_draw_image(thumbnail, gfx::Point(0, 0));
  recording.Rerecord();
  auto raster_source = base::MakeRefCounted<FakeRasterSource>(recording);

  SetupPendingTree(raster_source);
  pending_layer()->SetBounds(kSize);
  pending_layer()->SetDrawsContent(true);
  CreateTransformNode(pending_layer());
  CreateEffectNode(pending_layer());
  UpdateDrawProperties(host_impl()->pending_tree());
  ActivateTree();
  UpdateDrawProperties(host_impl()->active_tree());

  ManagedMemoryPolicy policy(
      64 * 1024 * 1024, gpu::MemoryAllocation::CUTOFF_ALLOW_EVERYTHING, 64);
  host_impl()->SetMemoryPolicy(policy);
  host_impl()->SetTreePriority(SAME_PRIORITY_FOR_BOTH_TREES);
  host_impl()->tile_manager()->SetCheckerImagingForceDisabled(true);

  host_impl()->PrepareTiles();
  ASSERT_EQ(TileDrawInfo::PICTURE_QUAD_MODE,
            active_layer()->HighResTiling()->TileAt(0, 0)->draw_info().mode());
  EXPECT_EQ(0u, counting_cache.uploaded_binding_lookup_count());

  // Re-running PrepareTiles while already settled must still avoid the lookup.
  host_impl()->active_tree()->set_needs_update_tiles();
  host_impl()->PrepareTiles();
  EXPECT_EQ(0u, counting_cache.uploaded_binding_lookup_count());

  host_impl()->tile_manager()->FinishTasksAndCleanUp();
  ClearLayersAndHost();
}

// Verifies the user experience when a scheduled animating tile is deleted
// before its canceled raster task completes (and when another tile flips from
// texture caching to direct mode) while an unrelated warm unused texture is in
// ResourcePool: targeted eviction reclaims only the flipped direct-mode tile's
// backing and preserves the unrelated warm unused resource.
TEST_F(CobaltDirectPictureQuadModeTest,
       CanceledDeletedTileAndDirectFlipPreserveWarmUnusedResource) {
  const gfx::Size kViewportSize(1920, 1080);
  auto raster_source = CreateNonSolidRasterSource(gfx::Size(320, 180));
  SetupPendingTree(raster_source);
  LayerTreeImpl* pending_tree = host_impl()->pending_tree();
  pending_tree->SetDeviceViewportRect(gfx::Rect(kViewportSize));
  pending_layer()->SetBounds(gfx::Size(320, 180));
  pending_layer()->SetDrawsContent(true);
  pending_layer()->set_gpu_raster_max_texture_size(kViewportSize);
  TransformNode& anim_node = CreateTransformNode(pending_layer());
  anim_node.has_potential_animation = true;
  anim_node.is_currently_animating = true;
  CreateEffectNode(pending_layer());
  UpdateDrawProperties(pending_tree);
  ActivateTree();

  LayerTreeImpl* tree = host_impl()->active_tree();
  tree->SetDeviceViewportRect(gfx::Rect(kViewportSize));
  FakePictureLayerImpl* layer = active_layer();
  layer->set_gpu_raster_max_texture_size(kViewportSize);
  UpdateDrawProperties(tree);

  ManagedMemoryPolicy policy(
      64 * 1024 * 1024, gpu::MemoryAllocation::CUTOFF_ALLOW_EVERYTHING, 64);
  host_impl()->SetMemoryPolicy(policy);
  host_impl()->SetTreePriority(SAME_PRIORITY_FOR_BOTH_TREES);

  // Park an unrelated warm unused resource (distinct size so it is not reused).
  ResourcePool::InUsePoolResource warm_res =
      host_impl()->resource_pool()->AcquireResource(
          gfx::Size(64, 64), viz::SinglePlaneFormat::kRGBA_8888,
          gfx::ColorSpace::CreateSRGB());
  host_impl()->resource_pool()->ReleaseResource(std::move(warm_res));
  ASSERT_EQ(1u,
            host_impl()->resource_pool()->GetTotalResourceCountForTesting());

  // 1. Schedule a raster task for the animating tile, then delete the tile by
  // releasing tile resources before running tasks so the canceled completion
  // sees !tile. The unrelated warm unused resource must survive.
  host_impl()->PrepareTiles();
  ASSERT_GE(host_impl()->resource_pool()->GetTotalResourceCountForTesting(),
            2u);
  layer->HighResTiling()->Reset();
  host_impl()->PrepareTiles();
  task_graph_runner()->RunTasksUntilIdleForTest();
  host_impl()->tile_manager()->PrepareToDraw();
  EXPECT_GE(host_impl()->resource_pool()->GetTotalResourceCountForTesting(),
            1u);

  // Advance to the next frame and recreate/rasterize the animating tile, then
  // flip it back to static direct mode: only the flipped tile's resource is
  // evicted; the unrelated warm unused resource remains.
  host_impl()->AdvanceToNextFrame(base::Milliseconds(16));
  tree->set_needs_update_tiles();
  UpdateDrawProperties(tree);
  host_impl()->PrepareTiles();
  task_graph_runner()->RunTasksUntilIdleForTest();
  host_impl()->tile_manager()->PrepareToDraw();
  ASSERT_NE(nullptr, layer->HighResTiling()->TileAt(0, 0));
  ASSERT_TRUE(layer->HighResTiling()->TileAt(0, 0)->draw_info().has_resource());
  ASSERT_GT(host_impl()->resource_pool()->memory_usage_bytes(), 0u);
  const size_t before_flip_count =
      host_impl()->resource_pool()->GetTotalResourceCountForTesting();
  ASSERT_GE(before_flip_count, 2u);

  GetTransformNode(layer)->has_potential_animation = false;
  GetTransformNode(layer)->is_currently_animating = false;
  SetLocalTransformChanged(layer);
  UpdateDrawProperties(tree);
  host_impl()->PrepareTiles();
  EXPECT_EQ(0u, host_impl()->resource_pool()->memory_usage_bytes());
  EXPECT_EQ(before_flip_count - 1u,
            host_impl()->resource_pool()->GetTotalResourceCountForTesting());
}

// Verifies the user experience under ALLOW_ABSOLUTE_MINIMUM (0% prepaint) when
// an incoming offscreen shelf's animated-target tile exceeds the shared
// min(15%, 8 MB) lookahead cap: the visible tile (distance 0) is rasterized and
// never evicted, while the oversized offscreen lookahead tile is skipped.
TEST_F(CobaltSingleTileVisibleTest,
       DirectAnimatedTargetLookaheadRespectsCapAndDoesNotEvictVisibleTiles) {
  const gfx::Size kViewportSize(1920, 1080);
  const gfx::Size kVisibleSize(256, 256);
  const gfx::Size kIncomingSize(1920, 705);
  auto visible_raster = CreateNonSolidRasterSource(kVisibleSize);
  auto incoming_raster = CreateNonSolidRasterSource(kIncomingSize);
  SetupPendingTree(visible_raster);
  LayerTreeImpl* pending_tree = host_impl()->pending_tree();
  pending_tree->SetDeviceViewportRect(gfx::Rect(kViewportSize));
  pending_layer()->SetBounds(kVisibleSize);
  pending_layer()->SetDrawsContent(true);
  pending_layer()->set_gpu_raster_max_texture_size(kViewportSize);

  TransformNode& anim_node = CreateTransformNode(pending_layer());
  anim_node.element_id = ElementId(9701);
  anim_node.has_potential_animation = true;
  anim_node.is_currently_animating = true;
  CreateEffectNode(pending_layer());

  auto* pending_incoming =
      AddLayer<FakePictureLayerImpl>(pending_tree, incoming_raster);
  pending_incoming->SetBounds(kIncomingSize);
  pending_incoming->SetDrawsContent(true);
  pending_incoming->set_gpu_raster_max_texture_size(kViewportSize);
  const int incoming_id = pending_incoming->id();
  CopyProperties(pending_layer(), pending_incoming);
  pending_incoming->SetOffsetToTransformParent(gfx::Vector2dF(0.f, 1410.f));

  scoped_refptr<AnimationTimeline> timeline =
      AnimationTimeline::Create(AnimationIdProvider::NextTimelineId());
  host_impl()->animation_host()->AddAnimationTimeline(timeline);
  AddAnimatedTransformToElementWithAnimation(ElementId(9701), timeline, 0.3, 0,
                                             -705);

  UpdateDrawProperties(pending_tree);
  ActivateTree();

  // Hard limit = 8 MB -> 15% lookahead cap = 1.2 MB, larger than the 256 KB
  // visible tile but smaller than a 1920x288 (~2.2 MB) or 1920x708 (~5.4 MB)
  // incoming shelf tile.
  constexpr size_t kHardLimitBytes = 8 * 1024 * 1024;
  ManagedMemoryPolicy policy(
      kHardLimitBytes, gpu::MemoryAllocation::CUTOFF_ALLOW_REQUIRED_ONLY, 64);
  host_impl()->SetMemoryPolicy(policy);
  host_impl()->SetTreePriority(SAME_PRIORITY_FOR_BOTH_TREES);
  ASSERT_EQ(kHardLimitBytes,
            host_impl()->global_tile_state().hard_memory_limit_in_bytes);

  LayerTreeImpl* tree = host_impl()->active_tree();
  tree->SetDeviceViewportRect(gfx::Rect(kViewportSize));
  FakePictureLayerImpl* visible_layer = active_layer();
  auto* incoming_layer =
      static_cast<FakePictureLayerImpl*>(tree->LayerById(incoming_id));
  visible_layer->set_gpu_raster_max_texture_size(kViewportSize);
  incoming_layer->set_gpu_raster_max_texture_size(kViewportSize);
  UpdateDrawProperties(tree);

  ASSERT_NE(nullptr, incoming_layer->HighResTiling());
  Tile* incoming_tile = incoming_layer->HighResTiling()->TileAt(0, 0);
  ASSERT_NE(nullptr, incoming_tile);
  EXPECT_TRUE(
      incoming_layer->HighResTiling()->IsSkewportLookaheadTile(incoming_tile));
  ASSERT_GT(
      static_cast<size_t>(incoming_tile->desired_texture_size().GetArea()) * 4u,
      (kHardLimitBytes / 100u) * 15u);

  host_impl()->PrepareTiles();
  task_graph_runner()->RunTasksUntilIdleForTest();
  host_impl()->tile_manager()->PrepareToDraw();

  Tile* visible_tile = visible_layer->HighResTiling()->TileAt(0, 0);
  ASSERT_NE(nullptr, visible_tile);
  EXPECT_TRUE(visible_tile->draw_info().IsReadyToDraw());
  EXPECT_FALSE(incoming_tile->draw_info().has_resource());
  EXPECT_FALSE(incoming_tile->HasRasterTask());
}

// Verifies the user experience when UpdateAnimationState() finishes a scroll
// while the compositor client is still inside DrawLayers() (IsInsideDraw() ==
// true): DirectTilingController schedules PrepareTiles asynchronously instead
// of running synchronously and dropping SetNeedsRedraw(), so the subsequent
// PrepareTiles() outside draw drains the checker invalidation and requests a
// redraw.
TEST_F(CobaltDirectPictureQuadCheckerTest,
       UpdateAnimationStateInsideDrawDefersPrepareTilesAndPreservesRedraw) {
  RecordingHostImplClient recording_client;
  FakeRenderingStatsInstrumentation stats;
  LayerTreeSettings settings = CreateSettings();
  auto runner = base::MakeRefCounted<base::TestMockTimeTaskRunner>();
  runner->AdvanceMockTickClock(base::Seconds(1));
  FakeImplTaskRunnerProvider runner_provider(runner);
  TestTaskGraphRunner local_graph_runner;
  struct LocalHostImpl : public LayerTreeHostImpl {
    LocalHostImpl(const LayerTreeSettings& s,
                  LayerTreeHostImplClient* c,
                  TaskRunnerProvider* trp,
                  RenderingStatsInstrumentation* rsi,
                  TaskGraphRunner* tgr,
                  scoped_refptr<base::SequencedTaskRunner> img_runner)
        : LayerTreeHostImpl(
              s,
              c,
              trp,
              rsi,
              tgr,
              AnimationHost::CreateForTesting(ThreadInstance::kImpl),
              nullptr,
              0,
              std::move(img_runner),
              nullptr) {}
    ~LocalHostImpl() override {
      if (layer_tree_frame_sink()) {
        ReleaseLayerTreeFrameSink();
      }
    }
  };
  auto sink = FakeLayerTreeFrameSink::Create3dForGpuRasterization();
  LocalHostImpl local_host(settings, &recording_client, &runner_provider,
                           &stats, &local_graph_runner, runner);
  local_host.SetDirectTileCacheHoldoffTickClockForTesting(
      runner->GetMockTickClock());
  local_host.SetVisible(true);
  ASSERT_TRUE(local_host.InitializeFrameSink(sink.get()));
  local_host.WillBeginImplFrame(viz::CreateBeginFrameArgsForTesting(
      BEGINFRAME_FROM_HERE, 0, 1, runner->NowTicks()));
  local_host.active_tree()->SetDeviceViewportRect(gfx::Rect(1920, 1080));
  local_host.SetMemoryPolicy(ManagedMemoryPolicy(
      64 * 1024 * 1024, gpu::MemoryAllocation::CUTOFF_ALLOW_EVERYTHING, 64));
  local_host.SetTreePriority(SAME_PRIORITY_FOR_BOTH_TREES);

  const gfx::Size kSize(640, 360);
  PaintImage thumbnail =
      PaintImageBuilder::WithDefault()
          .set_id(PaintImage::GetNextId())
          .set_paint_image_generator(CreatePaintImageGenerator(kSize))
          .set_animation_type(PaintImage::AnimationType::kStatic)
          .set_completion_state(PaintImage::CompletionState::kDone)
          .TakePaintImage();
  FakeRecordingSource recording(kSize);
  recording.add_draw_image(thumbnail, gfx::Point(0, 0));
  recording.Rerecord();
  auto raster_source = base::MakeRefCounted<FakeRasterSource>(recording);

  local_host.CreatePendingTree();
  LayerTreeImpl* pending = local_host.pending_tree();
  pending->SetDeviceViewportRect(gfx::Rect(1920, 1080));
  auto* root = AddLayer<FakePictureLayerImpl>(pending, raster_source);
  root->SetBounds(kSize);
  root->SetDrawsContent(true);
  root->set_gpu_raster_max_texture_size(gfx::Size(1920, 1080));
  SetupRootProperties(root);
  CreateTransformNode(root);
  CreateEffectNode(root);
  GetTransformNode(root)->has_potential_animation = true;
  UpdateDrawProperties(pending);
  local_host.ActivateSyncTree();

  auto* active = static_cast<FakePictureLayerImpl*>(
      local_host.active_tree()->LayerById(root->id()));
  active->set_gpu_raster_max_texture_size(gfx::Size(1920, 1080));
  UpdateDrawProperties(local_host.active_tree());
  ASSERT_TRUE(local_host.use_gpu_rasterization());
  ASSERT_TRUE(active->ShouldCacheTileInTexture());
  local_host.PrepareTiles();
  local_graph_runner.RunTasksUntilIdleForTest();
  local_host.tile_manager()->PrepareToDraw();
  runner->FastForwardBy(AsyncCheckerImagePolicy::kMaxAsyncDecodePauseDuration);
  ASSERT_TRUE(local_host.tile_manager()->HasPendingCheckerInvalidations());

  GetTransformNode(active)->has_potential_animation = false;
  SetLocalTransformChanged(active);
  local_host.active_tree()->set_needs_update_draw_properties();

  recording_client.reset_counts();
  recording_client.set_is_inside_draw(true);
  local_host.UpdateAnimationState(/*start_ready_animations=*/true);
  EXPECT_GT(recording_client.prepare_tiles_requests(), 0u);
  EXPECT_TRUE(local_host.tile_manager()->HasPendingCheckerInvalidations());
  EXPECT_EQ(0u, recording_client.redraw_requests());

  recording_client.set_is_inside_draw(false);
  local_host.PrepareTiles();
  local_graph_runner.RunTasksUntilIdleForTest();
  local_host.tile_manager()->PrepareToDraw();
  runner->RunUntilIdle();
  EXPECT_FALSE(local_host.tile_manager()->HasPendingCheckerInvalidations());
  EXPECT_GT(recording_client.redraw_requests(), 0u);

  local_host.ReleaseLayerTreeFrameSink();
}

// Verifies the user experience when direct_picture_quad_cache_holdoff is zero
// and a decoded thumbnail finishes while an animation stays active with no
// further BeginFrames: the 500 ms deferral wakeup timer fires on the mock clock
// and schedules PrepareTiles so the thumbnail never stays checkered forever.
TEST_F(CobaltDirectPictureQuadDeferredTimerTest,
       CheckerInvalidationDeferralTimerFlushesWithoutBeginFrames) {
  const gfx::Size kSize(640, 360);
  PaintImage thumbnail =
      PaintImageBuilder::WithDefault()
          .set_id(PaintImage::GetNextId())
          .set_paint_image_generator(CreatePaintImageGenerator(kSize))
          .set_animation_type(PaintImage::AnimationType::kStatic)
          .set_completion_state(PaintImage::CompletionState::kDone)
          .TakePaintImage();
  FakeRecordingSource recording(kSize);
  recording.add_draw_image(thumbnail, gfx::Point(0, 0));
  recording.Rerecord();
  auto raster_source = base::MakeRefCounted<FakeRasterSource>(recording);

  SetupPendingTree(raster_source);
  pending_layer()->SetBounds(kSize);
  pending_layer()->SetDrawsContent(true);
  pending_layer()->set_gpu_raster_max_texture_size(gfx::Size(1920, 1080));
  TransformNode& node = CreateTransformNode(pending_layer());
  node.has_potential_animation = true;
  CreateEffectNode(pending_layer());
  UpdateDrawProperties(host_impl()->pending_tree());
  ActivateTree();
  active_layer()->set_gpu_raster_max_texture_size(gfx::Size(1920, 1080));
  UpdateDrawProperties(host_impl()->active_tree());

  host_impl()->SetMemoryPolicy(ManagedMemoryPolicy(
      64 * 1024 * 1024, gpu::MemoryAllocation::CUTOFF_ALLOW_EVERYTHING, 64));
  host_impl()->SetTreePriority(SAME_PRIORITY_FOR_BOTH_TREES);

  host_impl()->PrepareTiles();
  task_graph_runner()->RunTasksUntilIdleForTest();
  host_impl()->tile_manager()->PrepareToDraw();
  mock_task_runner_->FastForwardBy(
      AsyncCheckerImagePolicy::kMaxAsyncDecodePauseDuration);

  const DirectTilingController* controller =
      host_impl()->direct_tiling_controller_for_testing();
  ASSERT_NE(nullptr, controller);
  ASSERT_TRUE(host_impl()->tile_manager()->HasPendingCheckerInvalidations());
  ASSERT_FALSE(host_impl()
                   ->tile_manager()
                   ->checker_image_tracker()
                   .oldest_pending_invalidation_time()
                   .is_null());
  EXPECT_TRUE(controller->is_checker_invalidation_timer_armed_for_testing());

  host_impl()->client()->reset_did_request_impl_side_invalidation();
  mock_task_runner_->FastForwardBy(base::Milliseconds(500));
  EXPECT_FALSE(controller->is_checker_invalidation_timer_armed_for_testing());
  // Because the layer is still animating in texture mode, the expired timer
  // triggers impl-side invalidation (or PrepareTiles if static) without waiting
  // for another BeginFrame.
  EXPECT_TRUE(host_impl()->client()->did_request_impl_side_invalidation() ||
              host_impl()->prepare_tiles_needed());
}

// Verifies the user experience when TileSizeCalculator runs repeatedly across
// frames for an unchanged sub-viewport shelf: strip-merge solid-color analysis
// is cached per DisplayItemList, re-evaluated when a new DisplayItemList
// replaces it, and invalidated by ClearCobaltStripMergeCache().
TEST_F(CobaltDirectPictureQuadModeTest,
       TileSizeCalculatorCachesStripMergeAnalysisPerDisplayItemList) {
  const gfx::Size kViewportSize(1920, 1080);
  const gfx::Size kShelfSize(1920, 500);
  host_impl()->active_tree()->SetDeviceViewportRect(gfx::Rect(kViewportSize));
  auto dense_raster = FakeRasterSource::CreateFilled(kShelfSize);
  SetupPendingTree(dense_raster);
  host_impl()->pending_tree()->SetDeviceViewportRect(gfx::Rect(kViewportSize));

  FakePictureLayerImpl* layer = pending_layer();
  layer->SetBounds(kShelfSize);
  layer->SetDrawsContent(true);
  layer->set_gpu_raster_max_texture_size(kViewportSize);
  UpdateDrawProperties(host_impl()->pending_tree());

  TileSizeCalculator calculator(layer);
  EXPECT_EQ(gfx::Size(1920, 500), calculator.CalculateTileSize(kShelfSize));
  EXPECT_EQ(1u, calculator.strip_merge_eval_count_for_testing());
  EXPECT_EQ(gfx::Size(1920, 500), calculator.CalculateTileSize(kShelfSize));
  EXPECT_EQ(1u, calculator.strip_merge_eval_count_for_testing());

  // Swap to a new DisplayItemList with a solid bottom strip: cache misses and
  // switches back to 1920x288 GPU strips.
  FakeRecordingSource sparse_recording(kShelfSize);
  PaintFlags red_flags;
  red_flags.setColor(SK_ColorRED);
  sparse_recording.add_draw_rect_with_flags(gfx::Rect(kShelfSize), red_flags);
  PaintFlags blend_flags;
  blend_flags.setColor(SK_ColorBLUE);
  blend_flags.setBlendMode(SkBlendMode::kMultiply);
  blend_flags.setAlphaf(0.5f);
  sparse_recording.add_draw_rect_with_flags(gfx::Rect(0, 0, 1920, 100),
                                            blend_flags);
  sparse_recording.Rerecord();
  auto sparse_raster = base::MakeRefCounted<FakeRasterSource>(sparse_recording);
  layer->ReleaseTileResources();
  layer->SetRasterSource(sparse_raster, Region(gfx::Rect(kShelfSize)));
  EXPECT_EQ(gfx::Size(1920, 288), calculator.CalculateTileSize(kShelfSize));
  EXPECT_EQ(2u, calculator.strip_merge_eval_count_for_testing());

  calculator.ClearCobaltStripMergeCache();
  EXPECT_EQ(gfx::Size(1920, 288), calculator.CalculateTileSize(kShelfSize));
  EXPECT_EQ(3u, calculator.strip_merge_eval_count_for_testing());
}

// Verifies the user experience when single_tile_visible_interest_area is
// enabled with single_tile_visible_only disabled: a 256 content-pixel margin
// around the visible rect is retained for adjacent strip tiles while distant
// strips stay unallocated.
TEST_F(CobaltSingleTilePaddedTest,
       SingleTileVisibleInterestAreaWithVisibleOnlyDisabledRetainsPadding) {
  const gfx::Size kViewportSize(1920, 1080);
  const gfx::Size kContainerSize(1920, 4000);
  host_impl()->active_tree()->SetDeviceViewportRect(gfx::Rect(kViewportSize));
  auto raster_source = FakeRasterSource::CreateFilled(kContainerSize);
  SetupPendingTree(raster_source);
  host_impl()->pending_tree()->SetDeviceViewportRect(gfx::Rect(kViewportSize));
  ActivateTree();

  FakePictureLayerImpl* layer = active_layer();
  layer->SetBounds(kContainerSize);
  layer->SetDrawsContent(true);
  layer->set_gpu_raster_max_texture_size(kViewportSize);
  layer->ResetRasterScale();
  layer->UpdateTiles();

  PictureLayerTiling* tiling = layer->HighResTiling();
  ASSERT_NE(nullptr, tiling);
  ASSERT_EQ(gfx::Size(1920, 288), tiling->tile_size());
  tiling->ComputeTilePriorityRects(
      /*visible_rect_in_layer_space=*/gfx::Rect(0, 0, 1920, 200),
      /*skewport_rect_in_layer_space=*/gfx::Rect(0, 0, 1920, 200),
      /*soon_border_rect_in_layer_space=*/gfx::Rect(0, 0, 1920, 200),
      /*eventually_rect_in_layer_space=*/gfx::Rect(kContainerSize),
      /*ideal_contents_scale=*/1.0f, Occlusion());
  EXPECT_NE(nullptr, tiling->TileAt(0, 0));
  // Strip (0, 1) starts around y = 286, within 200 + 256 = 456 content px.
  EXPECT_NE(nullptr, tiling->TileAt(0, 1));
  // Strip (0, 3) starts around y = 858, well beyond the 256 content-px margin.
  EXPECT_EQ(nullptr, tiling->TileAt(0, 3));
}

// Verifies that CalculateDirectMergedTileSize handles zero/negative texture
// limits, zero alignment, and max_texture_size smaller than alignment without
// invoking std::clamp undefined behavior.
TEST(CobaltDirectTilingGeometryTest,
     CalculateDirectMergedTileSizeHandlesInvalidBoundsWithoutUb) {
  EXPECT_EQ(gfx::Size(), CalculateDirectMergedTileSize(gfx::Size(100, 100), 4,
                                                       0, gfx::Size()));
  EXPECT_EQ(gfx::Size(), CalculateDirectMergedTileSize(gfx::Size(100, 100), 4,
                                                       -16, gfx::Size()));
  EXPECT_EQ(gfx::Size(), CalculateDirectMergedTileSize(gfx::Size(100, 100), 0,
                                                       2048, gfx::Size()));
  EXPECT_EQ(gfx::Size(2, 2), CalculateDirectMergedTileSize(gfx::Size(100, 100),
                                                           4, 2, gfx::Size()));
}

// Verifies the user experience when the in-process image registry is inactive
// (e.g. multi-process/disabled) or when a transfer-cache entry fails GPU-side
// deserialization: inactive registries never report pending uploads, and once a
// waited SyncToken completes without the entry appearing in an active registry,
// the failed upload ID is recorded and subsequent PrepareTiles() passes stop
// scheduling redundant SyncToken waits.
TEST_F(CobaltDirectPictureQuadCheckerTest,
       PendingUploadSkippedWhenRegistryInactiveAndFailedUploadStopsRetrying) {
  const gfx::Size kSize(640, 360);
  PaintImage thumbnail =
      PaintImageBuilder::WithDefault()
          .set_id(PaintImage::GetNextId())
          .set_paint_image_generator(CreatePaintImageGenerator(kSize))
          .set_animation_type(PaintImage::AnimationType::kStatic)
          .set_completion_state(PaintImage::CompletionState::kDone)
          .TakePaintImage();
  FakeRecordingSource recording(kSize);
  recording.add_draw_image(thumbnail, gfx::Point(0, 0));
  recording.Rerecord();
  auto raster_source = base::MakeRefCounted<FakeRasterSource>(recording);

  SetupPendingTree(raster_source);
  pending_layer()->SetBounds(kSize);
  pending_layer()->SetDrawsContent(true);
  pending_layer()->set_gpu_raster_max_texture_size(gfx::Size(1920, 1080));
  CreateTransformNode(pending_layer());
  CreateEffectNode(pending_layer());
  UpdateDrawProperties(host_impl()->pending_tree());
  ActivateTree();
  active_layer()->set_gpu_raster_max_texture_size(gfx::Size(1920, 1080));
  UpdateDrawProperties(host_impl()->active_tree());

  host_impl()->SetMemoryPolicy(ManagedMemoryPolicy(
      64 * 1024 * 1024, gpu::MemoryAllocation::CUTOFF_ALLOW_EVERYTHING, 64));
  host_impl()->SetTreePriority(SAME_PRIORITY_FOR_BOTH_TREES);
  host_impl()->tile_manager()->SetCheckerImagingForceDisabled(true);

  compositor_context_support_->set_defer_signal_sync_token(true);
  worker_context_support_->set_suppress_registry_registration(true);

  host_impl()->PrepareTiles();
  task_graph_runner()->RunTasksUntilIdleForTest();
  host_impl()->tile_manager()->PrepareToDraw();
  base::RunLoop().RunUntilIdle();

  ASSERT_EQ(1u, compositor_context_support_->deferred_callback_count());

  // Inactive registry reports no pending upload ID.
  DrawImage draw_image(
      thumbnail, /*use_dark_mode=*/false, SkIRect::MakeWH(640, 360),
      PaintFlags::FilterQuality::kNone, SkM44(), PaintImage::kDefaultFrameIndex,
      host_impl()->GetTargetColorParams(gfx::ContentColorUsage::kSRGB));
  EXPECT_TRUE(host_impl()
                  ->GetImageDecodeCache()
                  ->GetPendingTransferCacheUploadId(draw_image)
                  .has_value());
  registry_producer_.reset();
  EXPECT_FALSE(host_impl()
                   ->GetImageDecodeCache()
                   ->GetPendingTransferCacheUploadId(draw_image)
                   .has_value());
  registry_producer_.emplace();

  // Completing the SyncToken while the entry is still missing records the
  // failed ID so the next PrepareTiles() does not queue another SyncToken wait.
  compositor_context_support_->RunDeferredCallbacks();
  const DirectPictureTileCoordinator* coordinator =
      host_impl()->tile_manager()->direct_picture_coordinator_for_testing();
  ASSERT_NE(nullptr, coordinator);
  EXPECT_EQ(1u, coordinator->failed_upload_id_count_for_testing());

  host_impl()->PrepareTiles();
  task_graph_runner()->RunTasksUntilIdleForTest();
  host_impl()->tile_manager()->PrepareToDraw();
  base::RunLoop().RunUntilIdle();
  EXPECT_EQ(0u, compositor_context_support_->deferred_callback_count());
}

// Verifies the user experience when one thumbnail finishes uploading on a page
// with multiple stationary direct-mode shelf layers:
// DidUpdateDirectPictureImages damages only the layer that references the
// updated PaintImage::Id and leaves unrelated shelf layers undamaged.
TEST_F(CobaltDirectPictureQuadModeTest,
       DidUpdateDirectPictureImagesDamagesOnlyLayersReferencingUpdatedImage) {
  const gfx::Size kSize(320, 180);
  const PaintImage::Id image_a_id = PaintImage::GetNextId();
  const PaintImage::Id image_b_id = PaintImage::GetNextId();
  auto make_raster = [&](PaintImage::Id id) {
    PaintImage img =
        PaintImageBuilder::WithDefault()
            .set_id(id)
            .set_paint_image_generator(CreatePaintImageGenerator(kSize))
            .set_animation_type(PaintImage::AnimationType::kStatic)
            .set_completion_state(PaintImage::CompletionState::kDone)
            .TakePaintImage();
    FakeRecordingSource recording(kSize);
    recording.add_draw_image(img, gfx::Point(0, 0));
    recording.Rerecord();
    return base::MakeRefCounted<FakeRasterSource>(recording);
  };

  SetupPendingTree(make_raster(image_a_id));
  LayerTreeImpl* pending = host_impl()->pending_tree();
  pending->SetDeviceViewportRect(gfx::Rect(1920, 1080));
  pending_layer()->SetBounds(kSize);
  pending_layer()->SetDrawsContent(true);
  CreateTransformNode(pending_layer());
  CreateEffectNode(pending_layer());

  auto* pending_b =
      AddLayer<FakePictureLayerImpl>(pending, make_raster(image_b_id));
  pending_b->SetBounds(kSize);
  pending_b->SetDrawsContent(true);
  const int b_id = pending_b->id();
  CopyProperties(pending_layer(), pending_b);
  UpdateDrawProperties(pending);
  ActivateTree();

  LayerTreeImpl* active = host_impl()->active_tree();
  active->SetDeviceViewportRect(gfx::Rect(1920, 1080));
  FakePictureLayerImpl* layer_a = active_layer();
  auto* layer_b = static_cast<FakePictureLayerImpl*>(active->LayerById(b_id));
  UpdateDrawProperties(active);
  layer_a->ResetChangeTracking();
  layer_b->ResetChangeTracking();

  host_impl()->DidUpdateDirectPictureImages(PaintImageIdFlatSet{image_a_id});
  EXPECT_FALSE(layer_a->GetDamageRect().IsEmpty());
  EXPECT_TRUE(layer_b->GetDamageRect().IsEmpty());
}

// Verifies the user experience when the direct-tiling texture holdoff window
// expires while a main-thread navigation commit is still in flight: holdoff
// expiry is deferred so cached shelf textures stay pinned without a mid-commit
// teardown redraw, an abort with another BeginMainFrame queued keeps holdoff
// deferred, a final abort (next_bmf=false) defers flushing past
// BeginMainFrameAborted() and reclaims VRAM once CommitPending clears, tree
// activation flushes a deferred expiry cleanly, and an active visible video
// layer still takes priority and evicts immediately even during a pending
// commit.
TEST_F(CobaltDirectPictureQuadHoldoffTest,
       HoldoffExpiryDeferredWhileCommitPendingAndFlushedOnAbortAndActivate) {
  const gfx::Size kViewportSize(1920, 1080);
  const gfx::Size kShelfSize(1920, 300);
  const gfx::Size kFocusSize(320, 180);

  auto shelf_raster = CreateNonSolidRasterSource(kShelfSize);
  auto focus_raster = CreateNonSolidRasterSource(kFocusSize);

  SetupPendingTree(shelf_raster);
  LayerTreeImpl* pending_tree = host_impl()->pending_tree();
  pending_tree->SetDeviceViewportRect(gfx::Rect(kViewportSize));
  pending_tree->set_source_frame_number(1);
  pending_layer()->SetBounds(kShelfSize);
  pending_layer()->SetDrawsContent(true);
  pending_layer()->set_gpu_raster_max_texture_size(kViewportSize);

  auto* pending_focus =
      AddLayer<FakePictureLayerImpl>(pending_tree, focus_raster);
  pending_focus->SetBounds(kFocusSize);
  pending_focus->SetDrawsContent(true);
  pending_focus->set_gpu_raster_max_texture_size(kViewportSize);
  const int focus_id = pending_focus->id();

  CreateTransformNode(pending_layer());
  CreateEffectNode(pending_layer());
  CopyProperties(pending_layer(), pending_focus);
  CreateTransformNode(pending_focus);
  CreateEffectNode(pending_focus);

  UpdateDrawProperties(pending_tree);
  ActivateTree();

  LayerTreeImpl* active_tree = host_impl()->active_tree();
  active_tree->SetDeviceViewportRect(gfx::Rect(kViewportSize));
  active_layer()->set_gpu_raster_max_texture_size(kViewportSize);
  auto* focus_layer =
      static_cast<FakePictureLayerImpl*>(active_tree->LayerById(focus_id));
  focus_layer->set_gpu_raster_max_texture_size(kViewportSize);
  UpdateDrawProperties(active_tree);

  ManagedMemoryPolicy policy(
      64 * 1024 * 1024, gpu::MemoryAllocation::CUTOFF_ALLOW_EVERYTHING, 64);
  host_impl()->SetMemoryPolicy(policy);
  host_impl()->SetTreePriority(SAME_PRIORITY_FOR_BOTH_TREES);

  const DirectTilingController* controller =
      host_impl()->direct_tiling_controller_for_testing();
  ASSERT_NE(nullptr, controller);

  auto arm_holdoff = [&]() -> size_t {
    TransformTree& transforms =
        active_tree->property_trees()->transform_tree_mutable();
    TransformNode* node = GetTransformNode(focus_layer);
    node->has_potential_animation = true;
    node->is_currently_animating = true;
    transforms.set_needs_update(true);
    active_tree->set_needs_update_draw_properties();
    UpdateDrawProperties(active_tree);
    host_impl()->PrepareTiles();
    task_graph_runner()->RunTasksUntilIdleForTest();
    host_impl()->tile_manager()->PrepareToDraw();

    node = GetTransformNode(focus_layer);
    node->has_potential_animation = false;
    node->is_currently_animating = false;
    transforms.set_needs_update(true);
    active_tree->set_needs_update_draw_properties();
    UpdateDrawProperties(active_tree);
    host_impl()->PrepareTiles();
    EXPECT_TRUE(controller->is_holdoff_active_for_testing());
    const size_t bytes = host_impl()->resource_pool()->memory_usage_bytes();
    EXPECT_GT(bytes, 0u);
    return bytes;
  };

  // 1. Holdoff expires while CommitPending is true: deferred, textures stay
  // held, next_bmf=true abort is ignored, and next_bmf=false flushes only
  // asynchronously after CommitPending clears.
  const size_t burst_vram_bytes = arm_holdoff();
  host_impl()->client()->set_is_commit_pending(true);
  holdoff_task_runner_->FastForwardBy(base::Milliseconds(400));

  EXPECT_TRUE(controller->is_holdoff_expiry_deferred_for_testing());
  EXPECT_TRUE(controller->is_holdoff_active_for_testing());
  EXPECT_TRUE(controller->ShouldHoldDirectPictureTilesInTexture(active_tree));
  host_impl()->PrepareTiles();
  EXPECT_EQ(burst_vram_bytes,
            host_impl()->resource_pool()->memory_usage_bytes());

  host_impl()->BeginMainFrameAborted(
      CommitEarlyOutReason::kFinishedNoUpdates, {},
      viz::CreateBeginFrameArgsForTesting(BEGINFRAME_FROM_HERE, 0, 1,
                                          holdoff_task_runner_->NowTicks()),
      /*next_bmf=*/true, /*scroll_and_viewport_changes_synced=*/true);
  EXPECT_FALSE(controller->is_post_abort_flush_armed_for_testing());
  holdoff_task_runner_->RunUntilIdle();
  EXPECT_TRUE(controller->is_holdoff_expiry_deferred_for_testing());
  EXPECT_EQ(burst_vram_bytes,
            host_impl()->resource_pool()->memory_usage_bytes());

  host_impl()->BeginMainFrameAborted(
      CommitEarlyOutReason::kFinishedNoUpdates, {},
      viz::CreateBeginFrameArgsForTesting(BEGINFRAME_FROM_HERE, 0, 2,
                                          holdoff_task_runner_->NowTicks()),
      /*next_bmf=*/false, /*scroll_and_viewport_changes_synced=*/true);
  // Flush must not run synchronously while CommitPending is still true.
  EXPECT_TRUE(controller->is_post_abort_flush_armed_for_testing());
  EXPECT_TRUE(controller->is_holdoff_expiry_deferred_for_testing());

  host_impl()->client()->set_is_commit_pending(false);
  holdoff_task_runner_->RunUntilIdle();
  EXPECT_FALSE(controller->is_post_abort_flush_armed_for_testing());
  EXPECT_FALSE(controller->is_holdoff_expiry_deferred_for_testing());
  EXPECT_FALSE(controller->is_holdoff_active_for_testing());
  EXPECT_FALSE(controller->ShouldHoldDirectPictureTilesInTexture(active_tree));
  host_impl()->PrepareTiles();
  EXPECT_EQ(0u, host_impl()->resource_pool()->memory_usage_bytes());

  // 2. Pending commit activates after deferred holdoff expiry:
  // OnActivateSyncTree flushes the expiry and reclaims VRAM cleanly.
  arm_holdoff();
  host_impl()->client()->set_is_commit_pending(true);
  holdoff_task_runner_->FastForwardBy(base::Milliseconds(400));
  ASSERT_TRUE(controller->is_holdoff_expiry_deferred_for_testing());

  SetupPendingTree(shelf_raster);
  host_impl()->pending_tree()->SetDeviceViewportRect(gfx::Rect(kViewportSize));
  host_impl()->pending_tree()->set_source_frame_number(2);
  host_impl()->client()->set_is_commit_pending(false);
  ActivateTree();
  active_layer()->set_gpu_raster_max_texture_size(kViewportSize);
  focus_layer->set_gpu_raster_max_texture_size(kViewportSize);

  EXPECT_FALSE(controller->is_holdoff_expiry_deferred_for_testing());
  EXPECT_FALSE(controller->is_holdoff_active_for_testing());
  host_impl()->PrepareTiles();
  EXPECT_EQ(0u, host_impl()->resource_pool()->memory_usage_bytes());

  // 3. Active visible video layer takes priority over commit-pending deferral
  // and evicts holdoff textures immediately when the holdoff timer fires.
  arm_holdoff();
  host_impl()->client()->set_is_commit_pending(true);
  SurfaceLayerImpl* active_video = AddLayer<SurfaceLayerImpl>(active_tree);
  active_video->SetBounds(kViewportSize);
  active_video->SetDrawsContent(true);
  active_video->SetMayContainVideo(true);
  const viz::SurfaceId video_surface_id(
      viz::FrameSinkId(1, 7),
      viz::LocalSurfaceId(1, base::UnguessableToken::Create()));
  active_video->SetRange(viz::SurfaceRange(std::nullopt, video_surface_id),
                         std::nullopt);
  CopyProperties(active_layer(), active_video);
  UpdateDrawProperties(active_tree);

  holdoff_task_runner_->FastForwardBy(base::Milliseconds(400));
  EXPECT_FALSE(controller->is_holdoff_expiry_deferred_for_testing());
  EXPECT_FALSE(controller->is_holdoff_active_for_testing());
  host_impl()->PrepareTiles();
  EXPECT_EQ(0u, host_impl()->resource_pool()->memory_usage_bytes());
  host_impl()->client()->set_is_commit_pending(false);
}

// Verifies the user experience when background thumbnail decodes or direct-mode
// tile state transitions finish while a main-thread commit is already in
// flight: checker invalidations stay deferred without entering a 0 ms timer
// spin loop past the deferral cap, DidUpdateDirectPictureImages() suppresses
// premature compositor-only redraws and carries image damage onto the newly
// activated tree without an extra redraw, and a NotifyTileStateChanged()
// PICTURE_QUAD_MODE transition with empty updated images stays deferred until a
// non-pipelined BeginMainFrameAborted() flushes the redraw asynchronously.
TEST_F(CobaltDirectPictureQuadCheckerTest,
       DirectPictureUpdatesAndCheckerInvalidationsDeferredDuringCommitPending) {
  RecordingHostImplClient recording_client;
  FakeRenderingStatsInstrumentation stats;
  LayerTreeSettings settings = CreateSettings();
  auto runner = base::MakeRefCounted<base::TestMockTimeTaskRunner>();
  runner->AdvanceMockTickClock(base::Seconds(1));
  FakeImplTaskRunnerProvider runner_provider(runner);
  TestTaskGraphRunner local_graph_runner;
  struct LocalHostImpl : public LayerTreeHostImpl {
    LocalHostImpl(const LayerTreeSettings& s,
                  LayerTreeHostImplClient* c,
                  TaskRunnerProvider* trp,
                  RenderingStatsInstrumentation* rsi,
                  TaskGraphRunner* tgr,
                  scoped_refptr<base::SequencedTaskRunner> img_runner)
        : LayerTreeHostImpl(
              s,
              c,
              trp,
              rsi,
              tgr,
              AnimationHost::CreateForTesting(ThreadInstance::kImpl),
              nullptr,
              0,
              std::move(img_runner),
              nullptr) {}
    ~LocalHostImpl() override {
      if (layer_tree_frame_sink()) {
        ReleaseLayerTreeFrameSink();
      }
    }
  };
  auto sink = FakeLayerTreeFrameSink::Create3dForGpuRasterization();
  LocalHostImpl local_host(settings, &recording_client, &runner_provider,
                           &stats, &local_graph_runner, runner);
  local_host.SetDirectTileCacheHoldoffTickClockForTesting(
      runner->GetMockTickClock());
  local_host.SetVisible(true);
  ASSERT_TRUE(local_host.InitializeFrameSink(sink.get()));
  local_host.WillBeginImplFrame(viz::CreateBeginFrameArgsForTesting(
      BEGINFRAME_FROM_HERE, 0, 1, runner->NowTicks()));
  local_host.active_tree()->SetDeviceViewportRect(gfx::Rect(1920, 1080));
  local_host.SetMemoryPolicy(ManagedMemoryPolicy(
      64 * 1024 * 1024, gpu::MemoryAllocation::CUTOFF_ALLOW_EVERYTHING, 64));
  local_host.SetTreePriority(SAME_PRIORITY_FOR_BOTH_TREES);

  const gfx::Size kSize(640, 360);
  const PaintImage::Id image_id = PaintImage::GetNextId();
  PaintImage thumbnail =
      PaintImageBuilder::WithDefault()
          .set_id(image_id)
          .set_paint_image_generator(CreatePaintImageGenerator(kSize))
          .set_animation_type(PaintImage::AnimationType::kStatic)
          .set_completion_state(PaintImage::CompletionState::kDone)
          .TakePaintImage();
  FakeRecordingSource recording(kSize);
  recording.add_draw_image(thumbnail, gfx::Point(0, 0));
  recording.Rerecord();
  auto raster_source = base::MakeRefCounted<FakeRasterSource>(recording);

  local_host.CreatePendingTree();
  LayerTreeImpl* pending = local_host.pending_tree();
  pending->SetDeviceViewportRect(gfx::Rect(1920, 1080));
  pending->set_source_frame_number(1);
  auto* root = AddLayer<FakePictureLayerImpl>(pending, raster_source);
  root->SetBounds(kSize);
  root->SetDrawsContent(true);
  root->set_gpu_raster_max_texture_size(gfx::Size(1920, 1080));
  const int root_id = root->id();
  SetupRootProperties(root);
  CreateTransformNode(root);
  CreateEffectNode(root);
  UpdateDrawProperties(pending);
  local_host.ActivateSyncTree();

  auto* active = static_cast<FakePictureLayerImpl*>(
      local_host.active_tree()->LayerById(root_id));
  ASSERT_NE(nullptr, active);
  active->set_gpu_raster_max_texture_size(gfx::Size(1920, 1080));
  UpdateDrawProperties(local_host.active_tree());
  const DirectTilingController* controller =
      local_host.direct_tiling_controller_for_testing();
  ASSERT_NE(nullptr, controller);

  // 1. Async checker decode completes while CommitPending is true: no impl-side
  // invalidation, no PrepareTiles request, and no 0-ms timer busy-loop even
  // well past GetCheckerInvalidationMaxDeferral().
  recording_client.set_is_commit_pending(true);
  local_host.PrepareTiles();
  local_graph_runner.RunTasksUntilIdleForTest();
  local_host.tile_manager()->PrepareToDraw();
  runner->RunUntilIdle();
  ASSERT_TRUE(local_host.tile_manager()->HasPendingCheckerInvalidations());

  recording_client.reset_counts();
  recording_client.reset_did_request_impl_side_invalidation();
  runner->FastForwardBy(base::Milliseconds(2500));
  local_host.PrepareTiles();
  runner->RunUntilIdle();

  EXPECT_FALSE(controller->is_checker_invalidation_timer_armed_for_testing());
  EXPECT_FALSE(recording_client.did_request_impl_side_invalidation());
  EXPECT_EQ(0u, recording_client.prepare_tiles_requests());
  EXPECT_TRUE(local_host.tile_manager()->HasPendingCheckerInvalidations());
  if (runner->HasPendingTask()) {
    EXPECT_GT(runner->NextPendingTaskDelay(), base::TimeDelta());
  }

  // 2. DidUpdateDirectPictureImages() during CommitPending suppresses redraws
  // and applies image damage onto the newly activated tree on ActivateSyncTree
  // with allow_redraw=false.
  active->ResetChangeTracking();
  recording_client.reset_counts();
  local_host.DidUpdateDirectPictureImages(PaintImageIdFlatSet{image_id});
  EXPECT_EQ(0u, recording_client.redraw_requests());
  EXPECT_TRUE(controller->has_deferred_direct_picture_redraw_for_testing());
  EXPECT_TRUE(active->GetDamageRect().IsEmpty());

  local_host.CreatePendingTree();
  pending = local_host.pending_tree();
  pending->SetDeviceViewportRect(gfx::Rect(1920, 1080));
  pending->set_source_frame_number(2);
  auto* pending_root =
      static_cast<FakePictureLayerImpl*>(pending->LayerById(root_id));
  ASSERT_NE(nullptr, pending_root);
  pending_root->ResetChangeTracking();
  UpdateDrawProperties(pending);

  recording_client.set_is_commit_pending(false);
  recording_client.reset_counts();
  local_host.ActivateSyncTree();
  active = static_cast<FakePictureLayerImpl*>(
      local_host.active_tree()->LayerById(root_id));
  ASSERT_NE(nullptr, active);
  EXPECT_FALSE(controller->has_deferred_direct_picture_redraw_for_testing());
  EXPECT_EQ(0u, recording_client.redraw_requests());
  EXPECT_FALSE(active->GetDamageRect().IsEmpty());
  EXPECT_GT(recording_client.prepare_tiles_requests(), 0u);

  // Drain settled checker invalidation cleanly before testing abort flush.
  active->set_gpu_raster_max_texture_size(gfx::Size(1920, 1080));
  UpdateDrawProperties(local_host.active_tree());
  local_host.PrepareTiles();
  local_graph_runner.RunTasksUntilIdleForTest();
  local_host.tile_manager()->PrepareToDraw();
  runner->RunUntilIdle();
  EXPECT_FALSE(local_host.tile_manager()->HasPendingCheckerInvalidations());

  // 3. NotifyTileStateChanged() for a required PICTURE_QUAD_MODE tile plus an
  // empty updated_images set defers SetNeedsRedraw() while CommitPending is
  // true and flushes the redraw asynchronously on BeginMainFrameAborted
  // (next_bmf=false).
  active->HighResTiling()->UpdateAllRequiredStateForTesting();
  Tile* tile = active->HighResTiling()->TileAt(0, 0);
  ASSERT_NE(nullptr, tile);
  ASSERT_EQ(TileDrawInfo::PICTURE_QUAD_MODE, tile->draw_info().mode());
  ASSERT_TRUE(tile->required_for_draw());

  active->ResetChangeTracking();
  recording_client.reset_counts();
  recording_client.set_is_commit_pending(true);
  local_host.NotifyTileStateChanged(tile, /*update_damage=*/true);
  local_host.DidUpdateDirectPictureImages(PaintImageIdFlatSet{});
  EXPECT_EQ(0u, recording_client.redraw_requests());
  EXPECT_TRUE(controller->has_deferred_direct_picture_redraw_for_testing());
  EXPECT_FALSE(active->GetDamageRect().IsEmpty());

  local_host.BeginMainFrameAborted(
      CommitEarlyOutReason::kFinishedNoUpdates, {},
      viz::CreateBeginFrameArgsForTesting(BEGINFRAME_FROM_HERE, 0, 2,
                                          runner->NowTicks()),
      /*next_bmf=*/false, /*scroll_and_viewport_changes_synced=*/true);
  EXPECT_EQ(0u, recording_client.redraw_requests());
  EXPECT_TRUE(controller->is_post_abort_flush_armed_for_testing());

  recording_client.set_is_commit_pending(false);
  runner->RunUntilIdle();
  EXPECT_GT(recording_client.redraw_requests(), 0u);
  EXPECT_FALSE(controller->has_deferred_direct_picture_redraw_for_testing());
  EXPECT_FALSE(controller->is_post_abort_flush_armed_for_testing());

  base::RunLoop().RunUntilIdle();
  local_host.ReleaseLayerTreeFrameSink();
}

class CobaltDirectPictureQuadLongHoldoffCheckerTest
    : public CobaltDirectPictureQuadDeferredTimerTest {
 protected:
  LayerTreeSettings CreateSettings() override {
    LayerTreeSettings settings =
        CobaltDirectPictureQuadDeferredTimerTest::CreateSettings();
    settings.direct_picture_quad_cache_holdoff = base::Milliseconds(1000);
    return settings;
  }
};

// Verifies the user experience when direct_picture_quad_cache_holdoff is
// configured to 1000 ms (giving a 1500 ms checker-invalidation deferral cap):
// a thumbnail that finishes decoding right after a shelf animation stops stays
// deferred past the 500 ms mark without tripping an impl-side invalidation
// while holdoff is active, then drains cleanly through the direct-picture path
// when holdoff expires at 1000 ms and reclaims VRAM to 0 B.
TEST_F(CobaltDirectPictureQuadLongHoldoffCheckerTest,
       CheckerInvalidationDeferralCapScalesWithHoldoffSetting) {
  const gfx::Size kSize(640, 360);
  PaintImage thumbnail =
      PaintImageBuilder::WithDefault()
          .set_id(PaintImage::GetNextId())
          .set_paint_image_generator(CreatePaintImageGenerator(kSize))
          .set_animation_type(PaintImage::AnimationType::kStatic)
          .set_completion_state(PaintImage::CompletionState::kDone)
          .TakePaintImage();
  FakeRecordingSource recording(kSize);
  recording.add_draw_image(thumbnail, gfx::Point(0, 0));
  recording.Rerecord();
  auto raster_source = base::MakeRefCounted<FakeRasterSource>(recording);

  SetupPendingTree(raster_source);
  pending_layer()->SetBounds(kSize);
  pending_layer()->SetDrawsContent(true);
  pending_layer()->set_gpu_raster_max_texture_size(gfx::Size(1920, 1080));
  TransformNode& node = CreateTransformNode(pending_layer());
  node.has_potential_animation = true;
  CreateEffectNode(pending_layer());
  UpdateDrawProperties(host_impl()->pending_tree());
  ActivateTree();
  active_layer()->set_gpu_raster_max_texture_size(gfx::Size(1920, 1080));
  UpdateDrawProperties(host_impl()->active_tree());

  host_impl()->SetMemoryPolicy(ManagedMemoryPolicy(
      64 * 1024 * 1024, gpu::MemoryAllocation::CUTOFF_ALLOW_EVERYTHING, 64));
  host_impl()->SetTreePriority(SAME_PRIORITY_FOR_BOTH_TREES);

  host_impl()->PrepareTiles();
  task_graph_runner()->RunTasksUntilIdleForTest();
  host_impl()->tile_manager()->PrepareToDraw();
  mock_task_runner_->FastForwardBy(
      AsyncCheckerImagePolicy::kMaxAsyncDecodePauseDuration);
  // Refresh holdoff while animation is still active so a full 1000 ms holdoff
  // window begins once the decoded thumbnail enters pending invalidation.
  host_impl()->PrepareTiles();

  const DirectTilingController* controller =
      host_impl()->direct_tiling_controller_for_testing();
  ASSERT_NE(nullptr, controller);
  ASSERT_TRUE(controller->is_holdoff_active_for_testing());
  ASSERT_GT(host_impl()->resource_pool()->memory_usage_bytes(), 0u);
  ASSERT_TRUE(host_impl()->tile_manager()->HasPendingCheckerInvalidations());
  ASSERT_TRUE(controller->is_checker_invalidation_timer_armed_for_testing());

  // Stop the animation so the 1000 ms holdoff window owns texture retention.
  GetTransformNode(active_layer())->has_potential_animation = false;
  SetLocalTransformChanged(active_layer());
  UpdateDrawProperties(host_impl()->active_tree());
  host_impl()->PrepareTiles();

  // At 500 ms (and 800 ms), holdoff is still active and the 1500 ms deferral
  // cap must not trip impl-side invalidation.
  host_impl()->client()->reset_did_request_impl_side_invalidation();
  mock_task_runner_->FastForwardBy(base::Milliseconds(500));
  EXPECT_FALSE(host_impl()->client()->did_request_impl_side_invalidation());
  EXPECT_TRUE(controller->is_holdoff_active_for_testing());
  EXPECT_TRUE(host_impl()->tile_manager()->HasPendingCheckerInvalidations());
  EXPECT_TRUE(controller->is_checker_invalidation_timer_armed_for_testing());

  mock_task_runner_->FastForwardBy(base::Milliseconds(300));
  EXPECT_FALSE(host_impl()->client()->did_request_impl_side_invalidation());
  EXPECT_TRUE(controller->is_holdoff_active_for_testing());
  EXPECT_TRUE(host_impl()->tile_manager()->HasPendingCheckerInvalidations());

  // At 1000 ms, holdoff expires and drains the pending checker invalidation via
  // direct-picture PrepareTiles() without impl-side invalidation.
  mock_task_runner_->FastForwardBy(base::Milliseconds(200));
  EXPECT_FALSE(controller->is_holdoff_active_for_testing());
  EXPECT_FALSE(host_impl()->client()->did_request_impl_side_invalidation());
  EXPECT_TRUE(host_impl()->prepare_tiles_needed());

  host_impl()->PrepareTiles();
  task_graph_runner()->RunTasksUntilIdleForTest();
  host_impl()->tile_manager()->PrepareToDraw();
  mock_task_runner_->RunUntilIdle();
  EXPECT_FALSE(host_impl()->tile_manager()->HasPendingCheckerInvalidations());
  EXPECT_FALSE(host_impl()->client()->did_request_impl_side_invalidation());
  EXPECT_EQ(0u, host_impl()->resource_pool()->memory_usage_bytes());
}

// Verifies the user experience when scrolling through YouTube TV shelves with
// cold thumbnails while a finite scroll animation runs: active finite
// animations pause new async image decode dispatch and arm a 750 ms safety
// timer so background decodes do not contend with animation frames, repeated
// animation frames never extend the 750 ms cap, the safety timer automatically
// resumes decodes at 750 ms if animation continues, and settling the animation
// early immediately unpauses and cancels the timer.
TEST_F(CobaltDirectPictureQuadDeferredTimerTest,
       ActiveFiniteAnimationPausesAsyncDecodesAndSafetyTimerResumesAt750Ms) {
  const gfx::Size kViewportSize(1920, 1080);
  const gfx::Size kSize(640, 360);
  auto make_thumb_raster = [&]() {
    PaintImage thumb =
        PaintImageBuilder::WithDefault()
            .set_id(PaintImage::GetNextId())
            .set_paint_image_generator(CreatePaintImageGenerator(kSize))
            .set_animation_type(PaintImage::AnimationType::kStatic)
            .set_completion_state(PaintImage::CompletionState::kDone)
            .TakePaintImage();
    FakeRecordingSource recording(kSize);
    recording.add_draw_image(thumb, gfx::Point(0, 0));
    recording.Rerecord();
    return base::MakeRefCounted<FakeRasterSource>(recording);
  };

  SetupPendingTree(make_thumb_raster());
  pending_layer()->SetBounds(kSize);
  pending_layer()->SetDrawsContent(true);
  pending_layer()->set_gpu_raster_max_texture_size(kViewportSize);
  TransformNode& node = CreateTransformNode(pending_layer());
  node.has_potential_animation = true;
  CreateEffectNode(pending_layer());
  UpdateDrawProperties(host_impl()->pending_tree());
  ActivateTree();
  active_layer()->set_gpu_raster_max_texture_size(kViewportSize);
  UpdateDrawProperties(host_impl()->active_tree());

  host_impl()->SetMemoryPolicy(ManagedMemoryPolicy(
      64 * 1024 * 1024, gpu::MemoryAllocation::CUTOFF_ALLOW_EVERYTHING, 64));
  host_impl()->SetTreePriority(SAME_PRIORITY_FOR_BOTH_TREES);

  const DirectTilingController* controller =
      host_impl()->direct_tiling_controller_for_testing();
  ASSERT_NE(nullptr, controller);

  // Part 1: PrepareTiles during active finite animation pauses async decodes
  // and arms the 750 ms safety timer without dispatching the decode.
  host_impl()->PrepareTiles();
  task_graph_runner()->RunTasksUntilIdleForTest();
  host_impl()->tile_manager()->PrepareToDraw();
  mock_task_runner_->RunUntilIdle();

  EXPECT_TRUE(host_impl()->tile_manager()->IsAsyncCheckerDecodesPaused());
  EXPECT_TRUE(controller->is_async_decode_pause_timer_armed_for_testing());
  EXPECT_FALSE(host_impl()->tile_manager()->HasPendingCheckerInvalidations());

  // Advancing 400 ms with another PrepareTiles does not extend the 750 ms cap.
  mock_task_runner_->FastForwardBy(base::Milliseconds(400));
  host_impl()->active_tree()->set_needs_update_tiles();
  host_impl()->PrepareTiles();
  mock_task_runner_->RunUntilIdle();
  EXPECT_TRUE(host_impl()->tile_manager()->IsAsyncCheckerDecodesPaused());
  EXPECT_EQ(base::Milliseconds(350),
            host_impl()->tile_manager()->RemainingAsyncCheckerDecodePause());
  EXPECT_FALSE(host_impl()->tile_manager()->HasPendingCheckerInvalidations());

  // At 750 ms, the safety timer fires and dispatches the queued decode even
  // though the animation is still active.
  mock_task_runner_->FastForwardBy(base::Milliseconds(350));
  EXPECT_FALSE(controller->is_async_decode_pause_timer_armed_for_testing());
  EXPECT_FALSE(host_impl()->tile_manager()->IsAsyncCheckerDecodesPaused());
  EXPECT_TRUE(host_impl()->tile_manager()->HasPendingCheckerInvalidations());

  // Drain and settle the first thumbnail before testing early unpause.
  GetTransformNode(active_layer())->has_potential_animation = false;
  SetLocalTransformChanged(active_layer());
  UpdateDrawProperties(host_impl()->active_tree());
  host_impl()->PrepareTiles();
  task_graph_runner()->RunTasksUntilIdleForTest();
  host_impl()->tile_manager()->PrepareToDraw();
  mock_task_runner_->RunUntilIdle();
  ASSERT_FALSE(host_impl()->tile_manager()->HasPendingCheckerInvalidations());

  // Part 2: Starting a new animation pauses a second thumbnail, and stopping
  // the animation early immediately unpauses and cancels the safety timer.
  SetupPendingTree(make_thumb_raster());
  pending_layer()->SetBounds(kSize);
  pending_layer()->SetDrawsContent(true);
  pending_layer()->set_gpu_raster_max_texture_size(kViewportSize);
  GetTransformNode(pending_layer())->has_potential_animation = true;
  SetLocalTransformChanged(pending_layer());
  UpdateDrawProperties(host_impl()->pending_tree());
  ActivateTree();
  active_layer()->set_gpu_raster_max_texture_size(kViewportSize);
  UpdateDrawProperties(host_impl()->active_tree());

  host_impl()->PrepareTiles();
  task_graph_runner()->RunTasksUntilIdleForTest();
  host_impl()->tile_manager()->PrepareToDraw();
  mock_task_runner_->RunUntilIdle();
  ASSERT_TRUE(host_impl()->tile_manager()->IsAsyncCheckerDecodesPaused());
  ASSERT_TRUE(controller->is_async_decode_pause_timer_armed_for_testing());
  ASSERT_FALSE(host_impl()->tile_manager()->HasPendingCheckerInvalidations());

  GetTransformNode(active_layer())->has_potential_animation = false;
  SetLocalTransformChanged(active_layer());
  UpdateDrawProperties(host_impl()->active_tree());
  host_impl()->UpdateAnimationState(/*start_ready_animations=*/true);
  mock_task_runner_->RunUntilIdle();

  EXPECT_FALSE(host_impl()->tile_manager()->IsAsyncCheckerDecodesPaused());
  EXPECT_FALSE(controller->is_async_decode_pause_timer_armed_for_testing());
  EXPECT_TRUE(host_impl()->tile_manager()->HasPendingCheckerInvalidations());
}

// Verifies the user experience when three decoded thumbnails finish together on
// a stationary YouTube TV browse screen with no active animation:
// DirectTilingController batches all pending direct-picture settles in a single
// frame instead of dripping one per VSync, avoiding extra sequential compositor
// frames while the page is idle.
TEST_F(CobaltDirectPictureQuadCheckerTest,
       SettledDirectPictureImagesBatchInOneFrameWhenStatic) {
  RecordingHostImplClient recording_client;
  FakeRenderingStatsInstrumentation stats;
  LayerTreeSettings settings = CreateSettings();
  auto runner = base::MakeRefCounted<base::TestMockTimeTaskRunner>();
  runner->AdvanceMockTickClock(base::Seconds(1));
  FakeImplTaskRunnerProvider runner_provider(runner);
  TestTaskGraphRunner local_graph_runner;
  struct LocalHostImpl : public LayerTreeHostImpl {
    LocalHostImpl(const LayerTreeSettings& s,
                  LayerTreeHostImplClient* c,
                  TaskRunnerProvider* trp,
                  RenderingStatsInstrumentation* rsi,
                  TaskGraphRunner* tgr,
                  scoped_refptr<base::SequencedTaskRunner> img_runner)
        : LayerTreeHostImpl(
              s,
              c,
              trp,
              rsi,
              tgr,
              AnimationHost::CreateForTesting(ThreadInstance::kImpl),
              nullptr,
              0,
              std::move(img_runner),
              nullptr) {}
    ~LocalHostImpl() override {
      if (layer_tree_frame_sink()) {
        ReleaseLayerTreeFrameSink();
      }
    }
  };
  auto sink = FakeLayerTreeFrameSink::Create3dForGpuRasterization();
  LocalHostImpl local_host(settings, &recording_client, &runner_provider,
                           &stats, &local_graph_runner, runner);
  local_host.SetDirectTileCacheHoldoffTickClockForTesting(
      runner->GetMockTickClock());
  local_host.SetVisible(true);
  ASSERT_TRUE(local_host.InitializeFrameSink(sink.get()));
  const viz::BeginFrameArgs frame_1_args = viz::CreateBeginFrameArgsForTesting(
      BEGINFRAME_FROM_HERE, 0, 1, runner->NowTicks());
  local_host.WillBeginImplFrame(frame_1_args);
  local_host.active_tree()->SetDeviceViewportRect(gfx::Rect(1920, 1080));
  local_host.SetMemoryPolicy(ManagedMemoryPolicy(
      64 * 1024 * 1024, gpu::MemoryAllocation::CUTOFF_ALLOW_EVERYTHING, 64));
  local_host.SetTreePriority(SAME_PRIORITY_FOR_BOTH_TREES);

  const gfx::Size kSize(640, 360);
  auto make_thumb_raster = [&](PaintImage::Id id) {
    PaintImage thumb =
        PaintImageBuilder::WithDefault()
            .set_id(id)
            .set_paint_image_generator(CreatePaintImageGenerator(kSize))
            .set_animation_type(PaintImage::AnimationType::kStatic)
            .set_completion_state(PaintImage::CompletionState::kDone)
            .TakePaintImage();
    FakeRecordingSource recording(kSize);
    recording.add_draw_image(thumb, gfx::Point(0, 0));
    recording.Rerecord();
    return base::MakeRefCounted<FakeRasterSource>(recording);
  };

  local_host.CreatePendingTree();
  LayerTreeImpl* pending = local_host.pending_tree();
  pending->SetDeviceViewportRect(gfx::Rect(1920, 1080));
  pending->set_source_frame_number(1);
  auto* pending_1 = AddLayer<FakePictureLayerImpl>(
      pending, make_thumb_raster(PaintImage::GetNextId()));
  pending_1->SetBounds(kSize);
  pending_1->SetDrawsContent(true);
  pending_1->set_gpu_raster_max_texture_size(gfx::Size(1920, 1080));
  SetupRootProperties(pending_1);
  CreateTransformNode(pending_1);
  CreateEffectNode(pending_1);

  auto* pending_2 = AddLayer<FakePictureLayerImpl>(
      pending, make_thumb_raster(PaintImage::GetNextId()));
  pending_2->SetBounds(kSize);
  pending_2->SetDrawsContent(true);
  pending_2->set_gpu_raster_max_texture_size(gfx::Size(1920, 1080));
  CopyProperties(pending_1, pending_2);

  auto* pending_3 = AddLayer<FakePictureLayerImpl>(
      pending, make_thumb_raster(PaintImage::GetNextId()));
  pending_3->SetBounds(kSize);
  pending_3->SetDrawsContent(true);
  pending_3->set_gpu_raster_max_texture_size(gfx::Size(1920, 1080));
  CopyProperties(pending_1, pending_3);

  const int layer_1_id = pending_1->id();
  const int layer_2_id = pending_2->id();
  const int layer_3_id = pending_3->id();
  UpdateDrawProperties(pending);
  local_host.ActivateSyncTree();

  auto* layer_1 = static_cast<FakePictureLayerImpl*>(
      local_host.active_tree()->LayerById(layer_1_id));
  auto* layer_2 = static_cast<FakePictureLayerImpl*>(
      local_host.active_tree()->LayerById(layer_2_id));
  auto* layer_3 = static_cast<FakePictureLayerImpl*>(
      local_host.active_tree()->LayerById(layer_3_id));
  layer_1->set_gpu_raster_max_texture_size(gfx::Size(1920, 1080));
  layer_2->set_gpu_raster_max_texture_size(gfx::Size(1920, 1080));
  layer_3->set_gpu_raster_max_texture_size(gfx::Size(1920, 1080));
  UpdateDrawProperties(local_host.active_tree());

  // Advance past the 700 ms post-commit quiet window so the page is stationary.
  runner->FastForwardBy(base::Milliseconds(700));

  recording_client.set_is_commit_pending(true);
  local_host.PrepareTiles();
  local_graph_runner.RunTasksUntilIdleForTest();
  local_host.tile_manager()->PrepareToDraw();
  runner->RunUntilIdle();
  ASSERT_EQ(3u, local_host.tile_manager()
                    ->checker_image_tracker()
                    .images_pending_invalidation()
                    .size());
  recording_client.set_is_commit_pending(false);

  layer_1->ResetChangeTracking();
  layer_2->ResetChangeTracking();
  layer_3->ResetChangeTracking();
  recording_client.reset_counts();
  local_host.PrepareTiles();
  local_graph_runner.RunTasksUntilIdleForTest();
  local_host.tile_manager()->PrepareToDraw();
  runner->RunUntilIdle();

  EXPECT_FALSE(local_host.tile_manager()->HasPendingCheckerInvalidations());
  EXPECT_FALSE(local_host.direct_tiling_controller_for_testing()
                   ->has_pending_checker_drain_next_frame_for_testing());
  EXPECT_EQ(0u, recording_client.begin_impl_frame_requests());
  EXPECT_FALSE(layer_1->GetDamageRect().IsEmpty());
  EXPECT_FALSE(layer_2->GetDamageRect().IsEmpty());
  EXPECT_FALSE(layer_3->GetDamageRect().IsEmpty());
  EXPECT_FALSE(local_host.tile_manager()
                   ->checker_image_tracker()
                   .has_locked_decodes_for_testing());

  local_host.DidFinishImplFrame(frame_1_args);
  base::RunLoop().RunUntilIdle();
  local_host.ReleaseLayerTreeFrameSink();
}

// Verifies the user experience when three decoded thumbnails finish together
// while an unrelated finite animation is active on a YouTube TV browse screen:
// DirectTilingController drains at most one settled image per BeginImplFrame,
// requests one follow-up BeginImplFrame while more images remain, ignores
// mid-frame PrepareTiles and decode-complete notifications until the next
// BeginImplFrame arrives, and stops requesting BeginImplFrames once the final
// image settles.
TEST_F(CobaltDirectPictureQuadCheckerTest,
       SettledDirectPictureImagesDrainOnePerBeginImplFrame) {
  RecordingHostImplClient recording_client;
  FakeRenderingStatsInstrumentation stats;
  LayerTreeSettings settings = CreateSettings();
  auto runner = base::MakeRefCounted<base::TestMockTimeTaskRunner>();
  runner->AdvanceMockTickClock(base::Seconds(1));
  FakeImplTaskRunnerProvider runner_provider(runner);
  TestTaskGraphRunner local_graph_runner;
  struct LocalHostImpl : public LayerTreeHostImpl {
    LocalHostImpl(const LayerTreeSettings& s,
                  LayerTreeHostImplClient* c,
                  TaskRunnerProvider* trp,
                  RenderingStatsInstrumentation* rsi,
                  TaskGraphRunner* tgr,
                  scoped_refptr<base::SequencedTaskRunner> img_runner)
        : LayerTreeHostImpl(
              s,
              c,
              trp,
              rsi,
              tgr,
              AnimationHost::CreateForTesting(ThreadInstance::kImpl),
              nullptr,
              0,
              std::move(img_runner),
              nullptr) {}
    ~LocalHostImpl() override {
      if (layer_tree_frame_sink()) {
        ReleaseLayerTreeFrameSink();
      }
    }
  };
  auto sink = FakeLayerTreeFrameSink::Create3dForGpuRasterization();
  LocalHostImpl local_host(settings, &recording_client, &runner_provider,
                           &stats, &local_graph_runner, runner);
  local_host.SetDirectTileCacheHoldoffTickClockForTesting(
      runner->GetMockTickClock());
  local_host.SetVisible(true);
  ASSERT_TRUE(local_host.InitializeFrameSink(sink.get()));
  const viz::BeginFrameArgs frame_1_args = viz::CreateBeginFrameArgsForTesting(
      BEGINFRAME_FROM_HERE, 0, 1, runner->NowTicks());
  local_host.WillBeginImplFrame(frame_1_args);
  local_host.active_tree()->SetDeviceViewportRect(gfx::Rect(1920, 1080));
  local_host.SetMemoryPolicy(ManagedMemoryPolicy(
      64 * 1024 * 1024, gpu::MemoryAllocation::CUTOFF_ALLOW_EVERYTHING, 64));
  local_host.SetTreePriority(SAME_PRIORITY_FOR_BOTH_TREES);

  const gfx::Size kSize(640, 360);
  auto make_thumb_raster = [&](PaintImage::Id id) {
    PaintImage thumb =
        PaintImageBuilder::WithDefault()
            .set_id(id)
            .set_paint_image_generator(CreatePaintImageGenerator(kSize))
            .set_animation_type(PaintImage::AnimationType::kStatic)
            .set_completion_state(PaintImage::CompletionState::kDone)
            .TakePaintImage();
    FakeRecordingSource recording(kSize);
    recording.add_draw_image(thumb, gfx::Point(0, 0));
    recording.Rerecord();
    return base::MakeRefCounted<FakeRasterSource>(recording);
  };

  const PaintImage::Id id_1 = PaintImage::GetNextId();
  const PaintImage::Id id_2 = PaintImage::GetNextId();
  const PaintImage::Id id_3 = PaintImage::GetNextId();

  local_host.CreatePendingTree();
  LayerTreeImpl* pending = local_host.pending_tree();
  pending->SetDeviceViewportRect(gfx::Rect(1920, 1080));
  pending->set_source_frame_number(1);
  auto* pending_1 =
      AddLayer<FakePictureLayerImpl>(pending, make_thumb_raster(id_1));
  pending_1->SetBounds(kSize);
  pending_1->SetDrawsContent(true);
  pending_1->set_gpu_raster_max_texture_size(gfx::Size(1920, 1080));
  const int layer_1_id = pending_1->id();
  SetupRootProperties(pending_1);
  CreateTransformNode(pending_1);
  CreateEffectNode(pending_1);

  auto* pending_2 =
      AddLayer<FakePictureLayerImpl>(pending, make_thumb_raster(id_2));
  pending_2->SetBounds(kSize);
  pending_2->SetDrawsContent(true);
  pending_2->set_gpu_raster_max_texture_size(gfx::Size(1920, 1080));
  const int layer_2_id = pending_2->id();
  CopyProperties(pending_1, pending_2);

  auto* pending_3 =
      AddLayer<FakePictureLayerImpl>(pending, make_thumb_raster(id_3));
  pending_3->SetBounds(kSize);
  pending_3->SetDrawsContent(true);
  pending_3->set_gpu_raster_max_texture_size(gfx::Size(1920, 1080));
  const int layer_3_id = pending_3->id();
  CopyProperties(pending_1, pending_3);

  // Add an unrelated animating layer so HasAnyActiveTreeAnimationForDirectMode
  // is true while the three static thumbnail layers remain eligible for direct
  // settlement.
  auto* pending_anim = AddLayer<FakePictureLayerImpl>(
      pending, CreateNonSolidRasterSource(gfx::Size(100, 100)));
  pending_anim->SetBounds(gfx::Size(100, 100));
  pending_anim->SetDrawsContent(true);
  pending_anim->set_gpu_raster_max_texture_size(gfx::Size(1920, 1080));
  CopyProperties(pending_1, pending_anim);
  TransformNode& anim_node = CreateTransformNode(pending_anim);
  anim_node.has_potential_animation = true;

  UpdateDrawProperties(pending);
  local_host.ActivateSyncTree();

  auto* layer_1 = static_cast<FakePictureLayerImpl*>(
      local_host.active_tree()->LayerById(layer_1_id));
  auto* layer_2 = static_cast<FakePictureLayerImpl*>(
      local_host.active_tree()->LayerById(layer_2_id));
  auto* layer_3 = static_cast<FakePictureLayerImpl*>(
      local_host.active_tree()->LayerById(layer_3_id));
  ASSERT_NE(nullptr, layer_1);
  ASSERT_NE(nullptr, layer_2);
  ASSERT_NE(nullptr, layer_3);
  layer_1->set_gpu_raster_max_texture_size(gfx::Size(1920, 1080));
  layer_2->set_gpu_raster_max_texture_size(gfx::Size(1920, 1080));
  layer_3->set_gpu_raster_max_texture_size(gfx::Size(1920, 1080));
  UpdateDrawProperties(local_host.active_tree());

  const DirectTilingController* controller =
      local_host.direct_tiling_controller_for_testing();
  ASSERT_NE(nullptr, controller);

  // Decode all three thumbnails while CommitPending defers draining so all
  // three land in images_pending_invalidation() simultaneously.
  // Fast-forward past the 750 ms async decode pause safety cap so the three
  // thumbnails decode while the unrelated animation stays active.
  recording_client.set_is_commit_pending(true);
  local_host.PrepareTiles();
  local_graph_runner.RunTasksUntilIdleForTest();
  local_host.tile_manager()->PrepareToDraw();
  runner->FastForwardBy(base::Milliseconds(750));
  ASSERT_EQ(3u, local_host.tile_manager()
                    ->checker_image_tracker()
                    .images_pending_invalidation()
                    .size());
  recording_client.set_is_commit_pending(false);

  // Frame 1: PrepareTiles drains only image 1, schedules one BeginImplFrame,
  // and damages only layer_1.
  layer_1->ResetChangeTracking();
  layer_2->ResetChangeTracking();
  layer_3->ResetChangeTracking();
  recording_client.reset_counts();
  local_host.PrepareTiles();
  local_graph_runner.RunTasksUntilIdleForTest();
  local_host.tile_manager()->PrepareToDraw();
  runner->RunUntilIdle();

  EXPECT_EQ(2u, local_host.tile_manager()
                    ->checker_image_tracker()
                    .images_pending_invalidation()
                    .size());
  EXPECT_TRUE(controller->has_pending_checker_drain_next_frame_for_testing());
  EXPECT_EQ(1u, recording_client.begin_impl_frame_requests());
  EXPECT_FALSE(layer_1->GetDamageRect().IsEmpty());
  EXPECT_TRUE(layer_2->GetDamageRect().IsEmpty());
  EXPECT_TRUE(layer_3->GetDamageRect().IsEmpty());

  // Mid-frame PrepareTiles and decode-complete notifications cannot bypass the
  // 1-image/VSync cap before the next WillBeginImplFrame().
  recording_client.reset_counts();
  local_host.RequestImplSideInvalidationForCheckerImagedTiles();
  EXPECT_EQ(0u, recording_client.prepare_tiles_requests());
  local_host.PrepareTiles();
  local_graph_runner.RunTasksUntilIdleForTest();
  local_host.tile_manager()->PrepareToDraw();
  runner->RunUntilIdle();
  EXPECT_EQ(2u, local_host.tile_manager()
                    ->checker_image_tracker()
                    .images_pending_invalidation()
                    .size());
  EXPECT_TRUE(layer_2->GetDamageRect().IsEmpty());
  EXPECT_TRUE(layer_3->GetDamageRect().IsEmpty());

  // Frame 2: WillBeginImplFrame clears the latch and schedules PrepareTiles,
  // draining only image 2 and damaging only layer_2.
  local_host.DidFinishImplFrame(frame_1_args);
  layer_1->ResetChangeTracking();
  layer_2->ResetChangeTracking();
  layer_3->ResetChangeTracking();
  recording_client.reset_counts();
  const viz::BeginFrameArgs frame_2_args = viz::CreateBeginFrameArgsForTesting(
      BEGINFRAME_FROM_HERE, 0, 2, runner->NowTicks() + base::Milliseconds(16));
  local_host.WillBeginImplFrame(frame_2_args);
  EXPECT_FALSE(controller->has_pending_checker_drain_next_frame_for_testing());
  EXPECT_GT(recording_client.prepare_tiles_requests(), 0u);

  local_host.PrepareTiles();
  local_graph_runner.RunTasksUntilIdleForTest();
  local_host.tile_manager()->PrepareToDraw();
  runner->RunUntilIdle();
  EXPECT_EQ(1u, local_host.tile_manager()
                    ->checker_image_tracker()
                    .images_pending_invalidation()
                    .size());
  EXPECT_TRUE(controller->has_pending_checker_drain_next_frame_for_testing());
  EXPECT_EQ(1u, recording_client.begin_impl_frame_requests());
  EXPECT_TRUE(layer_1->GetDamageRect().IsEmpty());
  EXPECT_FALSE(layer_2->GetDamageRect().IsEmpty());
  EXPECT_TRUE(layer_3->GetDamageRect().IsEmpty());

  // Frame 3: WillBeginImplFrame + PrepareTiles drains the final image 3 and
  // stops requesting follow-up BeginImplFrames.
  local_host.DidFinishImplFrame(frame_2_args);
  layer_1->ResetChangeTracking();
  layer_2->ResetChangeTracking();
  layer_3->ResetChangeTracking();
  recording_client.reset_counts();
  const viz::BeginFrameArgs frame_3_args = viz::CreateBeginFrameArgsForTesting(
      BEGINFRAME_FROM_HERE, 0, 3, runner->NowTicks() + base::Milliseconds(32));
  local_host.WillBeginImplFrame(frame_3_args);
  EXPECT_FALSE(controller->has_pending_checker_drain_next_frame_for_testing());
  EXPECT_GT(recording_client.prepare_tiles_requests(), 0u);

  local_host.PrepareTiles();
  local_graph_runner.RunTasksUntilIdleForTest();
  local_host.tile_manager()->PrepareToDraw();
  runner->RunUntilIdle();
  local_host.DidFinishImplFrame(frame_3_args);
  EXPECT_FALSE(local_host.tile_manager()->HasPendingCheckerInvalidations());
  EXPECT_FALSE(controller->has_pending_checker_drain_next_frame_for_testing());
  EXPECT_EQ(0u, recording_client.begin_impl_frame_requests());
  EXPECT_FALSE(local_host.tile_manager()
                   ->checker_image_tracker()
                   .has_locked_decodes_for_testing());
  EXPECT_TRUE(layer_1->GetDamageRect().IsEmpty());
  EXPECT_TRUE(layer_2->GetDamageRect().IsEmpty());
  EXPECT_FALSE(layer_3->GetDamageRect().IsEmpty());

  base::RunLoop().RunUntilIdle();
  local_host.ReleaseLayerTreeFrameSink();
}

// Verifies the user experience when scrolling away from a YouTube TV shelf
// whose cold thumbnails just finished decoding while a commit was in flight:
// activating the new sync tree prunes pending checker invalidations for images
// no longer referenced by either the active or pending tree and keeps pending
// invalidations for images still on screen.
TEST_F(CobaltDirectPictureQuadCheckerTest,
       PrunesUnreferencedPendingCheckerInvalidationsOnSyncTreeActivation) {
  RecordingHostImplClient recording_client;
  FakeRenderingStatsInstrumentation stats;
  LayerTreeSettings settings = CreateSettings();
  auto runner = base::MakeRefCounted<base::TestMockTimeTaskRunner>();
  runner->AdvanceMockTickClock(base::Seconds(1));
  FakeImplTaskRunnerProvider runner_provider(runner);
  TestTaskGraphRunner local_graph_runner;
  struct LocalHostImpl : public LayerTreeHostImpl {
    LocalHostImpl(const LayerTreeSettings& s,
                  LayerTreeHostImplClient* c,
                  TaskRunnerProvider* trp,
                  RenderingStatsInstrumentation* rsi,
                  TaskGraphRunner* tgr,
                  scoped_refptr<base::SequencedTaskRunner> img_runner)
        : LayerTreeHostImpl(
              s,
              c,
              trp,
              rsi,
              tgr,
              AnimationHost::CreateForTesting(ThreadInstance::kImpl),
              nullptr,
              0,
              std::move(img_runner),
              nullptr) {}
    ~LocalHostImpl() override {
      if (layer_tree_frame_sink()) {
        ReleaseLayerTreeFrameSink();
      }
    }
  };
  auto sink = FakeLayerTreeFrameSink::Create3dForGpuRasterization();
  LocalHostImpl local_host(settings, &recording_client, &runner_provider,
                           &stats, &local_graph_runner, runner);
  local_host.SetDirectTileCacheHoldoffTickClockForTesting(
      runner->GetMockTickClock());
  local_host.SetVisible(true);
  ASSERT_TRUE(local_host.InitializeFrameSink(sink.get()));
  const viz::BeginFrameArgs frame_1_args = viz::CreateBeginFrameArgsForTesting(
      BEGINFRAME_FROM_HERE, 0, 1, runner->NowTicks());
  local_host.WillBeginImplFrame(frame_1_args);
  local_host.active_tree()->SetDeviceViewportRect(gfx::Rect(1920, 1080));
  local_host.SetMemoryPolicy(ManagedMemoryPolicy(
      64 * 1024 * 1024, gpu::MemoryAllocation::CUTOFF_ALLOW_EVERYTHING, 64));
  local_host.SetTreePriority(SAME_PRIORITY_FOR_BOTH_TREES);

  const gfx::Size kSize(640, 360);
  auto make_thumb_raster = [&](PaintImage::Id id) {
    PaintImage thumb =
        PaintImageBuilder::WithDefault()
            .set_id(id)
            .set_paint_image_generator(CreatePaintImageGenerator(kSize))
            .set_animation_type(PaintImage::AnimationType::kStatic)
            .set_completion_state(PaintImage::CompletionState::kDone)
            .TakePaintImage();
    FakeRecordingSource recording(kSize);
    recording.add_draw_image(thumb, gfx::Point(0, 0));
    recording.Rerecord();
    return base::MakeRefCounted<FakeRasterSource>(recording);
  };

  const PaintImage::Id kept_id = PaintImage::GetNextId();
  const PaintImage::Id dropped_id = PaintImage::GetNextId();

  local_host.CreatePendingTree();
  LayerTreeImpl* pending = local_host.pending_tree();
  pending->SetDeviceViewportRect(gfx::Rect(1920, 1080));
  pending->set_source_frame_number(1);
  auto* pending_kept =
      AddLayer<FakePictureLayerImpl>(pending, make_thumb_raster(kept_id));
  pending_kept->SetBounds(kSize);
  pending_kept->SetDrawsContent(true);
  pending_kept->set_gpu_raster_max_texture_size(gfx::Size(1920, 1080));
  const int kept_layer_id = pending_kept->id();
  SetupRootProperties(pending_kept);
  CreateTransformNode(pending_kept);
  CreateEffectNode(pending_kept);

  auto* pending_dropped =
      AddLayer<FakePictureLayerImpl>(pending, make_thumb_raster(dropped_id));
  pending_dropped->SetBounds(kSize);
  pending_dropped->SetDrawsContent(true);
  pending_dropped->set_gpu_raster_max_texture_size(gfx::Size(1920, 1080));
  const int dropped_layer_id = pending_dropped->id();
  CopyProperties(pending_kept, pending_dropped);
  UpdateDrawProperties(pending);
  local_host.ActivateSyncTree();

  static_cast<FakePictureLayerImpl*>(
      local_host.active_tree()->LayerById(kept_layer_id))
      ->set_gpu_raster_max_texture_size(gfx::Size(1920, 1080));
  static_cast<FakePictureLayerImpl*>(
      local_host.active_tree()->LayerById(dropped_layer_id))
      ->set_gpu_raster_max_texture_size(gfx::Size(1920, 1080));
  UpdateDrawProperties(local_host.active_tree());

  recording_client.set_is_commit_pending(true);
  local_host.PrepareTiles();
  local_graph_runner.RunTasksUntilIdleForTest();
  local_host.tile_manager()->PrepareToDraw();
  runner->RunUntilIdle();
  ASSERT_EQ(2u, local_host.tile_manager()
                    ->checker_image_tracker()
                    .images_pending_invalidation()
                    .size());

  // Activate a replacement sync tree that no longer draws dropped_id.
  local_host.CreatePendingTree();
  LayerTreeImpl* next_pending = local_host.pending_tree();
  next_pending->SetDeviceViewportRect(gfx::Rect(1920, 1080));
  next_pending->set_source_frame_number(2);
  auto* next_dropped = static_cast<FakePictureLayerImpl*>(
      next_pending->LayerById(dropped_layer_id));
  ASSERT_NE(nullptr, next_dropped);
  next_dropped->SetDrawsContent(false);
  UpdateDrawProperties(next_pending);
  recording_client.set_is_commit_pending(false);
  local_host.ActivateSyncTree();

  const PaintImageIdFlatSet& remaining = local_host.tile_manager()
                                             ->checker_image_tracker()
                                             .images_pending_invalidation();
  EXPECT_EQ(1u, remaining.size());
  EXPECT_TRUE(remaining.contains(kept_id));
  EXPECT_FALSE(remaining.contains(dropped_id));

  local_host.DidFinishImplFrame(frame_1_args);
  base::RunLoop().RunUntilIdle();
  local_host.ReleaseLayerTreeFrameSink();
}

// Verifies the user experience during repeated DPAD keypresses on YouTube TV:
// decoded thumbnails are held back for a 700 ms post-input quiet window and
// flush promptly once input pauses (rather than waiting the full 1500 ms
// deferral cap), while sustained input re-arms the quiet window up to the
// 1500 ms max deferral cap so thumbnails are never starved indefinitely.
TEST_F(CobaltDirectPictureQuadLongHoldoffCheckerTest,
       PostInputQuietWindowDefersAndFlushesAt700MsBoundedByMaxDeferral) {
  const gfx::Size kViewportSize(1920, 1080);
  const gfx::Size kSize(640, 360);
  auto make_thumb_raster = [&]() {
    PaintImage thumb =
        PaintImageBuilder::WithDefault()
            .set_id(PaintImage::GetNextId())
            .set_paint_image_generator(CreatePaintImageGenerator(kSize))
            .set_animation_type(PaintImage::AnimationType::kStatic)
            .set_completion_state(PaintImage::CompletionState::kDone)
            .TakePaintImage();
    FakeRecordingSource recording(kSize);
    recording.add_draw_image(thumb, gfx::Point(0, 0));
    recording.Rerecord();
    return base::MakeRefCounted<FakeRasterSource>(recording);
  };

  SetupPendingTree(make_thumb_raster());
  pending_layer()->SetBounds(kSize);
  pending_layer()->SetDrawsContent(true);
  pending_layer()->set_gpu_raster_max_texture_size(kViewportSize);
  CreateTransformNode(pending_layer());
  CreateEffectNode(pending_layer());
  UpdateDrawProperties(host_impl()->pending_tree());
  ActivateTree();
  active_layer()->set_gpu_raster_max_texture_size(kViewportSize);
  UpdateDrawProperties(host_impl()->active_tree());

  host_impl()->SetMemoryPolicy(ManagedMemoryPolicy(
      64 * 1024 * 1024, gpu::MemoryAllocation::CUTOFF_ALLOW_EVERYTHING, 64));
  host_impl()->SetTreePriority(SAME_PRIORITY_FOR_BOTH_TREES);

  const DirectTilingController* controller =
      host_impl()->direct_tiling_controller_for_testing();
  ASSERT_NE(nullptr, controller);

  // Part 1: Single keypress defers settle for 700 ms and flushes promptly at
  // 700 ms (before the 1500 ms max deferral cap).
  host_impl()->NotifyInputEvent(/*is_fling=*/false);
  host_impl()->PrepareTiles();
  task_graph_runner()->RunTasksUntilIdleForTest();
  host_impl()->tile_manager()->PrepareToDraw();
  mock_task_runner_->RunUntilIdle();

  ASSERT_TRUE(host_impl()->tile_manager()->HasPendingCheckerInvalidations());
  EXPECT_TRUE(controller->is_checker_invalidation_timer_armed_for_testing());
  EXPECT_TRUE(controller->HasActiveAnimationForDirectCheckerInvalidation());

  mock_task_runner_->FastForwardBy(base::Milliseconds(699));
  EXPECT_TRUE(controller->HasActiveAnimationForDirectCheckerInvalidation());
  EXPECT_TRUE(controller->is_checker_invalidation_timer_armed_for_testing());

  mock_task_runner_->FastForwardBy(base::Milliseconds(1));
  EXPECT_FALSE(controller->HasActiveAnimationForDirectCheckerInvalidation());
  EXPECT_FALSE(controller->is_checker_invalidation_timer_armed_for_testing());
  EXPECT_TRUE(host_impl()->prepare_tiles_needed());

  host_impl()->PrepareTiles();
  task_graph_runner()->RunTasksUntilIdleForTest();
  host_impl()->tile_manager()->PrepareToDraw();
  mock_task_runner_->RunUntilIdle();
  ASSERT_FALSE(host_impl()->tile_manager()->HasPendingCheckerInvalidations());

  // Part 2: Continuous keypresses every 300 ms keep deferring until the 1500 ms
  // max deferral cap expires.
  SetupPendingTree(make_thumb_raster());
  pending_layer()->SetBounds(kSize);
  pending_layer()->SetDrawsContent(true);
  pending_layer()->set_gpu_raster_max_texture_size(kViewportSize);
  UpdateDrawProperties(host_impl()->pending_tree());
  ActivateTree();
  active_layer()->set_gpu_raster_max_texture_size(kViewportSize);
  UpdateDrawProperties(host_impl()->active_tree());

  host_impl()->NotifyInputEvent(/*is_fling=*/false);
  host_impl()->PrepareTiles();
  task_graph_runner()->RunTasksUntilIdleForTest();
  host_impl()->tile_manager()->PrepareToDraw();
  mock_task_runner_->RunUntilIdle();
  ASSERT_TRUE(host_impl()->tile_manager()->HasPendingCheckerInvalidations());

  for (int i = 0; i < 4; ++i) {
    mock_task_runner_->FastForwardBy(base::Milliseconds(300));
    host_impl()->NotifyInputEvent(/*is_fling=*/false);
    EXPECT_TRUE(controller->HasActiveAnimationForDirectCheckerInvalidation());
  }
  mock_task_runner_->FastForwardBy(base::Milliseconds(299));
  EXPECT_TRUE(controller->HasActiveAnimationForDirectCheckerInvalidation());

  mock_task_runner_->FastForwardBy(base::Milliseconds(1));
  EXPECT_FALSE(controller->HasActiveAnimationForDirectCheckerInvalidation());
  EXPECT_TRUE(host_impl()->prepare_tiles_needed());
}

// Verifies the user experience when the post-animation holdoff timer expires
// shortly after a new DPAD keypress: holdoff expiry is deferred through the
// 700 ms post-input quiet window so textures are not torn down mid-navigation,
// while remaining capped at max_holdoff_until_ (2x holdoff) so continuous input
// cannot pin textures indefinitely.
TEST_F(CobaltDirectPictureQuadLongHoldoffCheckerTest,
       HoldoffExpiryDefersOnRecentInputBoundedByMaxHoldoff) {
  const gfx::Size kViewportSize(1920, 1080);
  SetupPendingTree(CreateNonSolidRasterSource(gfx::Size(200, 100)));
  pending_layer()->SetBounds(gfx::Size(200, 100));
  pending_layer()->SetDrawsContent(true);
  pending_layer()->set_gpu_raster_max_texture_size(kViewportSize);
  TransformNode& node = CreateTransformNode(pending_layer());
  node.has_potential_animation = true;
  CreateEffectNode(pending_layer());
  UpdateDrawProperties(host_impl()->pending_tree());
  ActivateTree();
  active_layer()->set_gpu_raster_max_texture_size(kViewportSize);
  UpdateDrawProperties(host_impl()->active_tree());

  const DirectTilingController* controller =
      host_impl()->direct_tiling_controller_for_testing();
  ASSERT_NE(nullptr, controller);

  host_impl()->PrepareTiles();
  ASSERT_TRUE(controller->is_holdoff_active_for_testing());

  // Stop the animation; holdoff expires at t0 + 1000 ms, max at t0 + 2000 ms.
  GetTransformNode(active_layer())->has_potential_animation = false;
  SetLocalTransformChanged(active_layer());
  UpdateDrawProperties(host_impl()->active_tree());

  // Input at t0 + 900 ms defers holdoff expiry from t0 + 1000 ms to t0 + 1600.
  mock_task_runner_->FastForwardBy(base::Milliseconds(900));
  host_impl()->NotifyInputEvent(/*is_fling=*/false);
  mock_task_runner_->FastForwardBy(base::Milliseconds(100));
  EXPECT_TRUE(controller->is_holdoff_active_for_testing());
  EXPECT_TRUE(controller->is_holdoff_timer_armed_for_testing());

  // Further inputs at t0 + 1300 ms and t0 + 1700 ms keep deferring holdoff up
  // to max_holdoff_until_ (t0 + 2000 ms), after which it expires.
  mock_task_runner_->FastForwardBy(base::Milliseconds(300));
  host_impl()->NotifyInputEvent(/*is_fling=*/false);
  mock_task_runner_->FastForwardBy(base::Milliseconds(100));
  EXPECT_TRUE(controller->is_holdoff_active_for_testing());

  mock_task_runner_->FastForwardBy(base::Milliseconds(300));
  host_impl()->NotifyInputEvent(/*is_fling=*/false);
  mock_task_runner_->FastForwardBy(base::Milliseconds(299));
  EXPECT_TRUE(controller->is_holdoff_active_for_testing());

  mock_task_runner_->FastForwardBy(base::Milliseconds(1));
  EXPECT_FALSE(controller->is_holdoff_active_for_testing());
}

// Verifies the user experience when an overlay or preview animation starts
// while an unoccluded video layer is already visible on screen: active
// animation takes priority over video visibility (holding cached textures and
// refreshing holdoff across timer ticks while the animation runs), and the
// moment the animation completes, OnHoldoffTimerFired and OnPrepareTilesStart
// drop directly to PictureDrawQuad with 0 B VRAM without waiting for holdoff.
TEST_F(CobaltDirectPictureQuadHoldoffTest,
       ActiveAnimationHoldsOverVisibleVideoAndDropsAtZeroMsOnAnimationEnd) {
  const gfx::Size kViewportSize(1920, 1080);
  const gfx::Size kShelfSize(1920, 300);
  const gfx::Size kOverlaySize(320, 180);

  auto shelf_raster = CreateNonSolidRasterSource(kShelfSize);
  auto overlay_raster = CreateNonSolidRasterSource(kOverlaySize);

  SetupPendingTree(nullptr);
  LayerTreeImpl* pending_tree = host_impl()->pending_tree();
  pending_tree->SetDeviceViewportRect(gfx::Rect(kViewportSize));

  SurfaceLayerImpl* pending_video = AddLayer<SurfaceLayerImpl>(pending_tree);
  pending_video->SetBounds(kViewportSize);
  pending_video->SetDrawsContent(true);
  pending_video->SetMayContainVideo(true);
  const viz::SurfaceId video_surface_id(
      viz::FrameSinkId(1, 11),
      viz::LocalSurfaceId(1, base::UnguessableToken::Create()));
  pending_video->SetRange(viz::SurfaceRange(std::nullopt, video_surface_id),
                          std::nullopt);

  FakePictureLayerImpl* pending_shelf =
      AddLayer<FakePictureLayerImpl>(pending_tree, shelf_raster);
  pending_shelf->SetBounds(kShelfSize);
  pending_shelf->SetDrawsContent(true);
  pending_shelf->set_gpu_raster_max_texture_size(kViewportSize);
  const int shelf_id = pending_shelf->id();

  FakePictureLayerImpl* pending_overlay =
      AddLayer<FakePictureLayerImpl>(pending_tree, overlay_raster);
  pending_overlay->SetBounds(kOverlaySize);
  pending_overlay->SetDrawsContent(true);
  pending_overlay->set_gpu_raster_max_texture_size(kViewportSize);
  const int overlay_id = pending_overlay->id();

  pending_layer()->SetDrawsContent(false);
  CreateTransformNode(pending_layer());
  CreateEffectNode(pending_layer());
  CopyProperties(pending_layer(), pending_video);
  CopyProperties(pending_layer(), pending_shelf);
  CopyProperties(pending_layer(), pending_overlay);
  TransformNode& overlay_transform = CreateTransformNode(pending_overlay);
  overlay_transform.has_potential_animation = true;
  overlay_transform.is_currently_animating = true;
  CreateEffectNode(pending_overlay);

  UpdateDrawProperties(pending_tree);
  ActivateTree();

  LayerTreeImpl* tree = host_impl()->active_tree();
  tree->SetDeviceViewportRect(gfx::Rect(kViewportSize));
  auto* shelf_layer =
      static_cast<FakePictureLayerImpl*>(tree->LayerById(shelf_id));
  auto* overlay_layer =
      static_cast<FakePictureLayerImpl*>(tree->LayerById(overlay_id));
  shelf_layer->set_gpu_raster_max_texture_size(kViewportSize);
  overlay_layer->set_gpu_raster_max_texture_size(kViewportSize);
  UpdateDrawProperties(tree);

  host_impl()->SetMemoryPolicy(ManagedMemoryPolicy(
      64 * 1024 * 1024, gpu::MemoryAllocation::CUTOFF_ALLOW_EVERYTHING, 64));
  host_impl()->SetTreePriority(SAME_PRIORITY_FOR_BOTH_TREES);

  DirectTilingController* controller = host_impl()->direct_tiling_controller();
  ASSERT_NE(nullptr, controller);
  ASSERT_TRUE(controller->HasActiveVisibleVideoLayer(tree));
  ASSERT_TRUE(controller->HasAnyActiveTreeAnimationForDirectMode(tree));

  // Active animation over visible video arms holdoff and holds textures.
  host_impl()->PrepareTiles();
  task_graph_runner()->RunTasksUntilIdleForTest();
  host_impl()->tile_manager()->PrepareToDraw();
  EXPECT_TRUE(controller->is_holdoff_active_for_testing());
  EXPECT_TRUE(controller->ShouldHoldDirectPictureTilesInTexture(tree));
  EXPECT_TRUE(shelf_layer->ShouldCacheTileInTexture());
  EXPECT_GT(host_impl()->resource_pool()->memory_usage_bytes(), 0u);

  // Holdoff timer firing while animation is still active refreshes holdoff
  // rather than dropping textures because of the visible video layer.
  holdoff_task_runner_->FastForwardBy(base::Milliseconds(400));
  EXPECT_TRUE(controller->is_holdoff_active_for_testing());
  EXPECT_TRUE(controller->is_holdoff_timer_armed_for_testing());
  EXPECT_TRUE(controller->ShouldHoldDirectPictureTilesInTexture(tree));

  // Once the animation ends, OnPrepareTilesStart cancels holdoff immediately
  // (0 ms delay) and reclaims tile textures back to 0 B.
  TransformTree& transforms = tree->property_trees()->transform_tree_mutable();
  TransformNode* active_overlay_transform = GetTransformNode(overlay_layer);
  active_overlay_transform->has_potential_animation = false;
  active_overlay_transform->is_currently_animating = false;
  transforms.set_needs_update(true);
  tree->set_needs_update_draw_properties();
  UpdateDrawProperties(tree);

  EXPECT_FALSE(controller->ShouldHoldDirectPictureTilesInTexture(tree));
  host_impl()->PrepareTiles();
  EXPECT_FALSE(controller->is_holdoff_active_for_testing());
  EXPECT_FALSE(shelf_layer->ShouldCacheTileInTexture());
  EXPECT_EQ(0u, host_impl()->resource_pool()->memory_usage_bytes());
}

// Verifies the user experience when a DPAD keypress triggers both a 1000 ms
// texture holdoff and a 700 ms post-input quiet window while a decoded
// thumbnail is pending: the checker deferral timer uses the later holdoff
// deadline (1000 ms) rather than clamping prematurely down to 700 ms, while
// remaining bounded by the 1500 ms max deferral cap.
TEST_F(CobaltDirectPictureQuadLongHoldoffCheckerTest,
       CheckerDeferralTimerDoesNotClampBelowActiveHoldoffDeadline) {
  const gfx::Size kViewportSize(1920, 1080);
  const gfx::Size kSize(640, 360);
  PaintImage thumb =
      PaintImageBuilder::WithDefault()
          .set_id(PaintImage::GetNextId())
          .set_paint_image_generator(CreatePaintImageGenerator(kSize))
          .set_animation_type(PaintImage::AnimationType::kStatic)
          .set_completion_state(PaintImage::CompletionState::kDone)
          .TakePaintImage();
  FakeRecordingSource recording(kSize);
  recording.add_draw_image(thumb, gfx::Point(0, 0));
  recording.Rerecord();
  auto raster_source = base::MakeRefCounted<FakeRasterSource>(recording);

  SetupPendingTree(raster_source);
  pending_layer()->SetBounds(kSize);
  pending_layer()->SetDrawsContent(true);
  pending_layer()->set_gpu_raster_max_texture_size(kViewportSize);
  TransformNode& node = CreateTransformNode(pending_layer());
  node.has_potential_animation = true;
  CreateEffectNode(pending_layer());
  UpdateDrawProperties(host_impl()->pending_tree());
  ActivateTree();
  active_layer()->set_gpu_raster_max_texture_size(kViewportSize);
  UpdateDrawProperties(host_impl()->active_tree());

  host_impl()->SetMemoryPolicy(ManagedMemoryPolicy(
      64 * 1024 * 1024, gpu::MemoryAllocation::CUTOFF_ALLOW_EVERYTHING, 64));
  host_impl()->SetTreePriority(SAME_PRIORITY_FOR_BOTH_TREES);

  DirectTilingController* controller = host_impl()->direct_tiling_controller();
  ASSERT_NE(nullptr, controller);

  // Decode the thumbnail while animation is active, then refresh holdoff to a
  // full 1000 ms window and record input at the same timestamp (700 ms quiet
  // window < 1000 ms holdoff).
  host_impl()->PrepareTiles();
  task_graph_runner()->RunTasksUntilIdleForTest();
  host_impl()->tile_manager()->PrepareToDraw();
  mock_task_runner_->FastForwardBy(
      AsyncCheckerImagePolicy::kMaxAsyncDecodePauseDuration);
  ASSERT_TRUE(host_impl()->tile_manager()->HasPendingCheckerInvalidations());

  host_impl()->PrepareTiles();
  ASSERT_TRUE(controller->is_holdoff_active_for_testing());
  GetTransformNode(active_layer())->has_potential_animation = false;
  SetLocalTransformChanged(active_layer());
  UpdateDrawProperties(host_impl()->active_tree());
  host_impl()->PrepareTiles();
  ASSERT_FALSE(host_impl()->prepare_tiles_needed());

  host_impl()->NotifyInputEvent(/*is_fling=*/false);
  ASSERT_TRUE(controller->is_checker_invalidation_timer_armed_for_testing());

  // Cancel holdoff shortly before quiet_until (700 ms) without flushing: if
  // ScheduleCheckerInvalidationDeferralTimerIfNeeded had clamped the timer down
  // to quiet_until (700 ms), it would fire at +700 ms and schedule PrepareTiles
  // immediately. Instead, it must remain armed until the 1000 ms holdoff
  // deadline (and then fire and schedule PrepareTiles at +1000 ms).
  mock_task_runner_->FastForwardBy(base::Milliseconds(650));
  controller->CancelHoldoff(/*mark_tiles_dirty=*/false,
                            /*cancel_checker_deferral=*/false);
  ASSERT_FALSE(host_impl()->prepare_tiles_needed());

  mock_task_runner_->FastForwardBy(base::Milliseconds(50));
  EXPECT_TRUE(controller->is_checker_invalidation_timer_armed_for_testing());
  EXPECT_FALSE(host_impl()->prepare_tiles_needed());
  EXPECT_TRUE(host_impl()->tile_manager()->HasPendingCheckerInvalidations());

  mock_task_runner_->FastForwardBy(base::Milliseconds(299));
  EXPECT_TRUE(controller->is_checker_invalidation_timer_armed_for_testing());
  EXPECT_FALSE(host_impl()->prepare_tiles_needed());

  mock_task_runner_->FastForwardBy(base::Milliseconds(1));
  EXPECT_FALSE(controller->is_checker_invalidation_timer_armed_for_testing());
  EXPECT_TRUE(host_impl()->prepare_tiles_needed());
}

// Verifies the user experience after a non-animating browse focus commit (such
// as a topic tab switch or synthetic DOM keypress) and while a subsequent
// commit is in flight: activating the non-animating commit arms the 700 ms
// quiet window so decodes finishing shortly afterward coalesce instead of
// emitting trailing compositor redraws, and a required RESOURCE_MODE tile
// completing while CommitPending is true defers SetNeedsRedraw() until commit
// activation or BeginMainFrameAborted(next_bmf=false).
TEST_F(CobaltDirectPictureQuadCheckerTest,
       NonAnimatingCommitCoalescesPostCommitDecodesAndDefersResourceRedraw) {
  RecordingHostImplClient recording_client;
  FakeRenderingStatsInstrumentation stats;
  LayerTreeSettings settings = CreateSettings();
  settings.direct_picture_quad_cache_holdoff = base::Milliseconds(1000);
  auto runner = base::MakeRefCounted<base::TestMockTimeTaskRunner>();
  runner->AdvanceMockTickClock(base::Seconds(1));
  FakeImplTaskRunnerProvider runner_provider(runner);
  TestTaskGraphRunner local_graph_runner;
  struct LocalHostImpl : public LayerTreeHostImpl {
    LocalHostImpl(const LayerTreeSettings& s,
                  LayerTreeHostImplClient* c,
                  TaskRunnerProvider* trp,
                  RenderingStatsInstrumentation* rsi,
                  TaskGraphRunner* tgr,
                  scoped_refptr<base::SequencedTaskRunner> img_runner)
        : LayerTreeHostImpl(
              s,
              c,
              trp,
              rsi,
              tgr,
              AnimationHost::CreateForTesting(ThreadInstance::kImpl),
              nullptr,
              0,
              std::move(img_runner),
              nullptr) {}
    ~LocalHostImpl() override {
      if (layer_tree_frame_sink()) {
        ReleaseLayerTreeFrameSink();
      }
    }
  };
  auto sink = FakeLayerTreeFrameSink::Create3dForGpuRasterization();
  LocalHostImpl local_host(settings, &recording_client, &runner_provider,
                           &stats, &local_graph_runner, runner);
  local_host.SetDirectTileCacheHoldoffTickClockForTesting(
      runner->GetMockTickClock());
  local_host.SetVisible(true);
  ASSERT_TRUE(local_host.InitializeFrameSink(sink.get()));
  const viz::BeginFrameArgs frame_1_args = viz::CreateBeginFrameArgsForTesting(
      BEGINFRAME_FROM_HERE, 0, 1, runner->NowTicks());
  local_host.WillBeginImplFrame(frame_1_args);
  local_host.active_tree()->SetDeviceViewportRect(gfx::Rect(1920, 1080));
  local_host.SetMemoryPolicy(ManagedMemoryPolicy(
      64 * 1024 * 1024, gpu::MemoryAllocation::CUTOFF_ALLOW_EVERYTHING, 64));
  local_host.SetTreePriority(SAME_PRIORITY_FOR_BOTH_TREES);

  const gfx::Size kSize(640, 360);
  PaintImage thumb =
      PaintImageBuilder::WithDefault()
          .set_id(PaintImage::GetNextId())
          .set_paint_image_generator(CreatePaintImageGenerator(kSize))
          .set_animation_type(PaintImage::AnimationType::kStatic)
          .set_completion_state(PaintImage::CompletionState::kDone)
          .TakePaintImage();
  FakeRecordingSource recording(kSize);
  recording.add_draw_image(thumb, gfx::Point(0, 0));
  recording.Rerecord();
  auto raster_source = base::MakeRefCounted<FakeRasterSource>(recording);

  local_host.CreatePendingTree();
  LayerTreeImpl* pending = local_host.pending_tree();
  pending->SetDeviceViewportRect(gfx::Rect(1920, 1080));
  pending->set_source_frame_number(1);
  auto* pending_root = AddLayer<FakePictureLayerImpl>(pending, raster_source);
  pending_root->SetBounds(kSize);
  pending_root->SetDrawsContent(true);
  pending_root->set_gpu_raster_max_texture_size(gfx::Size(1920, 1080));
  const int root_id = pending_root->id();
  SetupRootProperties(pending_root);
  CreateTransformNode(pending_root);
  CreateEffectNode(pending_root);
  UpdateDrawProperties(pending);
  local_host.ActivateSyncTree();

  auto* active = static_cast<FakePictureLayerImpl*>(
      local_host.active_tree()->LayerById(root_id));
  ASSERT_NE(nullptr, active);
  active->set_gpu_raster_max_texture_size(gfx::Size(1920, 1080));
  UpdateDrawProperties(local_host.active_tree());

  const DirectTilingController* controller =
      local_host.direct_tiling_controller_for_testing();
  ASSERT_NE(nullptr, controller);

  // Part 1: A decode completing 50 ms after a non-animating commit stays
  // coalesced for the remaining 650 ms of the 700 ms post-commit quiet window.
  runner->FastForwardBy(base::Milliseconds(50));
  recording_client.reset_counts();
  local_host.PrepareTiles();
  local_graph_runner.RunTasksUntilIdleForTest();
  local_host.tile_manager()->PrepareToDraw();
  runner->RunUntilIdle();

  ASSERT_TRUE(local_host.tile_manager()->HasPendingCheckerInvalidations());
  EXPECT_TRUE(controller->is_checker_invalidation_timer_armed_for_testing());
  EXPECT_EQ(0u, recording_client.prepare_tiles_requests());

  runner->FastForwardBy(base::Milliseconds(649));
  EXPECT_TRUE(local_host.tile_manager()->HasPendingCheckerInvalidations());
  EXPECT_EQ(0u, recording_client.prepare_tiles_requests());

  runner->FastForwardBy(base::Milliseconds(1));
  EXPECT_FALSE(controller->is_checker_invalidation_timer_armed_for_testing());
  EXPECT_GT(recording_client.prepare_tiles_requests(), 0u);

  // Drain settled decode cleanly.
  local_host.PrepareTiles();
  local_graph_runner.RunTasksUntilIdleForTest();
  local_host.tile_manager()->PrepareToDraw();
  runner->RunUntilIdle();
  ASSERT_FALSE(local_host.tile_manager()->HasPendingCheckerInvalidations());

  // Part 2: A required RESOURCE_MODE tile finishing while CommitPending is true
  // defers SetNeedsRedraw() and flushes on
  // BeginMainFrameAborted(next_bmf=false).
  TransformTree& transforms =
      local_host.active_tree()->property_trees()->transform_tree_mutable();
  TransformNode* active_transform = GetTransformNode(active);
  active_transform->has_potential_animation = true;
  transforms.set_needs_update(true);
  local_host.active_tree()->set_needs_update_draw_properties();
  UpdateDrawProperties(local_host.active_tree());
  local_host.PrepareTiles();
  local_graph_runner.RunTasksUntilIdleForTest();
  local_host.tile_manager()->PrepareToDraw();
  runner->RunUntilIdle();

  active->HighResTiling()->UpdateAllRequiredStateForTesting();
  Tile* tile = active->HighResTiling()->TileAt(0, 0);
  ASSERT_NE(nullptr, tile);
  ASSERT_EQ(TileDrawInfo::RESOURCE_MODE, tile->draw_info().mode());
  ASSERT_TRUE(tile->required_for_draw());

  active->ResetChangeTracking();
  recording_client.reset_counts();
  recording_client.set_is_commit_pending(true);
  local_host.NotifyTileStateChanged(tile, /*update_damage=*/true);
  EXPECT_EQ(0u, recording_client.redraw_requests());
  EXPECT_TRUE(controller->has_deferred_direct_picture_redraw_for_testing());
  EXPECT_FALSE(active->GetDamageRect().IsEmpty());

  local_host.BeginMainFrameAborted(
      CommitEarlyOutReason::kFinishedNoUpdates, {},
      viz::CreateBeginFrameArgsForTesting(BEGINFRAME_FROM_HERE, 0, 2,
                                          runner->NowTicks()),
      /*next_bmf=*/false, /*scroll_and_viewport_changes_synced=*/true);
  recording_client.set_is_commit_pending(false);
  runner->RunUntilIdle();
  EXPECT_GT(recording_client.redraw_requests(), 0u);
  EXPECT_FALSE(controller->has_deferred_direct_picture_redraw_for_testing());

  local_host.DidFinishImplFrame(frame_1_args);
  base::RunLoop().RunUntilIdle();
  local_host.ReleaseLayerTreeFrameSink();
}

// Verifies the user experience when a main-thread commit or impl-side
// invalidation starts a new shelf animation while decoded thumbnails are
// already pending invalidation: UpdateSyncTreeAfterCommitOrImplSideInvalidation
// defers draining those checker images onto the animation-starting sync tree so
// animation frame 1 stays free of tile invalidation work, drains them once the
// deferral cap is reached, and drains immediately on non-animating sync trees.
TEST_F(CobaltDirectPictureQuadLongHoldoffCheckerTest,
       SyncTreeWithActiveAnimationDefersPendingCheckerInvalidationsUntilCap) {
  const gfx::Size kViewportSize(1920, 1080);
  const gfx::Size kSize(640, 360);
  auto make_thumb_raster = [&]() {
    PaintImage thumb =
        PaintImageBuilder::WithDefault()
            .set_id(PaintImage::GetNextId())
            .set_paint_image_generator(CreatePaintImageGenerator(kSize))
            .set_animation_type(PaintImage::AnimationType::kStatic)
            .set_completion_state(PaintImage::CompletionState::kDone)
            .TakePaintImage();
    FakeRecordingSource recording(kSize);
    recording.add_draw_image(thumb, gfx::Point(0, 0));
    recording.Rerecord();
    return base::MakeRefCounted<FakeRasterSource>(recording);
  };

  SetupPendingTree(make_thumb_raster());
  LayerTreeImpl* pending = host_impl()->pending_tree();
  pending->SetDeviceViewportRect(gfx::Rect(kViewportSize));
  pending_layer()->SetBounds(kSize);
  pending_layer()->SetDrawsContent(true);
  pending_layer()->set_gpu_raster_max_texture_size(kViewportSize);
  CreateTransformNode(pending_layer());
  CreateEffectNode(pending_layer());

  auto* pending_anim = AddLayer<FakePictureLayerImpl>(
      pending, CreateNonSolidRasterSource(gfx::Size(100, 100)));
  pending_anim->SetBounds(gfx::Size(100, 100));
  pending_anim->SetDrawsContent(true);
  pending_anim->set_gpu_raster_max_texture_size(kViewportSize);
  const int anim_id = pending_anim->id();
  CopyProperties(pending_layer(), pending_anim);
  TransformNode& anim_node = CreateTransformNode(pending_anim);
  anim_node.has_potential_animation = true;

  UpdateDrawProperties(pending);
  ActivateTree();
  active_layer()->set_gpu_raster_max_texture_size(kViewportSize);
  auto* active_anim = static_cast<FakePictureLayerImpl*>(
      host_impl()->active_tree()->LayerById(anim_id));
  ASSERT_NE(nullptr, active_anim);
  active_anim->set_gpu_raster_max_texture_size(kViewportSize);
  UpdateDrawProperties(host_impl()->active_tree());

  host_impl()->SetMemoryPolicy(ManagedMemoryPolicy(
      64 * 1024 * 1024, gpu::MemoryAllocation::CUTOFF_ALLOW_EVERYTHING, 64));
  host_impl()->SetTreePriority(SAME_PRIORITY_FOR_BOTH_TREES);

  const DirectTilingController* controller =
      host_impl()->direct_tiling_controller_for_testing();
  ASSERT_NE(nullptr, controller);

  // Decode the thumbnail while CommitPending holds it in
  // images_pending_invalidation() (advancing past the 750 ms async decode pause
  // safety cap so the decode finishes while active_anim is animating).
  host_impl()->client()->set_is_commit_pending(true);
  host_impl()->PrepareTiles();
  task_graph_runner()->RunTasksUntilIdleForTest();
  host_impl()->tile_manager()->PrepareToDraw();
  mock_task_runner_->FastForwardBy(
      AsyncCheckerImagePolicy::kMaxAsyncDecodePauseDuration);
  ASSERT_TRUE(host_impl()->tile_manager()->HasPendingCheckerInvalidations());
  ASSERT_FALSE(
      host_impl()->tile_manager()->HasCheckerImagesPendingSyncTreeActivation());
  host_impl()->client()->set_is_commit_pending(false);

  // 1. A sync tree with an active animation defers draining pending checker
  // invalidations while below the 1500 ms deferral cap.
  host_impl()->InvalidateContentOnImplSide();
  ASSERT_TRUE(host_impl()->HasPendingTree());
  EXPECT_TRUE(controller->ShouldDeferCheckerInvalidationsOnSyncTree(
      host_impl()->sync_tree()));
  EXPECT_TRUE(host_impl()->tile_manager()->HasPendingCheckerInvalidations());
  EXPECT_FALSE(
      host_impl()->tile_manager()->HasCheckerImagesPendingSyncTreeActivation());
  host_impl()->ActivateSyncTree();
  UpdateDrawProperties(host_impl()->active_tree());

  // 2. Once oldest_pending reaches the 1500 ms deferral cap, even an animating
  // sync tree drains pending checker invalidations normally.
  host_impl()->client()->set_is_commit_pending(true);
  mock_task_runner_->FastForwardBy(base::Milliseconds(1500));
  host_impl()->client()->set_is_commit_pending(false);

  host_impl()->InvalidateContentOnImplSide();
  ASSERT_TRUE(host_impl()->HasPendingTree());
  EXPECT_FALSE(controller->ShouldDeferCheckerInvalidationsOnSyncTree(
      host_impl()->sync_tree()));
  EXPECT_FALSE(host_impl()->tile_manager()->HasPendingCheckerInvalidations());
  EXPECT_TRUE(
      host_impl()->tile_manager()->HasCheckerImagesPendingSyncTreeActivation());
  host_impl()->ActivateSyncTree();
  UpdateDrawProperties(host_impl()->active_tree());

  // 3. A non-animating sync tree drains pending checker invalidations
  // immediately without waiting for the deferral cap.
  SetupPendingTree(make_thumb_raster(), gfx::Size(), Region(gfx::Rect(kSize)));
  pending = host_impl()->pending_tree();
  pending->SetDeviceViewportRect(gfx::Rect(kViewportSize));
  pending_layer()->SetBounds(kSize);
  pending_layer()->SetDrawsContent(true);
  pending_layer()->set_gpu_raster_max_texture_size(kViewportSize);
  auto* static_pending_anim =
      static_cast<FakePictureLayerImpl*>(pending->LayerById(anim_id));
  ASSERT_NE(nullptr, static_pending_anim);
  GetTransformNode(static_pending_anim)->has_potential_animation = false;
  SetLocalTransformChanged(static_pending_anim);
  UpdateDrawProperties(pending);
  ActivateTree();
  active_layer()->set_gpu_raster_max_texture_size(kViewportSize);
  UpdateDrawProperties(host_impl()->active_tree());

  host_impl()->client()->set_is_commit_pending(true);
  host_impl()->PrepareTiles();
  task_graph_runner()->RunTasksUntilIdleForTest();
  host_impl()->tile_manager()->PrepareToDraw();
  mock_task_runner_->RunUntilIdle();
  ASSERT_TRUE(host_impl()->tile_manager()->HasPendingCheckerInvalidations());
  host_impl()->client()->set_is_commit_pending(false);

  host_impl()->InvalidateContentOnImplSide();
  ASSERT_TRUE(host_impl()->HasPendingTree());
  EXPECT_FALSE(controller->ShouldDeferCheckerInvalidationsOnSyncTree(
      host_impl()->sync_tree()));
  EXPECT_FALSE(host_impl()->tile_manager()->HasPendingCheckerInvalidations());
  EXPECT_TRUE(
      host_impl()->tile_manager()->HasCheckerImagesPendingSyncTreeActivation());
  host_impl()->ActivateSyncTree();
  UpdateDrawProperties(host_impl()->active_tree());
}

// Verifies the default-OFF invariant for CobaltEvictUnusedTileResources:
// releasing a rasterized tile, cancelling direct-tiling holdoff, and idling for
// 1 second all retain unused tile resources in ResourcePool until the stock
// 5-second ResourcePool::kDefaultExpirationDelay elapses.
TEST_F(CobaltDirectPictureQuadCheckerTest,
       EvictUnusedTileResourcesDefaultOffPreservesResourcePoolReuse) {
  ASSERT_FALSE(base::FeatureList::IsEnabled(
      base::features::kCobaltEvictUnusedTileResources));

  RecordingHostImplClient recording_client;
  FakeRenderingStatsInstrumentation stats;
  LayerTreeSettings settings = CreateSettings();
  settings.direct_picture_quad_cache_holdoff = base::Milliseconds(1000);
  auto runner = base::MakeRefCounted<base::TestMockTimeTaskRunner>();
  runner->AdvanceMockTickClock(base::Seconds(1));
  FakeImplTaskRunnerProvider runner_provider(runner);
  TestTaskGraphRunner local_graph_runner;
  struct LocalHostImpl : public LayerTreeHostImpl {
    LocalHostImpl(const LayerTreeSettings& s,
                  LayerTreeHostImplClient* c,
                  TaskRunnerProvider* trp,
                  RenderingStatsInstrumentation* rsi,
                  TaskGraphRunner* tgr,
                  scoped_refptr<base::SequencedTaskRunner> img_runner)
        : LayerTreeHostImpl(
              s,
              c,
              trp,
              rsi,
              tgr,
              AnimationHost::CreateForTesting(ThreadInstance::kImpl),
              nullptr,
              0,
              std::move(img_runner),
              nullptr) {}
    ~LocalHostImpl() override {
      if (layer_tree_frame_sink()) {
        ReleaseLayerTreeFrameSink();
      }
    }
  };
  auto sink = FakeLayerTreeFrameSink::Create3dForGpuRasterization();
  LocalHostImpl local_host(settings, &recording_client, &runner_provider,
                           &stats, &local_graph_runner, runner);
  local_host.SetDirectTileCacheHoldoffTickClockForTesting(
      runner->GetMockTickClock());
  local_host.SetVisible(true);
  ASSERT_TRUE(local_host.InitializeFrameSink(sink.get()));
  ResourcePool* pool = local_host.resource_pool();
  ASSERT_NE(nullptr, pool);
  pool->SetClockForTesting(runner->GetMockTickClock());

  const viz::BeginFrameArgs frame_1_args = viz::CreateBeginFrameArgsForTesting(
      BEGINFRAME_FROM_HERE, 0, 1, runner->NowTicks());
  local_host.WillBeginImplFrame(frame_1_args);
  local_host.active_tree()->SetDeviceViewportRect(gfx::Rect(1920, 1080));
  local_host.SetMemoryPolicy(ManagedMemoryPolicy(
      64 * 1024 * 1024, gpu::MemoryAllocation::CUTOFF_ALLOW_EVERYTHING, 64));
  local_host.SetTreePriority(SAME_PRIORITY_FOR_BOTH_TREES);

  const gfx::Size kSize(256, 256);
  local_host.CreatePendingTree();
  LayerTreeImpl* pending = local_host.pending_tree();
  pending->SetDeviceViewportRect(gfx::Rect(1920, 1080));
  auto* pending_root = AddLayer<FakePictureLayerImpl>(
      pending, CreateNonSolidRasterSource(kSize));
  pending_root->SetBounds(kSize);
  pending_root->SetDrawsContent(true);
  pending_root->set_gpu_raster_max_texture_size(gfx::Size(1920, 1080));
  const int root_id = pending_root->id();
  SetupRootProperties(pending_root);
  TransformNode& node = CreateTransformNode(pending_root);
  node.has_potential_animation = true;
  CreateEffectNode(pending_root);
  UpdateDrawProperties(pending);
  local_host.ActivateSyncTree();

  auto* active = static_cast<FakePictureLayerImpl*>(
      local_host.active_tree()->LayerById(root_id));
  ASSERT_NE(nullptr, active);
  active->set_gpu_raster_max_texture_size(gfx::Size(1920, 1080));
  UpdateDrawProperties(local_host.active_tree());

  local_host.PrepareTiles();
  local_graph_runner.RunTasksUntilIdleForTest();
  local_host.tile_manager()->PrepareToDraw();
  ASSERT_GT(pool->memory_usage_bytes(), 0u);
  ASSERT_GT(pool->GetTotalMemoryUsageForTesting(), 0u);
  ASSERT_GT(pool->GetTotalResourceCountForTesting(), 0u);

  // Releasing the tile returns its resource to unused_resources_ instead of
  // evicting it immediately when CobaltEvictUnusedTileResources is disabled.
  active->picture_layer_tiling_set()->RemoveAllTiles();
  EXPECT_EQ(0u, pool->memory_usage_bytes());
  EXPECT_GT(pool->GetTotalMemoryUsageForTesting(), 0u);
  EXPECT_GT(pool->GetTotalResourceCountForTesting(), 0u);

  // CancelHoldoff(mark_tiles_dirty=true) leaves unused resources intact when
  // disabled.
  DirectTilingController* controller = local_host.direct_tiling_controller();
  ASSERT_NE(nullptr, controller);
  ASSERT_TRUE(controller->is_holdoff_active_for_testing());
  controller->CancelHoldoff(/*mark_tiles_dirty=*/true);
  EXPECT_GT(pool->GetTotalMemoryUsageForTesting(), 0u);

  // Default 5 s expiration delay retains the unused resource at 1 s and evicts
  // it at 5 s.
  runner->FastForwardBy(base::Seconds(1));
  EXPECT_GT(pool->GetTotalMemoryUsageForTesting(), 0u);
  runner->FastForwardBy(base::Seconds(4));
  EXPECT_EQ(0u, pool->GetTotalMemoryUsageForTesting());
  EXPECT_EQ(0u, pool->GetTotalResourceCountForTesting());

  local_host.DidFinishImplFrame(frame_1_args);
  base::RunLoop().RunUntilIdle();
  local_host.ReleaseLayerTreeFrameSink();
}

// Verifies the user experience when CobaltEvictUnusedTileResources is enabled
// on low-VRAM TV devices: releasing a tile immediately evicts its GPU resource
// instead of parking it in unused_resources_, cancelling direct-tiling holdoff
// immediately evicts and flushes any remaining unused pool resources, and
// InitializeFrameSink shortens ResourcePool's idle expiration delay to 1 s.
TEST_F(CobaltDirectPictureQuadCheckerTest,
       EvictUnusedTileResourcesImmediatelyReclaimsOnReleaseCancelAnd1sIdle) {
  base::test::ScopedFeatureList feature_list;
  feature_list.InitAndEnableFeature(
      base::features::kCobaltEvictUnusedTileResources);

  RecordingHostImplClient recording_client;
  FakeRenderingStatsInstrumentation stats;
  LayerTreeSettings settings = CreateSettings();
  settings.direct_picture_quad_cache_holdoff = base::Milliseconds(1000);
  auto runner = base::MakeRefCounted<base::TestMockTimeTaskRunner>();
  runner->AdvanceMockTickClock(base::Seconds(1));
  FakeImplTaskRunnerProvider runner_provider(runner);
  TestTaskGraphRunner local_graph_runner;
  struct LocalHostImpl : public LayerTreeHostImpl {
    LocalHostImpl(const LayerTreeSettings& s,
                  LayerTreeHostImplClient* c,
                  TaskRunnerProvider* trp,
                  RenderingStatsInstrumentation* rsi,
                  TaskGraphRunner* tgr,
                  scoped_refptr<base::SequencedTaskRunner> img_runner)
        : LayerTreeHostImpl(
              s,
              c,
              trp,
              rsi,
              tgr,
              AnimationHost::CreateForTesting(ThreadInstance::kImpl),
              nullptr,
              0,
              std::move(img_runner),
              nullptr) {}
    ~LocalHostImpl() override {
      if (layer_tree_frame_sink()) {
        ReleaseLayerTreeFrameSink();
      }
    }
  };
  auto sink = FakeLayerTreeFrameSink::Create3dForGpuRasterization();
  LocalHostImpl local_host(settings, &recording_client, &runner_provider,
                           &stats, &local_graph_runner, runner);
  local_host.SetDirectTileCacheHoldoffTickClockForTesting(
      runner->GetMockTickClock());
  local_host.SetVisible(true);
  ASSERT_TRUE(local_host.InitializeFrameSink(sink.get()));
  ResourcePool* pool = local_host.resource_pool();
  ASSERT_NE(nullptr, pool);
  pool->SetClockForTesting(runner->GetMockTickClock());

  const viz::BeginFrameArgs frame_1_args = viz::CreateBeginFrameArgsForTesting(
      BEGINFRAME_FROM_HERE, 0, 1, runner->NowTicks());
  local_host.WillBeginImplFrame(frame_1_args);
  local_host.active_tree()->SetDeviceViewportRect(gfx::Rect(1920, 1080));
  local_host.SetMemoryPolicy(ManagedMemoryPolicy(
      64 * 1024 * 1024, gpu::MemoryAllocation::CUTOFF_ALLOW_EVERYTHING, 64));
  local_host.SetTreePriority(SAME_PRIORITY_FOR_BOTH_TREES);

  const gfx::Size kSize(256, 256);
  local_host.CreatePendingTree();
  LayerTreeImpl* pending = local_host.pending_tree();
  pending->SetDeviceViewportRect(gfx::Rect(1920, 1080));
  auto* pending_root = AddLayer<FakePictureLayerImpl>(
      pending, CreateNonSolidRasterSource(kSize));
  pending_root->SetBounds(kSize);
  pending_root->SetDrawsContent(true);
  pending_root->set_gpu_raster_max_texture_size(gfx::Size(1920, 1080));
  const int root_id = pending_root->id();
  SetupRootProperties(pending_root);
  TransformNode& node = CreateTransformNode(pending_root);
  node.has_potential_animation = true;
  CreateEffectNode(pending_root);
  UpdateDrawProperties(pending);
  local_host.ActivateSyncTree();

  auto* active = static_cast<FakePictureLayerImpl*>(
      local_host.active_tree()->LayerById(root_id));
  ASSERT_NE(nullptr, active);
  active->set_gpu_raster_max_texture_size(gfx::Size(1920, 1080));
  UpdateDrawProperties(local_host.active_tree());

  local_host.PrepareTiles();
  local_graph_runner.RunTasksUntilIdleForTest();
  local_host.tile_manager()->PrepareToDraw();
  ASSERT_GT(pool->memory_usage_bytes(), 0u);
  ASSERT_GT(pool->GetTotalMemoryUsageForTesting(), 0u);
  ASSERT_GT(pool->GetTotalResourceCountForTesting(), 0u);

  // 1. TileManager::Release() immediately evicts released tile resources.
  active->picture_layer_tiling_set()->RemoveAllTiles();
  EXPECT_EQ(0u, pool->memory_usage_bytes());
  EXPECT_EQ(0u, pool->GetTotalMemoryUsageForTesting());
  EXPECT_EQ(0u, pool->GetTotalResourceCountForTesting());

  // 2. DirectTilingController::CancelHoldoff(mark_tiles_dirty=true) immediately
  // evicts and flushes any unused resources sitting in ResourcePool.
  ResourcePool::InUsePoolResource unused_for_cancel = pool->AcquireResource(
      gfx::Size(64, 64), viz::SinglePlaneFormat::kRGBA_8888, gfx::ColorSpace());
  pool->ReleaseResource(std::move(unused_for_cancel));
  ASSERT_EQ(0u, pool->resource_count());
  ASSERT_EQ(1u, pool->GetTotalResourceCountForTesting());

  DirectTilingController* controller = local_host.direct_tiling_controller();
  ASSERT_NE(nullptr, controller);
  ASSERT_TRUE(controller->is_holdoff_active_for_testing());
  controller->CancelHoldoff(/*mark_tiles_dirty=*/true);
  EXPECT_EQ(0u, pool->GetTotalResourceCountForTesting());

  // 3. InitializeFrameSink() configures a 1 s ResourcePool expiration delay so
  // any unused resource expires at 1 s rather than 5 s.
  ResourcePool::InUsePoolResource unused_for_timer = pool->AcquireResource(
      gfx::Size(64, 64), viz::SinglePlaneFormat::kRGBA_8888, gfx::ColorSpace());
  pool->ReleaseResource(std::move(unused_for_timer));
  ASSERT_EQ(1u, pool->GetTotalResourceCountForTesting());

  runner->FastForwardBy(base::Milliseconds(999));
  EXPECT_EQ(1u, pool->GetTotalResourceCountForTesting());

  runner->FastForwardBy(base::Milliseconds(1));
  EXPECT_EQ(0u, pool->GetTotalResourceCountForTesting());

  local_host.DidFinishImplFrame(frame_1_args);
  base::RunLoop().RunUntilIdle();
  local_host.ReleaseLayerTreeFrameSink();
}

}  // namespace
}  // namespace cc::cobalt
