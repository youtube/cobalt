// Copyright 2018 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "components/viz/service/display_embedder/skia_output_surface_impl.h"

#include <memory>
#include <utility>

#include "base/functional/bind.h"
#include "base/functional/callback_forward.h"
#include "base/functional/callback_helpers.h"
#include "base/run_loop.h"
#include "build/build_config.h"
#include "cc/test/fake_output_surface_client.h"
#include "cc/test/pixel_test_utils.h"
#include "components/viz/common/display/renderer_settings.h"
#include "components/viz/common/frame_sinks/copy_output_request.h"
#include "components/viz/common/frame_sinks/copy_output_result.h"
#include "components/viz/common/frame_sinks/copy_output_util.h"
#include "components/viz/service/display/output_surface_frame.h"
#include "components/viz/service/display_embedder/skia_output_surface_dependency_impl.h"
#include "components/viz/service/gl/gpu_service_impl.h"
#include "components/viz/test/test_gpu_service_holder.h"
#include "gpu/command_buffer/service/service_utils.h"
#include "testing/gmock/include/gmock/gmock.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "ui/gfx/geometry/skia_conversions.h"
#include "ui/gfx/gpu_fence_handle.h"
#include "ui/gl/gl_implementation.h"

#if BUILDFLAG(IS_COBALT)
#include <atomic>

#include "base/threading/platform_thread.h"
#include "cc/paint/cobalt_in_process_image_registry.h"
#include "cc/paint/display_item_list.h"
#include "cc/paint/paint_image_builder.h"
#include "cc/paint/paint_image_generator.h"
#include "cc/paint/paint_op_buffer.h"
#include "components/viz/common/quads/cobalt_direct_picture_payload.h"
#include "components/viz/common/quads/cobalt_direct_picture_renderer.h"
#include "components/viz/common/quads/picture_draw_quad.h"
#include "components/viz/common/quads/shared_quad_state.h"
#include "gpu/command_buffer/service/shared_context_state.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "third_party/skia/include/core/SkImage.h"
#include "third_party/skia/include/core/SkPixmap.h"
#include "third_party/skia/include/gpu/ganesh/GrDirectContext.h"
#include "third_party/skia/include/gpu/ganesh/SkImageGanesh.h"
#include "ui/gl/gl_context.h"
#endif

namespace viz {
namespace {

constexpr gfx::Rect kSurfaceRect(0, 0, 100, 100);
constexpr SkColor4f kOutputColor = SkColors::kRed;

}  // namespace

class SkiaOutputSurfaceImplTest : public testing::Test {
 public:
  SkiaOutputSurfaceImplTest();
  ~SkiaOutputSurfaceImplTest() override;

  GpuServiceImpl* GetGpuService() {
    return TestGpuServiceHolder::GetInstance()->gpu_service();
  }

  void SetUpSkiaOutputSurfaceImpl();

  // Paints and submits root RenderPass with a solid color rect of |size|.
  gpu::SyncToken PaintRootRenderPass(
      const gfx::Rect& output_rect,
      base::OnceClosure closure,
      base::OnceCallback<void(gfx::GpuFenceHandle)> return_release_fence);

  void CheckSyncTokenOnGpuThread(const gpu::SyncToken& sync_token);
  void CopyRequestCallbackOnGpuThread(const gfx::Rect& output_rect,
                                      const gfx::ColorSpace& color_space,
                                      std::unique_ptr<CopyOutputResult> result);
  void BlockMainThread();
  void UnblockMainThread();

