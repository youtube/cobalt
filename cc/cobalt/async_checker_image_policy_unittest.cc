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

#include <stdint.h>

#include <memory>
#include <unordered_set>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/run_loop.h"
#include "base/task/single_thread_task_runner.h"
#include "base/test/simple_test_tick_clock.h"
#include "cc/paint/paint_image_builder.h"
#include "cc/test/skia_common.h"
#include "cc/test/stub_decode_cache.h"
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

  void set_eviction_generation(uint64_t generation) {
    eviction_generation_ = generation;
  }
  void set_lock_on_completion(bool lock_on_completion) {
    lock_on_completion_ = lock_on_completion;
  }
  int has_cached_query_count() const { return has_cached_query_count_; }
  void reset_has_cached_query_count() { has_cached_query_count_ = 0; }
  void clear_decodes_requested() { decodes_requested_.clear(); }

  bool HasCachedImageForDraw(const DrawImage& image) const override {
    ++has_cached_query_count_;
    return !evicted_images_.contains(image.paint_image().stable_id());
  }

  uint64_t GetCacheEvictionGeneration() const override {
    return eviction_generation_;
  }

  void UnlockImageDecode(ImageDecodeRequestId id) override {
    // Mirrors real ImageController::UnlockImageDecode(), which is idempotent
    // and returns when `id` is absent (for example, an early unlock during
    // ClearTracker() followed by DidFinishImageDecode()'s safety unlock).
    locked_images_.erase(id);
  }

  ImageDecodeRequestId QueueImageDecode(const DrawImage& image,
                                        ImageDecodedCallback callback,
                                        bool speculative) override {
    last_id_++;
    decoded_images_.push_back(image);
    decodes_requested_.insert(image.paint_image().stable_id());
    if (!lock_on_completion_) {
      locked_images_.insert(last_id_);
    }

    const ImageDecodeRequestId request_id = last_id_;
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE,
        base::BindOnce(
            [](FakeAsyncImageController* self, ImageDecodeRequestId id,
               ImageDecodedCallback cb) {
              if (self->lock_on_completion_) {
                self->locked_images_.insert(id);
              }
              std::move(cb).Run(id, ImageDecodeResult::SUCCESS);
            },
            base::Unretained(this), request_id, std::move(callback)));
    return last_id_;
  }

 private:
  ImageDecodeRequestId last_id_ = 0;
  std::unordered_set<ImageDecodeRequestId> locked_images_;
  PaintImageIdFlatSet decodes_requested_;
  std::vector<DrawImage> decoded_images_;
  PaintImageIdFlatSet evicted_images_;
  uint64_t eviction_generation_ = 0;
  bool lock_on_completion_ = false;
  mutable int has_cached_query_count_ = 0;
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

  // After cache eviction, revisiting the row re-checkers asynchronously, queues
  // a fresh decode, and reports the image back through
  // TakeImagesToInvalidateOnSyncTree().
  image_controller_.set_image_evicted(id, true);
  image_controller_.clear_decodes_requested();
  invalidation_request_pending_ = false;
  EXPECT_TRUE(
      tracker_->ShouldCheckerImage(css_thumbnail, WhichTree::ACTIVE_TREE));

  CheckerImageTracker::ImageDecodeQueue redecode_queue =
      BuildImageDecodeQueue({css_thumbnail}, WhichTree::ACTIVE_TREE);
  ASSERT_EQ(redecode_queue.size(), 1u);
  tracker_->ScheduleImageDecodeQueue(std::move(redecode_queue));
  image_controller_.set_image_evicted(id, false);
  base::RunLoop().RunUntilIdle();

  EXPECT_TRUE(invalidation_request_pending_);
  EXPECT_TRUE(image_controller_.decodes_requested().contains(id));
  PaintImageIdFlatSet re_invalidated =
      tracker_->TakeImagesToInvalidateOnSyncTree();
  ASSERT_EQ(re_invalidated.size(), 1u);
  EXPECT_EQ(*re_invalidated.begin(), id);
  tracker_->DidActivateSyncTree();
  EXPECT_EQ(image_controller_.num_of_locked_images(), 0);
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

// Verifies the user experience when an unknown ImageDecodeCache lacks a custom
// residency override: the base-class default conservatively returns true so the
// tracker never repeatedly re-checkers images on every schedule pass.
TEST_F(AsyncCheckerImagePolicyTest,
       BaseImageDecodeCacheDefaultsToCachedAndZeroGeneration) {
  StubDecodeCache stub_cache;
  DrawImage img(CreateDiscardablePaintImage(gfx::Size(640, 360)), false,
                SkIRect::MakeWH(640, 360), PaintFlags::FilterQuality::kLow,
                SkM44(), PaintImage::kDefaultFrameIndex,
                kDefaultTargetColorParams);
  EXPECT_TRUE(stub_cache.HasCachedImageForDraw(img));
  EXPECT_EQ(0u, stub_cache.GetCacheEvictionGeneration());
}

