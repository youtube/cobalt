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

#include "cc/cobalt/async_checker_image_policy.h"

#include <memory>
#include <unordered_set>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/run_loop.h"
#include "base/task/single_thread_task_runner.h"
#include "cc/paint/paint_image_builder.h"
#include "cc/test/skia_common.h"
#include "cc/tiles/checker_image_tracker.h"
#include "cc/tiles/image_controller.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace cc::cobalt {
namespace {

const TargetColorParams kDefaultTargetColorParams;

class FakeAsyncImageController : public ImageController {
 public:
  FakeAsyncImageController()
      : ImageController(base::SingleThreadTaskRunner::GetCurrentDefault(),
                        nullptr,
                        base::DoNothing()) {
    SetMaxImageCacheLimitBytesForTesting(20 * 1024 * 1024);
  }
  ~FakeAsyncImageController() override { DCHECK_EQ(locked_images_.size(), 0U); }

  int num_of_locked_images() const { return locked_images_.size(); }
  const PaintImageIdFlatSet& decodes_requested() const {
    return decodes_requested_;
  }

  void set_image_evicted(PaintImage::Id id, bool evicted) {
    if (evicted) {
      evicted_images_.insert(id);
    } else {
      evicted_images_.erase(id);
    }
  }

  bool HasCachedImageForDraw(const DrawImage& image) const override {
    return !evicted_images_.contains(image.paint_image().stable_id());
  }

  void UnlockImageDecode(ImageDecodeRequestId id) override {
    DCHECK_EQ(locked_images_.count(id), 1U);
    locked_images_.erase(id);
  }

  ImageDecodeRequestId QueueImageDecode(const DrawImage& image,
                                        ImageDecodedCallback callback,
                                        bool speculative) override {
    last_id_++;
    decoded_images_.push_back(image);
    decodes_requested_.insert(image.paint_image().stable_id());
    locked_images_.insert(last_id_);

    base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(std::move(callback), last_id_,
                                  ImageDecodeResult::SUCCESS));
    return last_id_;
  }

 private:
  ImageDecodeRequestId last_id_ = 0;
  std::unordered_set<ImageDecodeRequestId> locked_images_;
  PaintImageIdFlatSet decodes_requested_;
  std::vector<DrawImage> decoded_images_;
  PaintImageIdFlatSet evicted_images_;
};

class AsyncCheckerImagePolicyTest : public testing::Test,
                                    public CheckerImageTrackerClient {
 public:
  void SetUpTracker(bool checker_images_enabled,
                    bool checker_images_without_async_hint,
                    size_t size_to_checker = 128 * 1024,
                    size_t max_concurrent_decodes =
                        CheckerImageTracker::kMaxConcurrentCobaltImageDecodes) {
    tracker_ = std::make_unique<CheckerImageTracker>(
        &image_controller_, this, checker_images_enabled, size_to_checker,
        checker_images_without_async_hint, max_concurrent_decodes);
    tracker_->SetMaxDecodePriorityAllowed(
        CheckerImageTracker::DecodeType::kPreDecode);
  }

  void TearDown() override { tracker_.reset(); }

  DrawImage MakeCssImage(int width, int height, PaintImage::DecodingMode mode) {
    auto generator = CreatePaintImageGenerator(gfx::Size(width, height));
    const PaintImage::Id id = PaintImage::GetNextId();
    tracker_->UpdateImageDecodingHints({{id, mode}});
    return DrawImage(
        PaintImageBuilder::WithDefault()
            .set_id(id)
            .set_paint_image_generator(std::move(generator))
            .set_animation_type(PaintImage::AnimationType::kStatic)
            .set_completion_state(PaintImage::CompletionState::kDone)
            .set_decoding_mode(mode)
            .TakePaintImage(),
        false, SkIRect::MakeWH(width, height), PaintFlags::FilterQuality::kLow,
        SkM44(), PaintImage::kDefaultFrameIndex, kDefaultTargetColorParams);
  }

  CheckerImageTracker::ImageDecodeQueue BuildImageDecodeQueue(
      const std::vector<DrawImage>& images,
      WhichTree tree) {
    CheckerImageTracker::ImageDecodeQueue queue;
    for (const auto& image : images) {
      if (tracker_->ShouldCheckerImage(image, tree)) {
        queue.emplace_back(image.paint_image(),
                           CheckerImageTracker::DecodeType::kRaster);
      }
    }
    return queue;
  }

  void NeedsInvalidationForCheckerImagedTiles() override {
    invalidation_request_pending_ = true;
  }

 protected:
  FakeAsyncImageController image_controller_;
  std::unique_ptr<CheckerImageTracker> tracker_;
  bool invalidation_request_pending_ = false;
};