 protected:
  DebugRendererSettings debug_settings_;
  gl::DisableNullDrawGLBindings enable_pixel_output_;
  std::unique_ptr<DisplayCompositorMemoryAndTaskController> display_controller_;
  std::unique_ptr<SkiaOutputSurface> output_surface_;
  cc::FakeOutputSurfaceClient output_surface_client_;
  base::WaitableEvent wait_;
};

SkiaOutputSurfaceImplTest::SkiaOutputSurfaceImplTest()
    : wait_(base::WaitableEvent::ResetPolicy::AUTOMATIC,
            base::WaitableEvent::InitialState::NOT_SIGNALED) {
  SetUpSkiaOutputSurfaceImpl();
}

SkiaOutputSurfaceImplTest::~SkiaOutputSurfaceImplTest() {
  output_surface_.reset();
}

void SkiaOutputSurfaceImplTest::SetUpSkiaOutputSurfaceImpl() {
  auto skia_deps = std::make_unique<SkiaOutputSurfaceDependencyImpl>(
      GetGpuService(), gpu::kNullSurfaceHandle);
  display_controller_ =
      std::make_unique<DisplayCompositorMemoryAndTaskController>(
          std::move(skia_deps));
  output_surface_ = SkiaOutputSurfaceImpl::Create(
      display_controller_.get(), RendererSettings(), &debug_settings_);
  output_surface_->BindToClient(&output_surface_client_);
}

gpu::SyncToken SkiaOutputSurfaceImplTest::PaintRootRenderPass(
    const gfx::Rect& output_rect,
    base::OnceClosure closure,
    base::OnceCallback<void(gfx::GpuFenceHandle)> return_release_fence) {
  SkPaint paint;
  paint.setColor(kOutputColor);
  SkCanvas* root_canvas = output_surface_->BeginPaintCurrentFrame();
  root_canvas->drawRect(gfx::RectToSkRect(output_rect), paint);
  output_surface_->EndPaint(std::move(closure), std::move(return_release_fence),
                            output_rect,
                            /*is_overlay=*/false);
  return output_surface_->Flush();
}

void SkiaOutputSurfaceImplTest::BlockMainThread() {
  wait_.Wait();
}

void SkiaOutputSurfaceImplTest::UnblockMainThread() {
  DCHECK(!wait_.IsSignaled());
  wait_.Signal();
}

void SkiaOutputSurfaceImplTest::CheckSyncTokenOnGpuThread(
    const gpu::SyncToken& sync_token) {
  EXPECT_TRUE(
      GetGpuService()->sync_point_manager()->IsSyncTokenReleased(sync_token));
  UnblockMainThread();
}

void SkiaOutputSurfaceImplTest::CopyRequestCallbackOnGpuThread(
    const gfx::Rect& output_rect,
    const gfx::ColorSpace& color_space,
    std::unique_ptr<CopyOutputResult> result) {
  auto scoped_bitmap = result->ScopedAccessSkBitmap();
  auto result_bitmap = scoped_bitmap.bitmap();
  EXPECT_EQ(result_bitmap.width(), output_rect.width());
  EXPECT_EQ(result_bitmap.height(), output_rect.height());

  SkBitmap expected;
  expected.allocPixels(SkImageInfo::MakeN32Premul(
      output_rect.width(), output_rect.height(), color_space.ToSkColorSpace()));
  expected.eraseColor(kOutputColor);

  EXPECT_TRUE(
      cc::MatchesBitmap(result_bitmap, expected, cc::ExactPixelComparator()));

  UnblockMainThread();
}

// TODO(crbug.com/40922049): Re-enable this test
#if defined(MEMORY_SANITIZER)
#define MAYBE_EndPaint DISABLED_EndPaint
#else
#define MAYBE_EndPaint EndPaint
#endif
TEST_F(SkiaOutputSurfaceImplTest, MAYBE_EndPaint) {
  OutputSurface::ReshapeParams reshape_params;
  reshape_params.size = kSurfaceRect.size();
  output_surface_->Reshape(reshape_params);
  constexpr gfx::Rect output_rect(0, 0, 10, 10);

  bool on_finished_called = false;
  base::OnceClosure on_finished =
      base::BindOnce([](bool* result) { *result = true; }, &on_finished_called);
  base::OnceCallback<void(gfx::GpuFenceHandle)> return_release_fence_cb;

  gpu::SyncToken sync_token = PaintRootRenderPass(
      output_rect, std::move(on_finished), std::move(return_release_fence_cb));
  EXPECT_TRUE(sync_token.HasData());

  // Copy the output
  const gfx::ColorSpace color_space = gfx::ColorSpace::CreateSRGB();
  auto request = std::make_unique<CopyOutputRequest>(
      CopyOutputRequest::ResultFormat::RGBA,
      CopyOutputRequest::ResultDestination::kSystemMemory,
      base::BindOnce(&SkiaOutputSurfaceImplTest::CopyRequestCallbackOnGpuThread,
                     base::Unretained(this), output_rect, color_space));
  request->set_result_task_runner(
      TestGpuServiceHolder::GetInstance()->gpu_main_thread_task_runner());
  copy_output::RenderPassGeometry geometry;
  geometry.result_bounds = output_rect;
  geometry.result_selection = output_rect;
  geometry.sampling_bounds = output_rect;
  geometry.readback_offset = gfx::Vector2d(0, 0);

  output_surface_->CopyOutput(geometry, color_space, std::move(request),
                              gpu::Mailbox());
  output_surface_->SwapBuffersSkipped(kSurfaceRect);
  output_surface_->Flush();
  BlockMainThread();

  // EndPaint draw is deferred until CopyOutput.
  base::OnceClosure closure =
      base::BindOnce(&SkiaOutputSurfaceImplTest::CheckSyncTokenOnGpuThread,
                     base::Unretained(this), sync_token);

  output_surface_->ScheduleGpuTaskForTesting(std::move(closure), {sync_token});
  BlockMainThread();

  // Let the cb to come back.
  base::RunLoop().RunUntilIdle();

  EXPECT_TRUE(on_finished_called);
}

// TODO(crbug.com/40922049): Re-enable this test
#if defined(MEMORY_SANITIZER)
#define MAYBE_EndPaintReleaseFence DISABLED_EndPaintReleaseFence
#else
#define MAYBE_EndPaintReleaseFence EndPaintReleaseFence
#endif
TEST_F(SkiaOutputSurfaceImplTest, MAYBE_EndPaintReleaseFence) {
  // Skip test for Skia Graphite
  gpu::GrContextType gr_context_type =
      GetGpuService()->gpu_preferences().gr_context_type;
  if (gr_context_type == gpu::GrContextType::kGraphiteDawn ||
      gr_context_type == gpu::GrContextType::kGraphiteMetal) {
    GTEST_SKIP();
  }
  OutputSurface::ReshapeParams reshape_params;
  reshape_params.size = kSurfaceRect.size();
  output_surface_->Reshape(reshape_params);
  constexpr gfx::Rect output_rect(0, 0, 10, 10);

  bool on_finished_called = false;
  base::OnceClosure on_finished =
      base::BindOnce([](bool* result) { *result = true; }, &on_finished_called);
  base::OnceCallback<void(gfx::GpuFenceHandle)> return_release_fence_cb;

  bool on_return_release_fence_called = false;
  // This callback is unsupported when using Metal.
  return_release_fence_cb = base::BindOnce(
      [](bool* result, gfx::GpuFenceHandle handle) { *result = true; },
      &on_return_release_fence_called);

  gpu::SyncToken sync_token = PaintRootRenderPass(
      output_rect, std::move(on_finished), std::move(return_release_fence_cb));
  EXPECT_TRUE(sync_token.HasData());

  // Copy the output
  const gfx::ColorSpace color_space = gfx::ColorSpace::CreateSRGB();
  auto request = std::make_unique<CopyOutputRequest>(
      CopyOutputRequest::ResultFormat::RGBA,
      CopyOutputRequest::ResultDestination::kSystemMemory,
      base::BindOnce(&SkiaOutputSurfaceImplTest::CopyRequestCallbackOnGpuThread,
                     base::Unretained(this), output_rect, color_space));
  request->set_result_task_runner(
      TestGpuServiceHolder::GetInstance()->gpu_main_thread_task_runner());
  copy_output::RenderPassGeometry geometry;
  geometry.result_bounds = output_rect;
  geometry.result_selection = output_rect;
  geometry.sampling_bounds = output_rect;
  geometry.readback_offset = gfx::Vector2d(0, 0);

  output_surface_->CopyOutput(geometry, color_space, std::move(request),
                              gpu::Mailbox());
  output_surface_->SwapBuffersSkipped(kSurfaceRect);
  output_surface_->Flush();
  BlockMainThread();

  // EndPaint draw is deferred until CopyOutput.
  base::OnceClosure closure =
      base::BindOnce(&SkiaOutputSurfaceImplTest::CheckSyncTokenOnGpuThread,
                     base::Unretained(this), sync_token);

  output_surface_->ScheduleGpuTaskForTesting(std::move(closure), {sync_token});
  BlockMainThread();

  // Let the cb to come back.
  base::RunLoop().RunUntilIdle();

  EXPECT_TRUE(on_finished_called);
  EXPECT_TRUE(on_return_release_fence_called);
}

// Draws two frames and calls Reshape() between the two frames changing the
// color space. Verifies draw after color space change is successful.
TEST_F(SkiaOutputSurfaceImplTest, SupportsColorSpaceChange) {
  for (auto& color_space : {gfx::ColorSpace(), gfx::ColorSpace::CreateSRGB()}) {
    OutputSurface::ReshapeParams reshape_params;
    reshape_params.size = kSurfaceRect.size();
    reshape_params.color_space = color_space;
    output_surface_->Reshape(reshape_params);

    // Draw something, it's not important what.
    base::RunLoop run_loop;
    base::OnceCallback<void(gfx::GpuFenceHandle)> return_release_fence_cb;
    PaintRootRenderPass(kSurfaceRect, run_loop.QuitClosure(),
                        std::move(return_release_fence_cb));

    OutputSurfaceFrame frame;
    frame.size = kSurfaceRect.size();
    output_surface_->SwapBuffers(std::move(frame));
    output_surface_->Flush();

    // TODO(crbug.com/40279197): We should not need to poll in this test.
    while (!run_loop.AnyQuitCalled()) {
      run_loop.RunUntilIdle();
      output_surface_->CheckAsyncWorkCompletionForTesting();
    }
  }
}

// TODO(crbug.com/40922049): Re-enable this test
#if defined(MEMORY_SANITIZER)
#define MAYBE_CopyOutputBitmapSupportedColorSpace \
  DISABLED_CopyOutputBitmapSupportedColorSpace
#else
#define MAYBE_CopyOutputBitmapSupportedColorSpace \
  CopyOutputBitmapSupportedColorSpace
#endif
// Tests that the destination color space is preserved across a CopyOutput for
// ColorSpaces supported by SkColorSpace.
TEST_F(SkiaOutputSurfaceImplTest, MAYBE_CopyOutputBitmapSupportedColorSpace) {
  OutputSurface::ReshapeParams reshape_params;
  reshape_params.size = kSurfaceRect.size();
  output_surface_->Reshape(reshape_params);

  constexpr gfx::Rect output_rect(0, 0, 10, 10);
  const gfx::ColorSpace color_space = gfx::ColorSpace(
      gfx::ColorSpace::PrimaryID::BT709, gfx::ColorSpace::TransferID::LINEAR);
  base::RunLoop run_loop;
  std::unique_ptr<CopyOutputResult> result;
  auto request = std::make_unique<CopyOutputRequest>(
      CopyOutputRequest::ResultFormat::RGBA,
      CopyOutputRequest::ResultDestination::kSystemMemory,
      base::BindOnce(
          [](std::unique_ptr<CopyOutputResult>* result_out,
             base::OnceClosure quit_closure,
             std::unique_ptr<CopyOutputResult> tmp_result) {
            *result_out = std::move(tmp_result);
            std::move(quit_closure).Run();
          },
          &result, run_loop.QuitClosure()));
  request->set_result_task_runner(
      TestGpuServiceHolder::GetInstance()->gpu_main_thread_task_runner());
  copy_output::RenderPassGeometry geometry;
  geometry.result_bounds = output_rect;
  geometry.result_selection = output_rect;
  geometry.sampling_bounds = output_rect;
  geometry.readback_offset = gfx::Vector2d(0, 0);

  base::OnceCallback<void(gfx::GpuFenceHandle)> return_release_fence_cb;
  PaintRootRenderPass(kSurfaceRect, base::DoNothing(),
                      std::move(return_release_fence_cb));
  output_surface_->CopyOutput(geometry, color_space, std::move(request),
                              gpu::Mailbox());
  output_surface_->SwapBuffersSkipped(kSurfaceRect);
  output_surface_->Flush();
  run_loop.Run();

  EXPECT_EQ(color_space, result->GetRGBAColorSpace());
}

// Tests that copying from a source with a color space that can't be converted
// to a SkColorSpace will fallback to a transform to sRGB.
TEST_F(SkiaOutputSurfaceImplTest, CopyOutputBitmapUnsupportedColorSpace) {
  OutputSurface::ReshapeParams reshape_params;
  reshape_params.size = kSurfaceRect.size();
  output_surface_->Reshape(reshape_params);

  constexpr gfx::Rect output_rect(0, 0, 10, 10);
  const gfx::ColorSpace color_space =
      gfx::ColorSpace(gfx::ColorSpace::PrimaryID::BT2020,
                      gfx::ColorSpace::TransferID::LOG_SQRT);
  base::RunLoop run_loop;
  std::unique_ptr<CopyOutputResult> result;
  auto request = std::make_unique<CopyOutputRequest>(
      CopyOutputRequest::ResultFormat::RGBA,
      CopyOutputRequest::ResultDestination::kSystemMemory,
      base::BindOnce(
          [](std::unique_ptr<CopyOutputResult>* result_out,
             base::OnceClosure quit_closure,
             std::unique_ptr<CopyOutputResult> tmp_result) {
            *result_out = std::move(tmp_result);
            std::move(quit_closure).Run();
          },
          &result, run_loop.QuitClosure()));
  request->set_result_task_runner(
      TestGpuServiceHolder::GetInstance()->gpu_main_thread_task_runner());
  copy_output::RenderPassGeometry geometry;
  geometry.result_bounds = output_rect;
  geometry.result_selection = output_rect;
  geometry.sampling_bounds = output_rect;
  geometry.readback_offset = gfx::Vector2d(0, 0);

  base::OnceCallback<void(gfx::GpuFenceHandle)> return_release_fence_cb;
  PaintRootRenderPass(kSurfaceRect, base::DoNothing(),
                      std::move(return_release_fence_cb));
  output_surface_->CopyOutput(geometry, color_space, std::move(request),
                              gpu::Mailbox());
  output_surface_->SwapBuffersSkipped(kSurfaceRect);
  output_surface_->Flush();
  run_loop.Run();

  EXPECT_EQ(gfx::ColorSpace::CreateSRGB(), result->GetRGBAColorSpace());
}

#if BUILDFLAG(IS_COBALT)
namespace {

// Minimal lazy PaintImageGenerator used to force DirectPictureImageProvider to
// resolve an image from CobaltInProcessImageRegistry.
class StubCobaltLazyGenerator final : public cc::PaintImageGenerator {
 public:
  explicit StubCobaltLazyGenerator(const SkImageInfo& info)
      : cc::PaintImageGenerator(info) {}