// Verifies the user experience under tight GPU memory budgets or incompatible
// multi-tile DrawImage parameters: eviction re-checkering obeys the per-image
// cooldown and maximum count so a single thumbnail cannot thrash in an
// unbounded decode/invalidation loop.
TEST_F(AsyncCheckerImagePolicyTest,
       BoundsRecheckerFrequencyWithCooldownAndMaxCount) {
  base::SimpleTestTickClock clock;
  clock.SetNowTicks(base::TimeTicks() + base::Seconds(10));
  SetUpTracker(/*checker_images_enabled=*/true,
               /*checker_images_without_async_hint=*/true,
               /*size_to_checker=*/128 * 1024);
  tracker_->SetTickClockForTesting(&clock);

  DrawImage thumb = MakeCssImage(640, 360, PaintImage::DecodingMode::kSync);
  const PaintImage::Id id = thumb.paint_image().stable_id();

  auto decode_and_activate = [&]() {
    auto queue = BuildImageDecodeQueue({thumb}, WhichTree::ACTIVE_TREE);
    ASSERT_EQ(1u, queue.size());
    tracker_->ScheduleImageDecodeQueue(std::move(queue));
    base::RunLoop().RunUntilIdle();
    ASSERT_EQ(1u, tracker_->TakeImagesToInvalidateOnSyncTree().size());
    tracker_->DidActivateSyncTree();
  };

  // Initial decode succeeds and becomes SYNC.
  decode_and_activate();
  image_controller_.set_image_evicted(id, true);

  for (size_t i = 0; i < AsyncCheckerImagePolicy::kMaxRecheckersPerImage; ++i) {
    if (i > 0) {
      // Within cooldown, re-checkering is suppressed without querying the
      // cache.
      image_controller_.reset_has_cached_query_count();
      EXPECT_FALSE(tracker_->ShouldCheckerImage(thumb, WhichTree::ACTIVE_TREE));
      EXPECT_EQ(0, image_controller_.has_cached_query_count());
      clock.Advance(AsyncCheckerImagePolicy::kRecheckerCooldown);
    }
    EXPECT_TRUE(tracker_->ShouldCheckerImage(thumb, WhichTree::ACTIVE_TREE));
    decode_and_activate();
  }

  // Once the per-image cap is reached, advancing time no longer re-checkers.
  clock.Advance(AsyncCheckerImagePolicy::kRecheckerCooldown * 10);
  image_controller_.reset_has_cached_query_count();
  EXPECT_FALSE(tracker_->ShouldCheckerImage(thumb, WhichTree::ACTIVE_TREE));
  EXPECT_EQ(0, image_controller_.has_cached_query_count());
}

// Verifies the steady-state scheduling hot path across multiple frames when no
// cache evictions occur: once a SYNC image is verified resident at a non-zero
// eviction generation, repeated ShouldCheckerImage() calls skip calling
// HasCachedImageForDraw() until the generation changes or ClearTracker(false)
// invalidates cached verdicts.
TEST_F(AsyncCheckerImagePolicyTest,
       SkipsHasCachedImageQueriesUntilEvictionGenerationChanges) {
  SetUpTracker(/*checker_images_enabled=*/true,
               /*checker_images_without_async_hint=*/true,
               /*size_to_checker=*/128 * 1024);
  image_controller_.set_eviction_generation(1u);

  DrawImage thumb = MakeCssImage(640, 360, PaintImage::DecodingMode::kSync);
  const PaintImage::Id id = thumb.paint_image().stable_id();
  auto queue = BuildImageDecodeQueue({thumb}, WhichTree::PENDING_TREE);
  tracker_->ScheduleImageDecodeQueue(std::move(queue));
  base::RunLoop().RunUntilIdle();
  ASSERT_EQ(1u, tracker_->TakeImagesToInvalidateOnSyncTree().size());
  tracker_->DidActivateSyncTree();

  image_controller_.reset_has_cached_query_count();
  EXPECT_FALSE(tracker_->ShouldCheckerImage(thumb, WhichTree::ACTIVE_TREE));
  EXPECT_EQ(1, image_controller_.has_cached_query_count());

  // Subsequent checks at the same generation avoid hitting the cache.
  EXPECT_FALSE(tracker_->ShouldCheckerImage(thumb, WhichTree::ACTIVE_TREE));
  EXPECT_FALSE(tracker_->ShouldCheckerImage(thumb, WhichTree::PENDING_TREE));
  EXPECT_EQ(1, image_controller_.has_cached_query_count());

  // Bumping generation after an eviction forces a fresh residency query.
  image_controller_.set_image_evicted(id, true);
  image_controller_.set_eviction_generation(2u);
  EXPECT_TRUE(tracker_->ShouldCheckerImage(thumb, WhichTree::ACTIVE_TREE));
  EXPECT_EQ(2, image_controller_.has_cached_query_count());
}

