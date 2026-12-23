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

#include <iterator>
#include <utility>
#include <vector>

#include "base/check.h"
#include "base/functional/callback_helpers.h"
#include "base/memory/stack_allocated.h"
#include "base/metrics/histogram_functions.h"
#include "cc/paint/cobalt_in_process_image_registry.h"
#include "cc/paint/decoded_draw_image.h"
#include "cc/paint/display_item_list.h"
#include "cc/paint/draw_image.h"
#include "cc/paint/image_provider.h"
#include "cc/paint/paint_flags.h"
#include "cc/paint/paint_image.h"
#include "components/viz/common/quads/cobalt_direct_picture_payload.h"
#include "components/viz/common/quads/picture_draw_quad.h"
#include "third_party/skia/include/core/SkCanvas.h"
#include "third_party/skia/include/core/SkImage.h"
#include "third_party/skia/include/core/SkSize.h"
#include "third_party/skia/include/gpu/ganesh/GrRecordingContext.h"

namespace viz {
namespace {

class DirectPictureImageProvider final : public cc::ImageProvider {
  STACK_ALLOCATED();

 public:
  DirectPictureImageProvider(const CobaltDirectPictureImagePayload* payload,
                             GrRecordingContext* recording_context)
      : payload_(payload), recording_context_(recording_context) {}
  ~DirectPictureImageProvider() override = default;

  ScopedResult GetRasterContent(const cc::DrawImage& draw_image) override {
    const cc::PaintImage& paint_image = draw_image.paint_image();
    if (paint_image.IsPaintWorklet() || paint_image.IsDeferredPaintRecord()) {
      return ScopedResult();
    }
    if (payload_) {
      if (payload_->skipped_images.contains(paint_image.stable_id())) {
        return ScopedResult();
      }
      auto it = payload_->image_bindings.find(paint_image.stable_id());
      if (it != payload_->image_bindings.end()) {
        auto scoped_image =
            cc::CobaltInProcessImageRegistry::GetInstance().Acquire(
                it->second.transfer_cache_id);
        base::UmaHistogramBoolean("Cobalt.DirectPicture.ImageAcquireHit",
                                  static_cast<bool>(scoped_image));
        if (scoped_image) {
          // Sharing texture-backed SkImages registered by ServiceTransferCache
          // into the Viz DDL recorder is safe because Cobalt disables
          // AImageReader (and therefore DrDC) in
          // base/android/android_image_reader_compat.cc, and registration is
          // gated on !features::IsDrDcEnabled(), so both share a single
          // SharedContextState / GrDirectContext on the GPU main thread.
          if (recording_context_ && scoped_image.image()->isTextureBacked() &&
              !scoped_image.image()->isValid(recording_context_)) {
            DCHECK(recording_context_->abandoned());
            return ScopedResult();
          }
          cc::PaintFlags::FilterQuality quality = it->second.filter_quality;
          if (quality == cc::PaintFlags::FilterQuality::kMedium &&
              !scoped_image.image()->hasMipmaps()) {
            quality = cc::PaintFlags::FilterQuality::kLow;
          }
          sk_sp<SkImage> sk_image = scoped_image.image();
          // Retain the scoped handle for the full Raster() call so even if
          // PaintShader or ImagePaintFilter drops ScopedResult early after
          // copying the SkImage, the final unref still routes through
          // CobaltInProcessImageRegistry::ReleaseScopedRef() onto the GPU
          // thread if the entry was evicted concurrently.
          retained_images_.push_back(std::move(scoped_image));
          cc::DecodedDrawImage decoded(
              std::move(sk_image), nullptr, SkSize::Make(0, 0),
              it->second.scale_adjustment, quality, /*is_budgeted=*/true);
          return ScopedResult(std::move(decoded), base::DoNothing());
        }
      }
    }
    if (paint_image.IsLazyGenerated() || paint_image.IsTextureBacked()) {
      return ScopedResult();
    }
    // Multi-frame animated images are lazy-generated in Chromium (and bound by
    // frame ID when GPU-backed), so non-lazy software images use their default
    // SkImage and are uploaded into Viz's Ganesh resource cache on replay.
    sk_sp<SkImage> sk_image = paint_image.GetSwSkImage();
    if (!sk_image) {
      return ScopedResult();
    }
    return ScopedResult(cc::DecodedDrawImage(
        std::move(sk_image), nullptr, SkSize::Make(0, 0),
        SkSize::Make(1.f, 1.f), draw_image.filter_quality(),
        /*is_budgeted=*/true));
  }

  std::vector<cc::CobaltInProcessImageRegistry::ScopedInProcessImage>
  TakeRetainedImages() {
    return std::move(retained_images_);
  }

 private:
  const CobaltDirectPictureImagePayload* const payload_;
  GrRecordingContext* const recording_context_;
  std::vector<cc::CobaltInProcessImageRegistry::ScopedInProcessImage>
      retained_images_;
};

}  // namespace

struct CobaltDirectPictureRetainedImages::Storage {
  std::vector<cc::CobaltInProcessImageRegistry::ScopedInProcessImage> images;
};

CobaltDirectPictureRetainedImages::CobaltDirectPictureRetainedImages() =
    default;
CobaltDirectPictureRetainedImages::CobaltDirectPictureRetainedImages(
    CobaltDirectPictureRetainedImages&&) = default;
CobaltDirectPictureRetainedImages& CobaltDirectPictureRetainedImages::operator=(
    CobaltDirectPictureRetainedImages&&) = default;
CobaltDirectPictureRetainedImages::~CobaltDirectPictureRetainedImages() =
    default;

bool CobaltDirectPictureRetainedImages::empty() const {
  return !storage_ || storage_->images.empty();
}

void CobaltDirectPictureRetainedImages::Append(
    CobaltDirectPictureRetainedImages other) {
  if (other.empty()) {
    return;
  }
  if (empty()) {
    storage_ = std::move(other.storage_);
    return;
  }
  storage_->images.reserve(storage_->images.size() +
                           other.storage_->images.size());
  storage_->images.insert(
      storage_->images.end(),
      std::make_move_iterator(other.storage_->images.begin()),
      std::make_move_iterator(other.storage_->images.end()));
  other.storage_.reset();
}

void CobaltDirectPictureRetainedImages::Clear() {
  storage_.reset();
}

void DrawCobaltDirectPictureQuad(
    const PictureDrawQuad* quad,
    SkCanvas* raster_canvas,
    CobaltDirectPictureRetainedImages* out_retained_images) {
  if (!quad || !quad->display_item_list) {
    return;
  }
  DirectPictureImageProvider image_provider(
      quad->direct_picture_images.get(),
      raster_canvas ? raster_canvas->recordingContext() : nullptr);
  quad->display_item_list->Raster(raster_canvas, &image_provider,
                                  &quad->raster_inducing_scroll_offsets);
  if (out_retained_images) {
    auto retained = image_provider.TakeRetainedImages();
    if (!retained.empty()) {
      CobaltDirectPictureRetainedImages batch;
      batch.storage_ =
          std::make_unique<CobaltDirectPictureRetainedImages::Storage>();
      batch.storage_->images = std::move(retained);
      out_retained_images->Append(std::move(batch));
    }
  }
}

}  // namespace viz