// Verifies the default OFF-mode invariant: when
// checker_images_without_async_hint is false, CheckerImageTracker leaves its
// AsyncCheckerImagePolicy null, refuses to checker kSync CSS images, and keeps
// upstream single-outstanding-decode scheduling for kAsync images.
TEST_F(AsyncCheckerImagePolicyTest,
       DefaultOffLeavesAsyncPolicyNullAndMatchesUpstreamSingleDecode) {
  SetUpTracker(/*checker_images_enabled=*/true,
               /*checker_images_without_async_hint=*/false,
               /*size_to_checker=*/128 * 1024,
               /*max_concurrent_decodes=*/4u);
  EXPECT_EQ(nullptr, tracker_->async_policy_for_testing());
  EXPECT_EQ(1u, tracker_->max_concurrent_image_decodes_for_testing());

  DrawImage sync_css_thumb =
      MakeCssImage(640, 360, PaintImage::DecodingMode::kSync);
  EXPECT_FALSE(
      tracker_->ShouldCheckerImage(sync_css_thumb, WhichTree::PENDING_TREE));

  DrawImage async_1 = MakeCssImage(640, 360, PaintImage::DecodingMode::kAsync);
  DrawImage async_2 = MakeCssImage(640, 360, PaintImage::DecodingMode::kAsync);
  CheckerImageTracker::ImageDecodeQueue queue =
      BuildImageDecodeQueue({async_1, async_2}, WhichTree::PENDING_TREE);
  ASSERT_EQ(2u, queue.size());

  // Stock upstream path dispatches only one outstanding decode at a time.
  tracker_->ScheduleImageDecodeQueue(std::move(queue));
  EXPECT_EQ(1, image_controller_.num_of_locked_images());
  EXPECT_EQ(1u, image_controller_.decodes_requested().size());

  base::RunLoop().RunUntilIdle();
  EXPECT_EQ(2u, image_controller_.decodes_requested().size());
  EXPECT_TRUE(tracker_->oldest_pending_invalidation_time().is_null());

  PaintImageIdFlatSet invalidated =
      tracker_->TakeImagesToInvalidateOnSyncTree();
  EXPECT_EQ(2u, invalidated.size());
  tracker_->DidActivateSyncTree();
  EXPECT_EQ(0, image_controller_.num_of_locked_images());
}

// Verifies the user experience when scrolling through YouTube TV rows whose
// 640x360 thumbnails are CSS background-images (which Blink marks kSync): with
// checker_images_without_async_hint enabled, thumbnails >= 128 KB checker
// asynchronously so ghost tiles render immediately without blocking raster,
// subsequent kSync commit hints do not cancel in-flight async decodes, and
// revisiting a scrolled-past row whose thumbnail was evicted from cache
// re-checkers asynchronously instead of stalling on a synchronous decode.
TEST_F(AsyncCheckerImagePolicyTest,
       CheckersSyncCssImagesAndRecheckersAfterCacheEviction) {
  SetUpTracker(/*checker_images_enabled=*/true,
               /*checker_images_without_async_hint=*/true,
               /*size_to_checker=*/128 * 1024);
  ASSERT_NE(nullptr, tracker_->async_policy_for_testing());

  DrawImage css_thumbnail =
      MakeCssImage(640, 360, PaintImage::DecodingMode::kSync);
  const PaintImage::Id id = css_thumbnail.paint_image().stable_id();

  EXPECT_TRUE(
      tracker_->ShouldCheckerImage(css_thumbnail, WhichTree::PENDING_TREE));

  // A follow-up commit carrying kSync hints must not cancel checkering.
  tracker_->UpdateImageDecodingHints({{id, PaintImage::DecodingMode::kSync}});
  EXPECT_TRUE(tracker_->TakeImagesToInvalidateOnSyncTree().empty());
  EXPECT_TRUE(
      tracker_->ShouldCheckerImage(css_thumbnail, WhichTree::PENDING_TREE));

  CheckerImageTracker::ImageDecodeQueue queue =
      BuildImageDecodeQueue({css_thumbnail}, WhichTree::PENDING_TREE);
  ASSERT_EQ(queue.size(), 1u);
  tracker_->ScheduleImageDecodeQueue(std::move(queue));
  base::RunLoop().RunUntilIdle();

  EXPECT_TRUE(invalidation_request_pending_);
  EXPECT_FALSE(tracker_->oldest_pending_invalidation_time().is_null());
  PaintImageIdFlatSet invalidated =
      tracker_->TakeImagesToInvalidateOnSyncTree();
  ASSERT_EQ(invalidated.size(), 1u);
  EXPECT_EQ(*invalidated.begin(), id);
  EXPECT_TRUE(tracker_->oldest_pending_invalidation_time().is_null());

  EXPECT_FALSE(
      tracker_->ShouldCheckerImage(css_thumbnail, WhichTree::PENDING_TREE));
  tracker_->DidActivateSyncTree();
  EXPECT_EQ(image_controller_.num_of_locked_images(), 0);
  EXPECT_FALSE(
      tracker_->ShouldCheckerImage(css_thumbnail, WhichTree::ACTIVE_TREE));

  // After cache eviction, revisiting the row re-checkers asynchronously.
  image_controller_.set_image_evicted(id, true);
  EXPECT_TRUE(
      tracker_->ShouldCheckerImage(css_thumbnail, WhichTree::ACTIVE_TREE));
}