// Verifies the user experience when an image spans two tiles and is evicted
// after the first tile rasterizes: the second tile triggers ACTIVE_TREE
// re-checkering, completion invalidates the image so both tiles converge, and
// ClearTracker(false) while the sync tree is awaiting activation does not allow
// PENDING_TREE re-checkering to overwrite the pending sync-tree entry.
TEST_F(AsyncCheckerImagePolicyTest,
       TwoTileImageConvergesAndSkipsRecheckerWhilePendingSyncActivation) {
  SetUpTracker(/*checker_images_enabled=*/true,
               /*checker_images_without_async_hint=*/true,
               /*size_to_checker=*/128 * 1024);

  DrawImage tile1_image =
      MakeCssImage(640, 360, PaintImage::DecodingMode::kSync);
  const PaintImage::Id id = tile1_image.paint_image().stable_id();
  DrawImage tile2_image(
      tile1_image.paint_image(), false, SkIRect::MakeWH(640, 360),
      PaintFlags::FilterQuality::kLow, SkM44(), PaintImage::kDefaultFrameIndex,
      kDefaultTargetColorParams);

  auto queue = BuildImageDecodeQueue({tile1_image}, WhichTree::ACTIVE_TREE);
  tracker_->ScheduleImageDecodeQueue(std::move(queue));
  base::RunLoop().RunUntilIdle();
  ASSERT_EQ(1u, tracker_->TakeImagesToInvalidateOnSyncTree().size());
  tracker_->DidActivateSyncTree();

  // Tile 1 rasterizes synchronously while resident; then cache evicts before
  // tile 2 queries ShouldCheckerImage() on ACTIVE_TREE.
  EXPECT_FALSE(
      tracker_->ShouldCheckerImage(tile1_image, WhichTree::ACTIVE_TREE));
  image_controller_.set_image_evicted(id, true);
  EXPECT_TRUE(
      tracker_->ShouldCheckerImage(tile2_image, WhichTree::ACTIVE_TREE));

  // Re-decode completes and invalidates the image so both tiles converge.
  auto re_queue = BuildImageDecodeQueue({tile2_image}, WhichTree::ACTIVE_TREE);
  ASSERT_EQ(1u, re_queue.size());
  tracker_->ScheduleImageDecodeQueue(std::move(re_queue));
  image_controller_.set_image_evicted(id, false);
  base::RunLoop().RunUntilIdle();

  PaintImageIdFlatSet invalidated =
      tracker_->TakeImagesToInvalidateOnSyncTree();
  ASSERT_EQ(1u, invalidated.size());
  EXPECT_EQ(id, *invalidated.begin());

  // While `id` is still in `invalidated_images_on_current_sync_tree_`, a
  // memory-pressure ClearTracker(false) plus eviction must not re-checker it on
  // PENDING_TREE before DidActivateSyncTree() runs.
  tracker_->ClearTracker(/*can_clear_decode_policy_tracking=*/false);
  image_controller_.set_image_evicted(id, true);
  EXPECT_FALSE(
      tracker_->ShouldCheckerImage(tile1_image, WhichTree::PENDING_TREE));
  tracker_->DidActivateSyncTree();
  EXPECT_EQ(0, image_controller_.num_of_locked_images());
}

// Verifies that ClearTracker(true) and ClearTracker(false) called while
// concurrent decodes are in flight do not leak locked ImageController refs when
// locks are inserted on completion (mirroring real ImageController::
// CompleteTaskForRequest() rather than synchronous QueueImageDecode() locking).
TEST_F(AsyncCheckerImagePolicyTest,
       ClearTrackerWithInFlightDecodesUnlocksWithCompletionTimeLocking) {
  image_controller_.set_lock_on_completion(true);
  SetUpTracker(/*checker_images_enabled=*/true,
               /*checker_images_without_async_hint=*/true,
               /*size_to_checker=*/128 * 1024,
               /*max_concurrent_decodes=*/2u);

  // Case 1: ClearTracker(true) drops policy tracking while 2 decodes run.
  DrawImage a = MakeCssImage(640, 360, PaintImage::DecodingMode::kSync);
  DrawImage b = MakeCssImage(640, 360, PaintImage::DecodingMode::kSync);
  tracker_->ScheduleImageDecodeQueue(
      BuildImageDecodeQueue({a, b}, WhichTree::ACTIVE_TREE));
  EXPECT_EQ(0, image_controller_.num_of_locked_images());
  tracker_->ClearTracker(/*can_clear_decode_policy_tracking=*/true);
  base::RunLoop().RunUntilIdle();
  EXPECT_EQ(0, image_controller_.num_of_locked_images());

  // Case 2: ClearTracker(false) preserves policy tracking while 2 decodes run;
  // late completions must adopt fresh ScopedDecodeHolders and unlock on sync
  // tree activation.
  DrawImage c = MakeCssImage(640, 360, PaintImage::DecodingMode::kSync);
  DrawImage d = MakeCssImage(640, 360, PaintImage::DecodingMode::kSync);
  tracker_->ScheduleImageDecodeQueue(
      BuildImageDecodeQueue({c, d}, WhichTree::ACTIVE_TREE));
  tracker_->ClearTracker(/*can_clear_decode_policy_tracking=*/false);
  base::RunLoop().RunUntilIdle();
  EXPECT_EQ(2, image_controller_.num_of_locked_images());
  ASSERT_EQ(2u, tracker_->TakeImagesToInvalidateOnSyncTree().size());
  tracker_->DidActivateSyncTree();
  EXPECT_EQ(0, image_controller_.num_of_locked_images());
}

