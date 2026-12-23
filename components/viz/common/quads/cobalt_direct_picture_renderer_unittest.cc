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

#include "components/viz/common/quads/cobalt_direct_picture_renderer.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <utility>

#include "base/functional/bind.h"
#include "base/memory/scoped_refptr.h"
#include "base/synchronization/waitable_event.h"
#include "base/test/metrics/histogram_tester.h"
#include "base/threading/platform_thread.h"
#include "base/threading/thread.h"
#include "cc/paint/cobalt_in_process_image_registry.h"
#include "cc/paint/display_item_list.h"
#include "cc/paint/paint_flags.h"
#include "cc/paint/paint_image.h"
#include "cc/paint/paint_image_builder.h"
#include "cc/paint/paint_image_generator.h"
#include "cc/paint/paint_op_buffer.h"
#include "cc/paint/paint_shader.h"
#include "cc/paint/scroll_offset_map.h"
#include "components/viz/common/quads/cobalt_direct_picture_payload.h"
#include "components/viz/common/quads/picture_draw_quad.h"
#include "components/viz/common/quads/shared_quad_state.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "third_party/skia/include/core/SkCanvas.h"
#include "third_party/skia/include/core/SkImage.h"
#include "third_party/skia/include/core/SkImageInfo.h"
#include "third_party/skia/include/core/SkMatrix.h"
#include "third_party/skia/include/core/SkPixmap.h"
#include "third_party/skia/include/core/SkRect.h"
#include "third_party/skia/include/core/SkSize.h"
#include "third_party/skia/include/core/SkTileMode.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/geometry/rect_f.h"
#include "ui/gfx/geometry/size.h"

namespace viz {
namespace {

class StubLazyPaintImageGenerator : public cc::PaintImageGenerator {
 public:
  explicit StubLazyPaintImageGenerator(const SkImageInfo& info)
      : cc::PaintImageGenerator(info) {}