  sk_sp<SkData> GetEncodedData() const override { return nullptr; }
  bool GetPixels(SkPixmap,
                 size_t,
                 cc::PaintImage::GeneratorClientId,
                 uint32_t) override {
    return false;
  }
  bool QueryYUVA(const SkYUVAPixmapInfo::SupportedDataTypes&,
                 SkYUVAPixmapInfo*) const override {
    return false;
  }
  bool GetYUVAPlanes(const SkYUVAPixmaps&,
                     size_t,
                     uint32_t,
                     cc::PaintImage::GeneratorClientId) override {
    return false;
  }
};

// Tracks which thread dropped the final reference to a test SkImage.
struct CobaltImageReleaseTracker {
  std::atomic<base::PlatformThreadId> release_thread_id{base::kInvalidThreadId};
  base::WaitableEvent released;
  std::unique_ptr<uint32_t[]> pixels = std::make_unique<uint32_t[]>(4 * 4);
};

void OnCobaltTestImageReleased(const void* /*pixels*/, void* context) {
  auto* tracker = static_cast<CobaltImageReleaseTracker*>(context);
  tracker->release_thread_id.store(base::PlatformThread::CurrentId(),
                                   std::memory_order_release);
  tracker->released.Signal();
}

void DrawBoundCobaltPictureQuad(uint32_t entry_id,
                                SkCanvas* canvas,
                                SkiaOutputSurface* output_surface) {
  cc::PaintImage lazy_image =
      cc::PaintImageBuilder::WithDefault()
          .set_id(cc::PaintImage::GetNextId())
          .set_paint_image_generator(sk_make_sp<StubCobaltLazyGenerator>(
              SkImageInfo::MakeN32Premul(4, 4)))
          .TakePaintImage();
  auto display_list = base::MakeRefCounted<cc::DisplayItemList>();
  display_list->StartPaint();
  display_list->push<cc::DrawImageOp>(lazy_image, 0.f, 0.f);
  display_list->EndPaintOfUnpaired(gfx::Rect(0, 0, 16, 16));
  display_list->Finalize();

  auto payload = base::MakeRefCounted<CobaltDirectPictureImagePayload>();
  CobaltDirectPictureImageBinding binding;
  binding.transfer_cache_id = entry_id;
  payload->image_bindings.emplace(lazy_image.stable_id(), binding);

  SharedQuadState sqs;
  PictureDrawQuad quad;
  quad.SetNew(&sqs, gfx::Rect(0, 0, 16, 16), gfx::Rect(0, 0, 16, 16),
              /*needs_blending=*/false, gfx::RectF(0.f, 0.f, 16.f, 16.f),
              gfx::Size(16, 16), /*nearest_neighbor=*/false,
              gfx::Rect(0, 0, 16, 16), /*scale=*/1.f,
              PictureDrawQuad::ImageAnimationMap(), display_list,
              cc::ScrollOffsetMap());
  quad.direct_picture_images = payload;

  CobaltDirectPictureRetainedImages retained;
  DrawCobaltDirectPictureQuad(&quad, canvas, &retained);
  ASSERT_FALSE(retained.empty());
  output_surface->RetainCobaltDirectPictureImagesForCurrentPaint(
      std::move(retained));
}

}  // namespace

// Verifies that when a direct-mode PictureDrawQuad is recorded into a real
// GrDeferredDisplayListRecorder (including an active overdraw recorder),
// finished with EndPaint(), evicted on the GPU thread, and
// SkiaOutputSurfaceImpl is destroyed before Flush(), the final SkImage drop
// completes synchronously on the GPU thread before the destructor returns.
TEST_F(SkiaOutputSurfaceImplTest,
       CobaltDirectPictureRetainedImagesReleaseOnGpuThreadOnDestroy) {
  gpu::GrContextType gr_context_type =
      GetGpuService()->gpu_preferences().gr_context_type;
  if (gr_context_type == gpu::GrContextType::kGraphiteDawn ||
      gr_context_type == gpu::GrContextType::kGraphiteMetal) {
    GTEST_SKIP();
  }
  OutputSurface::ReshapeParams reshape_params;
  reshape_params.size = kSurfaceRect.size();
  output_surface_->Reshape(reshape_params);

  auto gpu_runner =
      TestGpuServiceHolder::GetInstance()->gpu_main_thread_task_runner();
  constexpr uint32_t kEntryId = 8001u;
  auto tracker = std::make_unique<CobaltImageReleaseTracker>();
  base::PlatformThreadId gpu_tid = base::kInvalidThreadId;
  const SkImage* raw_ptr = nullptr;
  base::WaitableEvent registered;
  gpu_runner->PostTask(
      FROM_HERE,
      base::BindOnce(
          [](uint32_t id, CobaltImageReleaseTracker* t,
             base::PlatformThreadId* out_tid, const SkImage** out_raw,
             base::WaitableEvent* done) {
            *out_tid = base::PlatformThread::CurrentId();
            SkPixmap pixmap(SkImageInfo::MakeN32Premul(4, 4), t->pixels.get(),
                            4 * 4);
            sk_sp<SkImage> img = SkImages::RasterFromPixmap(
                pixmap, &OnCobaltTestImageReleased, t);
            *out_raw = img.get();
            ASSERT_TRUE(
                cc::CobaltInProcessImageRegistry::GetInstance().Register(
                    id, std::move(img)));
            done->Signal();
          },
          kEntryId, tracker.get(), &gpu_tid, &raw_ptr, &registered));
  registered.Wait();

  debug_settings_.show_overdraw_feedback = true;
  SkCanvas* root_canvas = output_surface_->BeginPaintCurrentFrame();
  ASSERT_NE(root_canvas, nullptr);
  root_canvas = output_surface_->RecordOverdrawForCurrentPaint();
  ASSERT_NE(root_canvas, nullptr);
  ASSERT_NO_FATAL_FAILURE(
      DrawBoundCobaltPictureQuad(kEntryId, root_canvas, output_surface_.get()));
  output_surface_->EndPaint(base::DoNothing(), base::NullCallback(),
                            kSurfaceRect, /*is_overlay=*/false);

  base::WaitableEvent evicted;
  gpu_runner->PostTask(
      FROM_HERE,
      base::BindOnce(
          [](uint32_t id, const SkImage* expected, base::WaitableEvent* done) {
            cc::CobaltInProcessImageRegistry::GetInstance().Unregister(
                id, expected);
            done->Signal();
          },
          kEntryId, base::Unretained(raw_ptr), &evicted));
  evicted.Wait();
  EXPECT_FALSE(tracker->released.IsSignaled());

  // Destroying SkiaOutputSurfaceImpl before Flush() must flush the queued
  // paint/release task synchronously onto the GPU thread.
  output_surface_.reset();
  EXPECT_TRUE(tracker->released.IsSignaled());
  EXPECT_EQ(gpu_tid,
            tracker->release_thread_id.load(std::memory_order_acquire));
}

// Verifies that after EndPaint() wraps the GPU paint task with retained
// direct-picture images and the transfer-cache entry is evicted before Flush(),
// the final SkImage drop runs on the GPU thread once flushed.
TEST_F(SkiaOutputSurfaceImplTest,
       CobaltDirectPictureRetainedImagesReleaseOnGpuThreadOnEndPaint) {
  gpu::GrContextType gr_context_type =
      GetGpuService()->gpu_preferences().gr_context_type;
  if (gr_context_type == gpu::GrContextType::kGraphiteDawn ||
      gr_context_type == gpu::GrContextType::kGraphiteMetal) {
    GTEST_SKIP();
  }
  OutputSurface::ReshapeParams reshape_params;
  reshape_params.size = kSurfaceRect.size();
  output_surface_->Reshape(reshape_params);

  auto gpu_runner =
      TestGpuServiceHolder::GetInstance()->gpu_main_thread_task_runner();
  constexpr uint32_t kEntryId = 8002u;
  auto tracker = std::make_unique<CobaltImageReleaseTracker>();
  base::PlatformThreadId gpu_tid = base::kInvalidThreadId;
  const SkImage* raw_ptr = nullptr;
  base::WaitableEvent registered;
  gpu_runner->PostTask(
      FROM_HERE,
      base::BindOnce(
          [](uint32_t id, CobaltImageReleaseTracker* t,
             base::PlatformThreadId* out_tid, const SkImage** out_raw,
             base::WaitableEvent* done) {
            *out_tid = base::PlatformThread::CurrentId();
            SkPixmap pixmap(SkImageInfo::MakeN32Premul(4, 4), t->pixels.get(),
                            4 * 4);
            sk_sp<SkImage> img = SkImages::RasterFromPixmap(
                pixmap, &OnCobaltTestImageReleased, t);
            *out_raw = img.get();
            ASSERT_TRUE(
                cc::CobaltInProcessImageRegistry::GetInstance().Register(
                    id, std::move(img)));
            done->Signal();
          },
          kEntryId, tracker.get(), &gpu_tid, &raw_ptr, &registered));
  registered.Wait();

  SkCanvas* root_canvas = output_surface_->BeginPaintCurrentFrame();
  ASSERT_NE(root_canvas, nullptr);
  ASSERT_NO_FATAL_FAILURE(
      DrawBoundCobaltPictureQuad(kEntryId, root_canvas, output_surface_.get()));
  output_surface_->EndPaint(base::DoNothing(), base::NullCallback(),
                            kSurfaceRect, /*is_overlay=*/false);

  base::WaitableEvent evicted;
  gpu_runner->PostTask(
      FROM_HERE,
      base::BindOnce(
          [](uint32_t id, const SkImage* expected, base::WaitableEvent* done) {
            cc::CobaltInProcessImageRegistry::GetInstance().Unregister(
                id, expected);
            done->Signal();
          },
          kEntryId, base::Unretained(raw_ptr), &evicted));
  evicted.Wait();
  EXPECT_FALSE(tracker->released.IsSignaled());

  output_surface_->SwapBuffersSkipped(kSurfaceRect);
  output_surface_->Flush();
  tracker->released.Wait();
  EXPECT_EQ(gpu_tid,
            tracker->release_thread_id.load(std::memory_order_acquire));
}

// Verifies that when an evicted texture-backed Ganesh SkImage is dropped on the
// Viz thread while no GL context is current on the GPU main thread,
// CobaltInProcessImageRegistry invokes the registered MakeCurrentCallback on
// the GPU thread before releasing the texture.
TEST_F(SkiaOutputSurfaceImplTest,
       CobaltDirectPictureMakeCurrentCallbackRunsOnEvictedTextureRelease) {
  auto gpu_runner =
      TestGpuServiceHolder::GetInstance()->gpu_main_thread_task_runner();
  constexpr uint32_t kEntryId = 8003u;
  std::atomic<int> make_current_calls{0};
  std::atomic<base::PlatformThreadId> make_current_tid{base::kInvalidThreadId};
  base::PlatformThreadId gpu_tid = base::kInvalidThreadId;
  bool created_texture = false;
  const SkImage* raw_ptr = nullptr;
  base::WaitableEvent registered;
  gpu_runner->PostTask(
      FROM_HERE,
      base::BindOnce(
          [](GpuServiceImpl* gpu_service, uint32_t id, std::atomic<int>* calls,
             std::atomic<base::PlatformThreadId>* out_cb_tid,
             base::PlatformThreadId* out_gpu_tid, bool* out_created,
             const SkImage** out_raw, base::WaitableEvent* done) {
            *out_gpu_tid = base::PlatformThread::CurrentId();
            auto context_state = gpu_service->GetContextState();
            if (context_state && context_state->gr_context() &&
                context_state->IsUsingGL() &&
                context_state->MakeCurrent(nullptr)) {
              SkBitmap bitmap;
              bitmap.allocN32Pixels(4, 4);
              bitmap.eraseColor(SK_ColorGREEN);
              sk_sp<SkImage> tex_image = SkImages::TextureFromImage(
                  context_state->gr_context(),
                  SkImages::RasterFromBitmap(bitmap).get(),
                  skgpu::Mipmapped::kNo, skgpu::Budgeted::kNo);
              if (tex_image && tex_image->isTextureBacked()) {
                *out_raw = tex_image.get();
                auto make_current_cb = base::BindRepeating(
                    [](scoped_refptr<gpu::SharedContextState> state,
                       std::atomic<int>* call_count,
                       std::atomic<base::PlatformThreadId>* cb_tid) {
                      call_count->fetch_add(1, std::memory_order_relaxed);
                      cb_tid->store(base::PlatformThread::CurrentId(),
                                    std::memory_order_release);
                      return state->IsCurrent(nullptr) ||
                             state->context_lost() ||
                             state->MakeCurrent(nullptr);
                    },
                    context_state, base::Unretained(calls),
                    base::Unretained(out_cb_tid));
                *out_created =
                    cc::CobaltInProcessImageRegistry::GetInstance().Register(
                        id, std::move(tex_image), std::move(make_current_cb));
              }
            }
            done->Signal();
          },
          base::Unretained(GetGpuService()), kEntryId, &make_current_calls,
          &make_current_tid, &gpu_tid, &created_texture, &raw_ptr,
          &registered));
  registered.Wait();
  if (!created_texture) {
    GTEST_SKIP() << "Test GPU service does not expose a Ganesh GL context.";
  }

  auto scoped =
      cc::CobaltInProcessImageRegistry::GetInstance().Acquire(kEntryId);
  ASSERT_TRUE(scoped);

  base::WaitableEvent evicted;
  gpu_runner->PostTask(
      FROM_HERE,
      base::BindOnce(
          [](GpuServiceImpl* gpu_service, uint32_t id, const SkImage* expected,
             base::WaitableEvent* done) {
            cc::CobaltInProcessImageRegistry::GetInstance().Unregister(
                id, expected);
            auto context_state = gpu_service->GetContextState();
            if (context_state && context_state->context()) {
              context_state->ReleaseCurrent(nullptr);
            }
            done->Signal();
          },
          base::Unretained(GetGpuService()), kEntryId,
          base::Unretained(raw_ptr), &evicted));
  evicted.Wait();

  const int calls_before_drop =
      make_current_calls.load(std::memory_order_acquire);
  scoped.Reset();

  base::WaitableEvent flushed;
  gpu_runner->PostTask(FROM_HERE, base::BindOnce(&base::WaitableEvent::Signal,
                                                 base::Unretained(&flushed)));
  flushed.Wait();

  EXPECT_GT(make_current_calls.load(std::memory_order_acquire),
            calls_before_drop);
  EXPECT_EQ(gpu_tid, make_current_tid.load(std::memory_order_acquire));
}
#endif  // BUILDFLAG(IS_COBALT)

}  // namespace viz