// Verifies the user experience when a large streaming PNG/JPEG thumbnail first
// paints while partially downloaded (kPartiallyDone) during TV navigation:
// with async checkering enabled, the partial image is checkered without
// queuing a partial decode or crashing on ScheduleImageDecodeQueue(), and when
// the complete kDone image arrives with the same stable_id it transitions
// cleanly into ASYNC decoding, invalidates on completion, and remains eligible
// for eviction re-checkering.
TEST_F(AsyncCheckerImagePolicyTest,
       PartiallyDoneLargeStaticImageCheckersWithoutPoisoningSyncPolicy) {
  SetUpTracker(/*checker_images_enabled=*/true,
               /*checker_images_without_async_hint=*/true,
               /*size_to_checker=*/128 * 1024);

  const PaintImage::Id id = PaintImage::GetNextId();
  tracker_->UpdateImageDecodingHints({{id, PaintImage::DecodingMode::kSync}});

  DrawImage partial_thumb(
      PaintImageBuilder::WithDefault()
          .set_id(id)
          .set_paint_image_generator(
              CreatePaintImageGenerator(gfx::Size(640, 360)))
          .set_animation_type(PaintImage::AnimationType::kStatic)
          .set_completion_state(PaintImage::CompletionState::kPartiallyDone)
          .set_decoding_mode(PaintImage::DecodingMode::kSync)
          .TakePaintImage(),
      false, SkIRect::MakeWH(640, 360), PaintFlags::FilterQuality::kLow,
      SkM44(), PaintImage::kDefaultFrameIndex, kDefaultTargetColorParams);

  EXPECT_TRUE(
      tracker_->ShouldCheckerImage(partial_thumb, WhichTree::PENDING_TREE));
  EXPECT_TRUE(
      tracker_->ShouldCheckerImage(partial_thumb, WhichTree::ACTIVE_TREE));

  // Scheduling a queue containing the kPartiallyDone image must drop the
  // partial entry without dispatching a decode or hitting a CHECK.
  CheckerImageTracker::ImageDecodeQueue partial_queue =
      BuildImageDecodeQueue({partial_thumb}, WhichTree::PENDING_TREE);
  ASSERT_EQ(1u, partial_queue.size());
  tracker_->ScheduleImageDecodeQueue(std::move(partial_queue));
  base::RunLoop().RunUntilIdle();
  EXPECT_TRUE(image_controller_.decodes_requested().empty());
  EXPECT_EQ(0, image_controller_.num_of_locked_images());
  EXPECT_FALSE(invalidation_request_pending_);

  // Once the full image finishes downloading with the same stable_id, it must
  // enter ASYNC decoding rather than being permanently poisoned to SYNC.
  DrawImage completed_thumb(
      PaintImageBuilder::WithDefault()
          .set_id(id)
          .set_paint_image_generator(
              CreatePaintImageGenerator(gfx::Size(640, 360)))
          .set_animation_type(PaintImage::AnimationType::kStatic)
          .set_completion_state(PaintImage::CompletionState::kDone)
          .set_decoding_mode(PaintImage::DecodingMode::kSync)
          .TakePaintImage(),
      false, SkIRect::MakeWH(640, 360), PaintFlags::FilterQuality::kLow,
      SkM44(), PaintImage::kDefaultFrameIndex, kDefaultTargetColorParams);

  EXPECT_TRUE(
      tracker_->ShouldCheckerImage(completed_thumb, WhichTree::PENDING_TREE));
  CheckerImageTracker::ImageDecodeQueue completed_queue =
      BuildImageDecodeQueue({completed_thumb}, WhichTree::PENDING_TREE);
  ASSERT_EQ(1u, completed_queue.size());
  tracker_->ScheduleImageDecodeQueue(std::move(completed_queue));
  base::RunLoop().RunUntilIdle();

  EXPECT_TRUE(image_controller_.decodes_requested().contains(id));
  EXPECT_TRUE(invalidation_request_pending_);
  PaintImageIdFlatSet invalidated =
      tracker_->TakeImagesToInvalidateOnSyncTree();
  ASSERT_EQ(1u, invalidated.size());
  EXPECT_EQ(id, *invalidated.begin());
  tracker_->DidActivateSyncTree();
  EXPECT_EQ(0, image_controller_.num_of_locked_images());
  EXPECT_FALSE(
      tracker_->ShouldCheckerImage(completed_thumb, WhichTree::ACTIVE_TREE));

  // Evicting the decoded image re-checkers it asynchronously, proving full
  // async policy registration happened when kDone arrived.
  image_controller_.set_image_evicted(id, true);
  EXPECT_TRUE(
      tracker_->ShouldCheckerImage(completed_thumb, WhichTree::ACTIVE_TREE));
}