// Verifies the user experience when scrolling onto a cold YouTube TV shelf row
// containing six 640x360 CSS background-image thumbnails (DecodingMode::kSync):
// CheckerImageTracker dispatches up to four thumbnails concurrently (skipping
// duplicate entries and respecting kRaster vs kPreDecode priority limits) so
// worker cores decode in parallel, then dispatches the remaining two thumbnails
// as the first batch finishes until all six settle together.
TEST_F(AsyncCheckerImagePolicyTest,
       DispatchesUpToFourConcurrentDecodesForSyncCssThumbnails) {
  SetUpTracker(/*checker_images_enabled=*/true,
               /*checker_images_without_async_hint=*/true,
               /*size_to_checker=*/24 * 1024);

  std::vector<DrawImage> thumbnails;
  for (int i = 0; i < 6; ++i) {
    thumbnails.push_back(
        MakeCssImage(640, 360, PaintImage::DecodingMode::kSync));
  }

  CheckerImageTracker::ImageDecodeQueue queue = BuildImageDecodeQueue(
      {thumbnails[0], thumbnails[0], thumbnails[1], thumbnails[2],
       thumbnails[3], thumbnails[4], thumbnails[5]},
      WhichTree::ACTIVE_TREE);
  ASSERT_EQ(queue.size(), 7u);
  queue[5].type = CheckerImageTracker::DecodeType::kPreDecode;
  queue[6].type = CheckerImageTracker::DecodeType::kPreDecode;

  tracker_->SetNoDecodesAllowed();
  tracker_->ScheduleImageDecodeQueue(std::move(queue));
  EXPECT_EQ(image_controller_.num_of_locked_images(), 0);

  tracker_->SetMaxDecodePriorityAllowed(
      CheckerImageTracker::DecodeType::kRaster);
  EXPECT_EQ(static_cast<size_t>(image_controller_.num_of_locked_images()),
            CheckerImageTracker::kMaxConcurrentCobaltImageDecodes);
  EXPECT_EQ(image_controller_.decodes_requested().size(), 4u);
  for (int i = 0; i < 4; ++i) {
    EXPECT_TRUE(image_controller_.decodes_requested().contains(
        thumbnails[i].paint_image().stable_id()));
  }

  base::RunLoop().RunUntilIdle();
  EXPECT_EQ(image_controller_.decodes_requested().size(), 4u);

  tracker_->SetMaxDecodePriorityAllowed(
      CheckerImageTracker::DecodeType::kPreDecode);
  EXPECT_EQ(image_controller_.decodes_requested().size(), 6u);
  base::RunLoop().RunUntilIdle();

  PaintImageIdFlatSet settled =
      tracker_->TakePendingInvalidationsForDirectPicture();
  EXPECT_EQ(settled.size(), 6u);
  tracker_->ReleaseDirectPictureSettledDecodes(settled);
  EXPECT_EQ(image_controller_.num_of_locked_images(), 0);
}