  sk_sp<SkData> GetEncodedData() const override { return nullptr; }
  bool GetPixels(SkPixmap dst_pixmap,
                 size_t frame_index,
                 cc::PaintImage::GeneratorClientId client_id,
                 uint32_t lazy_pixel_ref) override {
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

struct ReleaseTracker {
  std::atomic<base::PlatformThreadId> release_thread_id{base::kInvalidThreadId};
  base::WaitableEvent released_event;
  std::unique_ptr<uint32_t[]> pixels;
};

void TrackSkImageRelease(const void* /*pixels*/, void* context) {
  auto* tracker = static_cast<ReleaseTracker*>(context);
  tracker->release_thread_id.store(base::PlatformThread::CurrentId(),
                                   std::memory_order_release);
  tracker->released_event.Signal();
}

// Intercepts SkCanvas::onDrawRect to evict the registered GPU image while
// DisplayItemList::Raster() is still in flight, exercising the PaintShader
// early-ScopedResult-drop thread-safety boundary.
class EvictingTestCanvas : public SkCanvas {
 public:
  EvictingTestCanvas(int width, int height, base::OnceClosure on_draw_rect)
      : SkCanvas(width, height), on_draw_rect_(std::move(on_draw_rect)) {}

  bool saw_draw_rect() const { return saw_draw_rect_; }

 protected:
  void onDrawRect(const SkRect& rect, const SkPaint& paint) override {
    saw_draw_rect_ = true;
    if (on_draw_rect_) {
      std::move(on_draw_rect_).Run();
    }
    SkCanvas::onDrawRect(rect, paint);
  }

 private:
  base::OnceClosure on_draw_rect_;
  bool saw_draw_rect_ = false;
};

// Verifies that when a static TV shelf draws a CSS background-image via
// PaintShader and the backing GPU transfer-cache entry is evicted concurrently
// during DisplayItemList::Raster(), DirectPictureImageProvider retains its
// ScopedInProcessImage until Raster() finishes so the final SkImage drop is
// always bounced back to the GPU thread instead of running on the Viz thread.
TEST(CobaltDirectPictureRendererTest,
     PaintShaderConcurrentEvictionReleasesImageOnGpuThread) {
  base::Thread gpu_thread("TestGpuThread");
  ASSERT_TRUE(gpu_thread.Start());

  constexpr uint32_t kEntryId = 7001u;
  auto tracker = std::make_unique<ReleaseTracker>();
  tracker->pixels = std::make_unique<uint32_t[]>(4 * 4);
  for (int i = 0; i < 16; ++i) {
    tracker->pixels[i] = 0xFF00AAFFu;
  }

  base::PlatformThreadId gpu_thread_id = base::kInvalidThreadId;
  const SkImage* registered_raw_ptr = nullptr;
  base::WaitableEvent registered_event;
  gpu_thread.task_runner()->PostTask(
      FROM_HERE,
      base::BindOnce(
          [](uint32_t entry_id, ReleaseTracker* tracker_ptr,
             base::PlatformThreadId* out_gpu_tid, const SkImage** out_raw_ptr,
             base::WaitableEvent* done) {
            *out_gpu_tid = base::PlatformThread::CurrentId();
            SkImageInfo info = SkImageInfo::MakeN32Premul(4, 4);
            SkPixmap pixmap(info, tracker_ptr->pixels.get(), 4 * 4);
            sk_sp<SkImage> image = SkImages::RasterFromPixmap(
                pixmap, &TrackSkImageRelease, tracker_ptr);
            *out_raw_ptr = image.get();
            cc::CobaltInProcessImageRegistry::GetInstance().Register(
                entry_id, std::move(image));
            done->Signal();
          },
          kEntryId, tracker.get(), &gpu_thread_id, &registered_raw_ptr,
          &registered_event));
  registered_event.Wait();
  ASSERT_NE(gpu_thread_id, base::PlatformThread::CurrentId());
  ASSERT_NE(registered_raw_ptr, nullptr);

  cc::PaintImage lazy_image =
      cc::PaintImageBuilder::WithDefault()
          .set_id(cc::PaintImage::GetNextId())
          .set_paint_image_generator(sk_make_sp<StubLazyPaintImageGenerator>(
              SkImageInfo::MakeN32Premul(4, 4)))
          .TakePaintImage();

  cc::PaintFlags flags;
  flags.setShader(cc::PaintShader::MakeImage(lazy_image, SkTileMode::kClamp,
                                             SkTileMode::kClamp, nullptr));

  auto display_list = base::MakeRefCounted<cc::DisplayItemList>();
  display_list->StartPaint();
  display_list->push<cc::DrawRectOp>(SkRect::MakeWH(16, 16), flags);
  display_list->EndPaintOfUnpaired(gfx::Rect(0, 0, 16, 16));
  display_list->Finalize();

  auto payload = base::MakeRefCounted<CobaltDirectPictureImagePayload>();
  CobaltDirectPictureImageBinding binding;
  binding.transfer_cache_id = kEntryId;
  binding.filter_quality = cc::PaintFlags::FilterQuality::kMedium;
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

  // Evict the entry synchronously on the GPU thread during onDrawRect while
  // DisplayItemList::Raster() is still active. Because PaintShader dropped its
  // ScopedResult before onDrawRect and drops its SkShader before Raster()
  // returns, only DirectPictureImageProvider::retained_images_ prevents the
  // final SkImage release from running on the Viz (test main) thread.
  EvictingTestCanvas canvas(
      16, 16,
      base::BindOnce(
          [](scoped_refptr<base::SingleThreadTaskRunner> gpu_runner,
             uint32_t entry_id, const SkImage* raw_ptr) {
            base::WaitableEvent evicted;
            gpu_runner->PostTask(
                FROM_HERE, base::BindOnce(
                               [](uint32_t id, const SkImage* expected,
                                  base::WaitableEvent* done) {
                                 cc::CobaltInProcessImageRegistry::GetInstance()
                                     .Unregister(id, expected);
                                 done->Signal();
                               },
                               entry_id, base::Unretained(raw_ptr), &evicted));
            evicted.Wait();
          },
          gpu_thread.task_runner(), kEntryId,
          base::Unretained(registered_raw_ptr)));

  DrawCobaltDirectPictureQuad(&quad, &canvas);
  EXPECT_TRUE(canvas.saw_draw_rect());

  tracker->released_event.Wait();
  EXPECT_EQ(gpu_thread_id,
            tracker->release_thread_id.load(std::memory_order_acquire));
  gpu_thread.Stop();
}

// Verifies that images marked in
// CobaltDirectPictureImagePayload::skipped_images (for example checkered CSS
// thumbnails awaiting async decode) are skipped during direct replay instead of
// falling back to software rasterization.
TEST(CobaltDirectPictureRendererTest, SkippedImagesAreNotDrawn) {
  SkBitmap bitmap;
  bitmap.allocN32Pixels(4, 4);
  bitmap.eraseColor(SK_ColorRED);
  sk_sp<SkImage> sw_image = SkImages::RasterFromBitmap(bitmap);

  cc::PaintImage paint_image =
      cc::PaintImageBuilder::WithDefault()
          .set_id(cc::PaintImage::GetNextId())
          .set_image(sw_image, cc::PaintImage::GetNextContentId())
          .TakePaintImage();

  auto display_list = base::MakeRefCounted<cc::DisplayItemList>();
  display_list->StartPaint();
  display_list->push<cc::DrawImageOp>(paint_image, 0.f, 0.f);
  display_list->EndPaintOfUnpaired(gfx::Rect(0, 0, 4, 4));
  display_list->Finalize();

  auto payload = base::MakeRefCounted<CobaltDirectPictureImagePayload>();
  payload->skipped_images.insert(paint_image.stable_id());

  SharedQuadState sqs;
  PictureDrawQuad quad;
  quad.SetNew(&sqs, gfx::Rect(0, 0, 4, 4), gfx::Rect(0, 0, 4, 4),
              /*needs_blending=*/false, gfx::RectF(0.f, 0.f, 4.f, 4.f),
              gfx::Size(4, 4), /*nearest_neighbor=*/false,
              gfx::Rect(0, 0, 4, 4), /*scale=*/1.f,
              PictureDrawQuad::ImageAnimationMap(), display_list,
              cc::ScrollOffsetMap());
  quad.direct_picture_images = payload;

  SkBitmap output;
  output.allocN32Pixels(4, 4);
  output.eraseColor(SK_ColorBLUE);
  SkCanvas canvas(output);

  DrawCobaltDirectPictureQuad(&quad, &canvas);
  EXPECT_EQ(SK_ColorBLUE, output.getColor(2, 2));
}

// Covers the user journey where Viz records a direct-mode PictureDrawQuad into
// a deferred display list on the Viz compositor thread, ServiceTransferCache
// concurrently evicts the backing GPU image, and the deferred display list is
// dropped on the Viz thread before playback (for example during Reshape or
// surface teardown). Passing CobaltDirectPictureRetainedImages keeps the image
// alive past the deferred display list drop so final release always executes on
// the GPU thread.
TEST(CobaltDirectPictureRendererTest,
     RetainedImagesOutliveDeferredCanvasDropAndReleaseOnGpuThread) {
  base::Thread gpu_thread("TestGpuThread");
  ASSERT_TRUE(gpu_thread.Start());

  constexpr uint32_t kEntryId = 7002u;
  auto tracker = std::make_unique<ReleaseTracker>();
  tracker->pixels = std::make_unique<uint32_t[]>(4 * 4);
  for (int i = 0; i < 16; ++i) {
    tracker->pixels[i] = 0xFF11CC88u;
  }

  base::PlatformThreadId gpu_thread_id = base::kInvalidThreadId;
  const SkImage* registered_raw_ptr = nullptr;
  base::WaitableEvent registered_event;
  gpu_thread.task_runner()->PostTask(
      FROM_HERE,
      base::BindOnce(
          [](uint32_t entry_id, ReleaseTracker* tracker_ptr,
             base::PlatformThreadId* out_gpu_tid, const SkImage** out_raw_ptr,
             base::WaitableEvent* done) {
            *out_gpu_tid = base::PlatformThread::CurrentId();
            SkImageInfo info = SkImageInfo::MakeN32Premul(4, 4);
            SkPixmap pixmap(info, tracker_ptr->pixels.get(), 4 * 4);
            sk_sp<SkImage> image = SkImages::RasterFromPixmap(
                pixmap, &TrackSkImageRelease, tracker_ptr);
            *out_raw_ptr = image.get();
            cc::CobaltInProcessImageRegistry::GetInstance().Register(
                entry_id, std::move(image));
            done->Signal();
          },
          kEntryId, tracker.get(), &gpu_thread_id, &registered_raw_ptr,
          &registered_event));
  registered_event.Wait();
  ASSERT_NE(gpu_thread_id, base::PlatformThread::CurrentId());

  class RecordingTestCanvas : public SkCanvas {
   public:
    RecordingTestCanvas() : SkCanvas(16, 16) {}
    const sk_sp<const SkImage>& recorded_image() const {
      return recorded_image_;
    }

   protected:
    void onDrawImage2(const SkImage* image,
                      SkScalar,
                      SkScalar,
                      const SkSamplingOptions&,
                      const SkPaint*) override {
      recorded_image_ = sk_ref_sp(image);
    }
    void onDrawImageRect2(const SkImage* image,
                          const SkRect&,
                          const SkRect&,
                          const SkSamplingOptions&,
                          const SkPaint*,
                          SrcRectConstraint) override {
      recorded_image_ = sk_ref_sp(image);
    }

   private:
    sk_sp<const SkImage> recorded_image_;
  };

  cc::PaintImage lazy_image =
      cc::PaintImageBuilder::WithDefault()
          .set_id(cc::PaintImage::GetNextId())
          .set_paint_image_generator(sk_make_sp<StubLazyPaintImageGenerator>(
              SkImageInfo::MakeN32Premul(4, 4)))
          .TakePaintImage();

  auto display_list = base::MakeRefCounted<cc::DisplayItemList>();
  display_list->StartPaint();
  display_list->push<cc::DrawImageOp>(lazy_image, 0.f, 0.f);
  display_list->EndPaintOfUnpaired(gfx::Rect(0, 0, 16, 16));
  display_list->Finalize();

  auto payload = base::MakeRefCounted<CobaltDirectPictureImagePayload>();
  CobaltDirectPictureImageBinding binding;
  binding.transfer_cache_id = kEntryId;
  binding.filter_quality = cc::PaintFlags::FilterQuality::kLow;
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

  CobaltDirectPictureRetainedImages retained_images;
  auto deferred_canvas = std::make_unique<RecordingTestCanvas>();
  DrawCobaltDirectPictureQuad(&quad, deferred_canvas.get(), &retained_images);
  ASSERT_FALSE(retained_images.empty());
  ASSERT_EQ(registered_raw_ptr, deferred_canvas->recorded_image().get());

  // Evict the entry from the registry on the GPU thread while the deferred
  // canvas and caller-held CobaltDirectPictureRetainedImages are both alive.
  base::WaitableEvent evicted;
  gpu_thread.task_runner()->PostTask(
      FROM_HERE,
      base::BindOnce(
          [](uint32_t id, const SkImage* expected, base::WaitableEvent* done) {
            cc::CobaltInProcessImageRegistry::GetInstance().Unregister(
                id, expected);
            done->Signal();
          },
          kEntryId, base::Unretained(registered_raw_ptr), &evicted));
  evicted.Wait();

  // Dropping the deferred canvas on the Viz (test main) thread must not drop
  // the last SkImage reference while |retained_images| is still alive.
  deferred_canvas.reset();
  EXPECT_FALSE(tracker->released_event.IsSignaled());

  // Clearing |retained_images| bounces the final SkImage drop to the GPU
  // thread.
  retained_images.Clear();
  tracker->released_event.Wait();
  EXPECT_EQ(gpu_thread_id,
            tracker->release_thread_id.load(std::memory_order_acquire));
  gpu_thread.Stop();
}

// Verifies that when a bound lazy image is resolved during direct replay,
// Cobalt.DirectPicture.ImageAcquireHit records true on hit and false when the
// binding is absent from CobaltInProcessImageRegistry (and skips drawing).
TEST(CobaltDirectPictureRendererTest, RecordsAcquireHitAndMissHistogram) {
  constexpr uint32_t kHitEntryId = 7003u;
  constexpr uint32_t kMissEntryId = 7004u;

  SkBitmap bitmap;
  bitmap.allocN32Pixels(4, 4);
  bitmap.eraseColor(SK_ColorRED);
  sk_sp<SkImage> registered_image = SkImages::RasterFromBitmap(bitmap);
  ASSERT_TRUE(cc::CobaltInProcessImageRegistry::GetInstance().Register(
      kHitEntryId, registered_image));

  auto draw_bound_lazy = [](uint32_t entry_id, SkBitmap* out_bitmap) {
    cc::PaintImage lazy_image =
        cc::PaintImageBuilder::WithDefault()
            .set_id(cc::PaintImage::GetNextId())
            .set_paint_image_generator(sk_make_sp<StubLazyPaintImageGenerator>(
                SkImageInfo::MakeN32Premul(4, 4)))
            .TakePaintImage();
    auto display_list = base::MakeRefCounted<cc::DisplayItemList>();
    display_list->StartPaint();
    display_list->push<cc::DrawImageOp>(lazy_image, 0.f, 0.f);
    display_list->EndPaintOfUnpaired(gfx::Rect(0, 0, 4, 4));
    display_list->Finalize();

    auto payload = base::MakeRefCounted<CobaltDirectPictureImagePayload>();
    CobaltDirectPictureImageBinding binding;
    binding.transfer_cache_id = entry_id;
    payload->image_bindings.emplace(lazy_image.stable_id(), binding);

    SharedQuadState sqs;
    PictureDrawQuad quad;
    quad.SetNew(&sqs, gfx::Rect(0, 0, 4, 4), gfx::Rect(0, 0, 4, 4),
                /*needs_blending=*/false, gfx::RectF(0.f, 0.f, 4.f, 4.f),
                gfx::Size(4, 4), /*nearest_neighbor=*/false,
                gfx::Rect(0, 0, 4, 4), /*scale=*/1.f,
                PictureDrawQuad::ImageAnimationMap(), display_list,
                cc::ScrollOffsetMap());
    quad.direct_picture_images = payload;

    out_bitmap->allocN32Pixels(4, 4);
    out_bitmap->eraseColor(SK_ColorBLUE);
    SkCanvas canvas(*out_bitmap);
    DrawCobaltDirectPictureQuad(&quad, &canvas);
  };

  base::HistogramTester histogram_tester;
  SkBitmap hit_output;
  draw_bound_lazy(kHitEntryId, &hit_output);
  EXPECT_EQ(SK_ColorRED, hit_output.getColor(2, 2));

  SkBitmap miss_output;
  draw_bound_lazy(kMissEntryId, &miss_output);
  EXPECT_EQ(SK_ColorBLUE, miss_output.getColor(2, 2));

  histogram_tester.ExpectBucketCount("Cobalt.DirectPicture.ImageAcquireHit",
                                     true, 1);
  histogram_tester.ExpectBucketCount("Cobalt.DirectPicture.ImageAcquireHit",
                                     false, 1);

  cc::CobaltInProcessImageRegistry::GetInstance().Unregister(
      kHitEntryId, registered_image.get());
}

}  // namespace
}  // namespace viz