// Verifies that non-poisoning checkering of kPartiallyDone images preserves
// every safety veto: small icons below the byte threshold, multipart images,
// animated images, explicitly disallowed images, force-disabled checkering,
// and default-off async policy all continue to veto partial images and match
// existing policy rules.
TEST_F(AsyncCheckerImagePolicyTest,
       PartiallyDoneVetoesPreservedForSmallMultipartAnimatedAndDisallowed) {
  auto make_image = [&](PaintImage::Id id, int width, int height,
                        PaintImage::DecodingMode mode,
                        PaintImage::CompletionState completion_state,
                        PaintImage::AnimationType animation_type,
                        bool is_multipart) {
    tracker_->UpdateImageDecodingHints({{id, mode}});
    return DrawImage(
        PaintImageBuilder::WithDefault()
            .set_id(id)
            .set_paint_image_generator(
                CreatePaintImageGenerator(gfx::Size(width, height)))
            .set_animation_type(animation_type)
            .set_completion_state(completion_state)
            .set_is_multipart(is_multipart)
            .set_decoding_mode(mode)
            .TakePaintImage(),
        false, SkIRect::MakeWH(width, height), PaintFlags::FilterQuality::kLow,
        SkM44(), PaintImage::kDefaultFrameIndex, kDefaultTargetColorParams);
  };

  SetUpTracker(/*checker_images_enabled=*/true,
               /*checker_images_without_async_hint=*/true,
               /*size_to_checker=*/128 * 1024);

  // Small icon (< 128 KB) is vetoed even while kPartiallyDone.
  DrawImage small_partial = make_image(
      PaintImage::GetNextId(), 88, 88, PaintImage::DecodingMode::kSync,
      PaintImage::CompletionState::kPartiallyDone,
      PaintImage::AnimationType::kStatic, /*is_multipart=*/false);
  EXPECT_FALSE(
      tracker_->ShouldCheckerImage(small_partial, WhichTree::PENDING_TREE));

  // Multipart stream frame is vetoed even while kPartiallyDone.
  DrawImage multipart_partial = make_image(
      PaintImage::GetNextId(), 640, 360, PaintImage::DecodingMode::kSync,
      PaintImage::CompletionState::kPartiallyDone,
      PaintImage::AnimationType::kStatic, /*is_multipart=*/true);
  EXPECT_FALSE(
      tracker_->ShouldCheckerImage(multipart_partial, WhichTree::PENDING_TREE));

  // Animated image is vetoed even while kPartiallyDone.
  DrawImage animated_partial = make_image(
      PaintImage::GetNextId(), 640, 360, PaintImage::DecodingMode::kSync,
      PaintImage::CompletionState::kPartiallyDone,
      PaintImage::AnimationType::kAnimated, /*is_multipart=*/false);
  EXPECT_FALSE(
      tracker_->ShouldCheckerImage(animated_partial, WhichTree::PENDING_TREE));

  // Explicitly disallowed image stays vetoed both while partial and once done.
  const PaintImage::Id disallowed_id = PaintImage::GetNextId();
  DrawImage disallowed_partial =
      make_image(disallowed_id, 640, 360, PaintImage::DecodingMode::kSync,
                 PaintImage::CompletionState::kPartiallyDone,
                 PaintImage::AnimationType::kStatic, /*is_multipart=*/false);
  tracker_->DisallowCheckeringForImage(disallowed_partial.paint_image());
  EXPECT_FALSE(tracker_->ShouldCheckerImage(disallowed_partial,
                                            WhichTree::PENDING_TREE));
  DrawImage disallowed_done = make_image(
      disallowed_id, 640, 360, PaintImage::DecodingMode::kSync,
      PaintImage::CompletionState::kDone, PaintImage::AnimationType::kStatic,
      /*is_multipart=*/false);
  EXPECT_FALSE(
      tracker_->ShouldCheckerImage(disallowed_done, WhichTree::PENDING_TREE));

  // Force-disabled tracker vetoes partial images.
  tracker_->set_force_disabled(true);
  DrawImage force_disabled_partial = make_image(
      PaintImage::GetNextId(), 640, 360, PaintImage::DecodingMode::kSync,
      PaintImage::CompletionState::kPartiallyDone,
      PaintImage::AnimationType::kStatic, /*is_multipart=*/false);
  EXPECT_FALSE(tracker_->ShouldCheckerImage(force_disabled_partial,
                                            WhichTree::PENDING_TREE));

  // Default-off policy (checker_images_without_async_hint=false) retains
  // upstream behavior: kPartiallyDone is vetoed and permanently marked SYNC.
  SetUpTracker(/*checker_images_enabled=*/true,
               /*checker_images_without_async_hint=*/false,
               /*size_to_checker=*/128 * 1024);
  const PaintImage::Id default_off_id = PaintImage::GetNextId();
  DrawImage default_off_partial =
      make_image(default_off_id, 640, 360, PaintImage::DecodingMode::kAsync,
                 PaintImage::CompletionState::kPartiallyDone,
                 PaintImage::AnimationType::kStatic, /*is_multipart=*/false);
  EXPECT_FALSE(tracker_->ShouldCheckerImage(default_off_partial,
                                            WhichTree::PENDING_TREE));
  DrawImage default_off_done = make_image(
      default_off_id, 640, 360, PaintImage::DecodingMode::kAsync,
      PaintImage::CompletionState::kDone, PaintImage::AnimationType::kStatic,
      /*is_multipart=*/false);
  EXPECT_FALSE(
      tracker_->ShouldCheckerImage(default_off_done, WhichTree::PENDING_TREE));
}