// Verifies the user experience on a 4-core TV device when navigating shelf rows
// with a 128 KB checkering threshold and a 2-worker concurrent decode cap:
// channel avatars up to 176x176 (121 KB RGBA) remain synchronous without
// checkering, whereas 320x180 (225 KB) and 640x360 (900 KB) shelf video
// thumbnails checker asynchronously with at most two background decodes active
// at a time.
TEST_F(AsyncCheckerImagePolicyTest,
       CapsConcurrentDecodesAndKeepsAvatarsSyncAt128KbThreshold) {
  SetUpTracker(/*checker_images_enabled=*/true,
               /*checker_images_without_async_hint=*/true,
               /*size_to_checker=*/128 * 1024,
               /*max_concurrent_decodes=*/2u);
  EXPECT_EQ(2u, tracker_->max_concurrent_image_decodes_for_testing());

  DrawImage small_avatar =
      MakeCssImage(88, 88, PaintImage::DecodingMode::kSync);
  DrawImage large_avatar =
      MakeCssImage(176, 176, PaintImage::DecodingMode::kSync);
  DrawImage compact_thumb =
      MakeCssImage(320, 180, PaintImage::DecodingMode::kSync);
  DrawImage std_thumb_1 =
      MakeCssImage(640, 360, PaintImage::DecodingMode::kSync);
  DrawImage std_thumb_2 =
      MakeCssImage(640, 360, PaintImage::DecodingMode::kSync);
  DrawImage std_thumb_3 =
      MakeCssImage(640, 360, PaintImage::DecodingMode::kSync);

  EXPECT_FALSE(
      tracker_->ShouldCheckerImage(small_avatar, WhichTree::ACTIVE_TREE));
  EXPECT_FALSE(
      tracker_->ShouldCheckerImage(large_avatar, WhichTree::ACTIVE_TREE));
  EXPECT_TRUE(
      tracker_->ShouldCheckerImage(compact_thumb, WhichTree::ACTIVE_TREE));
  EXPECT_TRUE(
      tracker_->ShouldCheckerImage(std_thumb_1, WhichTree::ACTIVE_TREE));
  EXPECT_TRUE(
      tracker_->ShouldCheckerImage(std_thumb_2, WhichTree::ACTIVE_TREE));
  EXPECT_TRUE(
      tracker_->ShouldCheckerImage(std_thumb_3, WhichTree::ACTIVE_TREE));

  CheckerImageTracker::ImageDecodeQueue queue = BuildImageDecodeQueue(
      {compact_thumb, std_thumb_1, std_thumb_2, std_thumb_3},
      WhichTree::ACTIVE_TREE);
  ASSERT_EQ(queue.size(), 4u);

  tracker_->ScheduleImageDecodeQueue(std::move(queue));
  EXPECT_EQ(image_controller_.num_of_locked_images(), 2);
  EXPECT_EQ(image_controller_.decodes_requested().size(), 2u);
  EXPECT_TRUE(image_controller_.decodes_requested().contains(
      compact_thumb.paint_image().stable_id()));
  EXPECT_TRUE(image_controller_.decodes_requested().contains(
      std_thumb_1.paint_image().stable_id()));

  base::RunLoop().RunUntilIdle();
  EXPECT_EQ(image_controller_.decodes_requested().size(), 4u);

  PaintImageIdFlatSet settled =
      tracker_->TakePendingInvalidationsForDirectPicture();
  EXPECT_EQ(settled.size(), 4u);
  tracker_->ReleaseDirectPictureSettledDecodes(settled);
  EXPECT_EQ(image_controller_.num_of_locked_images(), 0);
}

// Verifies that navigating away (ClearTracker(true)) while multiple async CSS
// thumbnail decodes are in flight preserves outstanding decode bookkeeping so
// their late ImageController callbacks finish without tripping DCHECKs and
// release their concurrency slots for newly navigated page thumbnails.
TEST_F(AsyncCheckerImagePolicyTest,
       ClearTrackerWithInFlightDecodesCompletesCleanly) {
  SetUpTracker(/*checker_images_enabled=*/true,
               /*checker_images_without_async_hint=*/true,
               /*size_to_checker=*/128 * 1024,
               /*max_concurrent_decodes=*/2u);

  DrawImage old_thumb_1 =
      MakeCssImage(640, 360, PaintImage::DecodingMode::kSync);
  DrawImage old_thumb_2 =
      MakeCssImage(640, 360, PaintImage::DecodingMode::kSync);
  CheckerImageTracker::ImageDecodeQueue old_queue =
      BuildImageDecodeQueue({old_thumb_1, old_thumb_2}, WhichTree::ACTIVE_TREE);
  ASSERT_EQ(2u, old_queue.size());

  tracker_->ScheduleImageDecodeQueue(std::move(old_queue));
  EXPECT_EQ(2, image_controller_.num_of_locked_images());

  // Navigation resets policy tracking while both decodes are still in flight.
  tracker_->ClearTracker(/*can_clear_decode_policy_tracking=*/true);
  EXPECT_EQ(0, image_controller_.num_of_locked_images());

  // Queue a new thumbnail after ClearTracker(true); once the old callbacks
  // drain, concurrency slots reopen and the new thumbnail decodes cleanly.
  DrawImage new_thumb = MakeCssImage(640, 360, PaintImage::DecodingMode::kSync);
  CheckerImageTracker::ImageDecodeQueue new_queue =
      BuildImageDecodeQueue({new_thumb}, WhichTree::ACTIVE_TREE);
  ASSERT_EQ(1u, new_queue.size());
  tracker_->ScheduleImageDecodeQueue(std::move(new_queue));

  base::RunLoop().RunUntilIdle();
  EXPECT_TRUE(image_controller_.decodes_requested().contains(
      new_thumb.paint_image().stable_id()));
  PaintImageIdFlatSet settled =
      tracker_->TakePendingInvalidationsForDirectPicture();
  ASSERT_EQ(1u, settled.size());
  EXPECT_EQ(new_thumb.paint_image().stable_id(), *settled.begin());
  tracker_->ReleaseDirectPictureSettledDecodes(settled);
  EXPECT_EQ(0, image_controller_.num_of_locked_images());
}

}  // namespace
}  // namespace cc::cobalt