// Verifies the user experience during a TV shelf scroll animation when cold
// 640x360 CSS thumbnails are queued for async decoding: pausing async decode
// dispatch blocks new background decodes while the animation is active (and is
// a no-op when async checkering is disabled), then unpausing when the animation
// settles immediately dispatches the queued thumbnails without waiting for a
// new frame.
TEST_F(AsyncCheckerImagePolicyTest,
       AsyncDecodePauseBlocksNewDecodesAndResumesImmediatelyOnUnpause) {
  base::SimpleTestTickClock clock;
  clock.SetNowTicks(base::TimeTicks() + base::Seconds(10));

  // Default-off mode ignores pause requests cleanly.
  SetUpTracker(/*checker_images_enabled=*/true,
               /*checker_images_without_async_hint=*/false,
               /*size_to_checker=*/128 * 1024);
  tracker_->SetAsyncDecodesPaused(true);
  EXPECT_FALSE(tracker_->IsAsyncDecodePaused());
  EXPECT_TRUE(tracker_->RemainingAsyncDecodePause().is_zero());

  SetUpTracker(/*checker_images_enabled=*/true,
               /*checker_images_without_async_hint=*/true,
               /*size_to_checker=*/128 * 1024,
               /*max_concurrent_decodes=*/2u);
  tracker_->SetTickClockForTesting(&clock);

  DrawImage thumb_1 = MakeCssImage(640, 360, PaintImage::DecodingMode::kSync);
  DrawImage thumb_2 = MakeCssImage(640, 360, PaintImage::DecodingMode::kSync);
  CheckerImageTracker::ImageDecodeQueue queue =
      BuildImageDecodeQueue({thumb_1, thumb_2}, WhichTree::ACTIVE_TREE);
  ASSERT_EQ(2u, queue.size());

  tracker_->SetAsyncDecodesPaused(true);
  EXPECT_TRUE(tracker_->IsAsyncDecodePaused());
  EXPECT_EQ(AsyncCheckerImagePolicy::kMaxAsyncDecodePauseDuration,
            tracker_->RemainingAsyncDecodePause());

  tracker_->ScheduleImageDecodeQueue(std::move(queue));
  EXPECT_TRUE(image_controller_.decodes_requested().empty());
  EXPECT_EQ(0, image_controller_.num_of_locked_images());

  clock.Advance(base::Milliseconds(200));
  EXPECT_TRUE(tracker_->IsAsyncDecodePaused());
  EXPECT_EQ(base::Milliseconds(550), tracker_->RemainingAsyncDecodePause());
  tracker_->ResumeAsyncDecodesIfPauseExpired();
  EXPECT_TRUE(image_controller_.decodes_requested().empty());

  // Unpausing when the animation settles immediately dispatches queued decodes.
  tracker_->SetAsyncDecodesPaused(false);
  EXPECT_FALSE(tracker_->IsAsyncDecodePaused());
  EXPECT_TRUE(tracker_->RemainingAsyncDecodePause().is_zero());
  EXPECT_EQ(2u, image_controller_.decodes_requested().size());

  base::RunLoop().RunUntilIdle();
  PaintImageIdFlatSet settled =
      tracker_->TakePendingInvalidationsForDirectPicture();
  EXPECT_EQ(2u, settled.size());
  tracker_->ReleaseDirectPictureSettledDecodes(settled);
  EXPECT_EQ(0, image_controller_.num_of_locked_images());
}

// Verifies the user experience during a long or back-to-back TV navigation
// animation: repeated SetAsyncDecodesPaused(true) calls never extend the pause
// window beyond the 750 ms safety cap, so queued thumbnails automatically
// become eligible to decode at 750 ms even if animations remain active.
TEST_F(AsyncCheckerImagePolicyTest,
       AsyncDecodePauseAutoExpiresAt750MsEvenIfRepeatedlyPaused) {
  base::SimpleTestTickClock clock;
  clock.SetNowTicks(base::TimeTicks() + base::Seconds(20));

  SetUpTracker(/*checker_images_enabled=*/true,
               /*checker_images_without_async_hint=*/true,
               /*size_to_checker=*/128 * 1024,
               /*max_concurrent_decodes=*/1u);
  tracker_->SetTickClockForTesting(&clock);

  DrawImage thumb = MakeCssImage(640, 360, PaintImage::DecodingMode::kSync);
  CheckerImageTracker::ImageDecodeQueue queue =
      BuildImageDecodeQueue({thumb}, WhichTree::ACTIVE_TREE);
  ASSERT_EQ(1u, queue.size());

  tracker_->SetAsyncDecodesPaused(true);
  tracker_->ScheduleImageDecodeQueue(std::move(queue));
  EXPECT_TRUE(image_controller_.decodes_requested().empty());

  // Re-calling SetAsyncDecodesPaused(true) mid-window must not refresh start.
  clock.Advance(base::Milliseconds(300));
  tracker_->SetAsyncDecodesPaused(true);
  EXPECT_TRUE(tracker_->IsAsyncDecodePaused());
  EXPECT_EQ(base::Milliseconds(450), tracker_->RemainingAsyncDecodePause());
  EXPECT_TRUE(image_controller_.decodes_requested().empty());

  // Just before 750 ms, pause is still active.
  clock.Advance(base::Milliseconds(449));
  tracker_->SetAsyncDecodesPaused(true);
  EXPECT_TRUE(tracker_->IsAsyncDecodePaused());
  EXPECT_EQ(base::Milliseconds(1), tracker_->RemainingAsyncDecodePause());
  tracker_->ResumeAsyncDecodesIfPauseExpired();
  EXPECT_TRUE(image_controller_.decodes_requested().empty());

  // At exactly 750 ms, pause expires and further true calls do not re-arm it.
  clock.Advance(base::Milliseconds(1));
  EXPECT_FALSE(tracker_->IsAsyncDecodePaused());
  EXPECT_TRUE(tracker_->RemainingAsyncDecodePause().is_zero());
  tracker_->SetAsyncDecodesPaused(true);
  EXPECT_FALSE(tracker_->IsAsyncDecodePaused());
  EXPECT_TRUE(tracker_->RemainingAsyncDecodePause().is_zero());

  tracker_->ResumeAsyncDecodesIfPauseExpired();
  EXPECT_EQ(1u, image_controller_.decodes_requested().size());
  base::RunLoop().RunUntilIdle();

  PaintImageIdFlatSet settled =
      tracker_->TakePendingInvalidationsForDirectPicture();
  EXPECT_EQ(1u, settled.size());
  tracker_->ReleaseDirectPictureSettledDecodes(settled);
  EXPECT_EQ(0, image_controller_.num_of_locked_images());

  // ClearTracker(true) clears pause state so a new animation gets a fresh cap.
  tracker_->ClearTracker(/*can_clear_decode_policy_tracking=*/true);
  tracker_->SetAsyncDecodesPaused(true);
  EXPECT_TRUE(tracker_->IsAsyncDecodePaused());
  EXPECT_EQ(AsyncCheckerImagePolicy::kMaxAsyncDecodePauseDuration,
            tracker_->RemainingAsyncDecodePause());
}

// Verifies the user experience when multiple decoded thumbnails finish on a
// stationary TV browse screen and settle one per frame: bounded
// TakePendingInvalidationsForDirectPicture(max_count) drains oldest-first FIFO,
// keeps oldest_pending_invalidation_time() non-null until the last image drains
// so deferral caps remain accurate, and preserves ScopedDecodeHolder locks for
// images still queued for subsequent frames.
TEST_F(
    AsyncCheckerImagePolicyTest,
    TakePendingInvalidationsForDirectPictureRespectsMaxCountAndPreservesLocks) {
  base::SimpleTestTickClock clock;
  const base::TimeTicks t0 = base::TimeTicks() + base::Seconds(30);
  clock.SetNowTicks(t0);

  SetUpTracker(/*checker_images_enabled=*/true,
               /*checker_images_without_async_hint=*/true,
               /*size_to_checker=*/128 * 1024,
               /*max_concurrent_decodes=*/3u);
  tracker_->SetTickClockForTesting(&clock);

  DrawImage thumb_1 = MakeCssImage(640, 360, PaintImage::DecodingMode::kSync);
  DrawImage thumb_2 = MakeCssImage(640, 360, PaintImage::DecodingMode::kSync);
  DrawImage thumb_3 = MakeCssImage(640, 360, PaintImage::DecodingMode::kSync);
  const PaintImage::Id id_1 = thumb_1.paint_image().stable_id();
  const PaintImage::Id id_2 = thumb_2.paint_image().stable_id();
  const PaintImage::Id id_3 = thumb_3.paint_image().stable_id();
  ASSERT_LT(id_1, id_2);
  ASSERT_LT(id_2, id_3);

  tracker_->ScheduleImageDecodeQueue(BuildImageDecodeQueue(
      {thumb_1, thumb_2, thumb_3}, WhichTree::ACTIVE_TREE));
  base::RunLoop().RunUntilIdle();

  ASSERT_EQ(3u, tracker_->images_pending_invalidation().size());
  ASSERT_EQ(3, image_controller_.num_of_locked_images());
  EXPECT_EQ(t0, tracker_->oldest_pending_invalidation_time());

  // Zero cap is a no-op and preserves pending images, timestamp, and locks.
  EXPECT_TRUE(tracker_->TakePendingInvalidationsForDirectPicture(0u).empty());
  EXPECT_EQ(3u, tracker_->images_pending_invalidation().size());
  EXPECT_EQ(t0, tracker_->oldest_pending_invalidation_time());
  EXPECT_EQ(3, image_controller_.num_of_locked_images());

  // Drain image 1 of 3: oldest timestamp and remaining 2 locks stay intact.
  PaintImageIdFlatSet batch_1 =
      tracker_->TakePendingInvalidationsForDirectPicture(1u);
  ASSERT_EQ(1u, batch_1.size());
  EXPECT_EQ(id_1, *batch_1.begin());
  EXPECT_EQ(2u, tracker_->images_pending_invalidation().size());
  EXPECT_EQ(t0, tracker_->oldest_pending_invalidation_time());
  tracker_->ReleaseDirectPictureSettledDecodes(batch_1);
  EXPECT_EQ(2, image_controller_.num_of_locked_images());

  // Drain image 2 of 3: oldest timestamp and final lock stay intact.
  PaintImageIdFlatSet batch_2 =
      tracker_->TakePendingInvalidationsForDirectPicture(1u);
  ASSERT_EQ(1u, batch_2.size());
  EXPECT_EQ(id_2, *batch_2.begin());
  EXPECT_EQ(1u, tracker_->images_pending_invalidation().size());
  EXPECT_EQ(t0, tracker_->oldest_pending_invalidation_time());
  tracker_->ReleaseDirectPictureSettledDecodes(batch_2);
  EXPECT_EQ(1, image_controller_.num_of_locked_images());

  // Drain final image 3 of 3: pending set empties, timestamp resets, lock
  // frees.
  PaintImageIdFlatSet batch_3 =
      tracker_->TakePendingInvalidationsForDirectPicture(1u);
  ASSERT_EQ(1u, batch_3.size());
  EXPECT_EQ(id_3, *batch_3.begin());
  EXPECT_FALSE(tracker_->HasPendingInvalidations());
  EXPECT_TRUE(tracker_->oldest_pending_invalidation_time().is_null());
  tracker_->ReleaseDirectPictureSettledDecodes(batch_3);
  EXPECT_EQ(0, image_controller_.num_of_locked_images());
}

// Verifies the user experience during a burst of cold thumbnails on YouTube TV
// (such as rapid shelf loads or PNG floods): once decoded images awaiting
// invalidation reach kMaxPendingCheckerInvalidations (8), new async decodes
// pause so ScopedDecodeHolder locks stay bounded, and resume automatically when
// draining via direct-picture settlement, sync-tree invalidation, or pruning
// drops the pending count below the cap. Also verifies pruning releases locks,
// resets decode policy so scrolled-back images can be re-checkered, ignores
// stale duplicates remaining in the decode queue, and resets the oldest pending
// timestamp once emptied.
TEST_F(AsyncCheckerImagePolicyTest,
       PendingInvalidationCapPausesAndResumesDecodesAndPrunesUnreferenced) {
  base::SimpleTestTickClock clock;
  clock.SetNowTicks(base::TimeTicks() + base::Seconds(40));

  constexpr size_t kCap =
      AsyncCheckerImagePolicy::kMaxPendingCheckerInvalidations;
  SetUpTracker(/*checker_images_enabled=*/true,
               /*checker_images_without_async_hint=*/true,
               /*size_to_checker=*/128 * 1024,
               /*max_concurrent_decodes=*/1u);
  tracker_->SetTickClockForTesting(&clock);

  std::vector<DrawImage> thumbs;
  thumbs.reserve(kCap + 3u);
  for (size_t i = 0; i < kCap + 3u; ++i) {
    thumbs.push_back(MakeCssImage(640, 360, PaintImage::DecodingMode::kSync));
  }
  CheckerImageTracker::ImageDecodeQueue queue =
      BuildImageDecodeQueue(thumbs, WhichTree::ACTIVE_TREE);
  ASSERT_EQ(kCap + 3u, queue.size());
  // Add a duplicate entry for the second image before the tail so pruning its
  // policy entry exercises skipping a stale entry still in the decode queue.
  queue.insert(
      queue.begin() + static_cast<ptrdiff_t>(kCap + 1u),
      CheckerImageTracker::ImageDecodeRequest(
          thumbs[1].paint_image(), CheckerImageTracker::DecodeType::kRaster));

  tracker_->ScheduleImageDecodeQueue(std::move(queue));
  base::RunLoop().RunUntilIdle();

  EXPECT_EQ(kCap, tracker_->images_pending_invalidation().size());
  EXPECT_EQ(static_cast<int>(kCap), image_controller_.num_of_locked_images());
  EXPECT_EQ(kCap, image_controller_.decodes_requested().size());

  // Draining 1 image via direct-picture settlement drops below the cap and
  // immediately resumes decoding the next queued image (back up to kCap).
  PaintImageIdFlatSet settled =
      tracker_->TakePendingInvalidationsForDirectPicture(1u);
  ASSERT_EQ(1u, settled.size());
  tracker_->ReleaseDirectPictureSettledDecodes(settled);
  base::RunLoop().RunUntilIdle();

  EXPECT_EQ(kCap, tracker_->images_pending_invalidation().size());
  EXPECT_EQ(static_cast<int>(kCap), image_controller_.num_of_locked_images());
  EXPECT_EQ(kCap + 1u, image_controller_.decodes_requested().size());

  // Pruning an unreferenced pending image drops its lock, clears its policy so
  // it can be re-checkered if scrolled back, and resumes the next decode.
  const PaintImage::Id pruned_id = thumbs[1].paint_image().stable_id();
  tracker_->PruneUnreferencedPendingInvalidations(
      [pruned_id](PaintImage::Id id) { return id != pruned_id; });
  base::RunLoop().RunUntilIdle();

  EXPECT_FALSE(tracker_->images_pending_invalidation().contains(pruned_id));
  EXPECT_EQ(kCap, tracker_->images_pending_invalidation().size());
  EXPECT_EQ(kCap + 2u, image_controller_.decodes_requested().size());
  EXPECT_TRUE(tracker_->ShouldCheckerImage(thumbs[1], WhichTree::PENDING_TREE));

  // Draining all remaining pending invalidations on the sync tree drops below
  // the cap and resumes the final queued decode.
  const PaintImageIdFlatSet sync_invalidated =
      tracker_->TakeImagesToInvalidateOnSyncTree();
  EXPECT_EQ(kCap, sync_invalidated.size());
  tracker_->DidActivateSyncTree();
  base::RunLoop().RunUntilIdle();

  EXPECT_EQ(kCap + 3u, image_controller_.decodes_requested().size());
  EXPECT_EQ(1u, tracker_->images_pending_invalidation().size());

  // Pruning the final image clears oldest_pending_invalidation_time() and
  // releases the last lock.
  tracker_->PruneUnreferencedPendingInvalidations(
      [](PaintImage::Id) { return false; });
  EXPECT_FALSE(tracker_->HasPendingInvalidations());
  EXPECT_TRUE(tracker_->oldest_pending_invalidation_time().is_null());
  EXPECT_EQ(0, image_controller_.num_of_locked_images());
}

}  // namespace
}  // namespace cc::cobalt
