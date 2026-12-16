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

#include "cc/paint/cobalt_in_process_image_registry.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include "base/check.h"
#include "base/functional/bind.h"
#include "base/synchronization/waitable_event.h"
#include "base/test/gtest_util.h"
#include "base/threading/platform_thread.h"
#include "base/threading/simple_thread.h"
#include "base/threading/thread.h"
#include "cc/paint/image_transfer_cache_entry.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "third_party/skia/include/core/SkColor.h"
#include "third_party/skia/include/core/SkImage.h"
#include "third_party/skia/include/core/SkImageInfo.h"
#include "third_party/skia/include/core/SkPixmap.h"

namespace cc {
namespace {

sk_sp<SkImage> MakeSolidRasterImage(SkColor color) {
  SkBitmap bitmap;
  bitmap.allocN32Pixels(4, 4);
  bitmap.eraseColor(color);
  return SkImages::RasterFromBitmap(bitmap);
}

struct ImageReleaseTracker {
  std::atomic<base::PlatformThreadId> release_thread_id{base::kInvalidThreadId};
  base::WaitableEvent released_event;
  std::unique_ptr<uint32_t[]> pixels;
};

void OnImageReleased(const void* /*pixels*/, void* context) {
  auto* tracker = static_cast<ImageReleaseTracker*>(context);
  tracker->release_thread_id.store(base::PlatformThread::CurrentId(),
                                   std::memory_order_release);
  tracker->released_event.Signal();
}

// Verifies basic GPU image publication, acquisition, and expected-image-guarded
// unregistration so a stale entry from another decoder cannot evict a newer
// texture registered under the same numeric ID.
TEST(CobaltInProcessImageRegistryTest,
     RegisterAcquireAndExpectedImageGuardedUnregister) {
  auto& registry = CobaltInProcessImageRegistry::GetInstance();
  const size_t initial_size = registry.size_for_testing();
  constexpr uint32_t kEntryId = 5001u;

  sk_sp<SkImage> image_a = MakeSolidRasterImage(SK_ColorRED);
  sk_sp<SkImage> image_b = MakeSolidRasterImage(SK_ColorGREEN);

  registry.Register(kEntryId, image_a);
  EXPECT_TRUE(registry.Contains(kEntryId));
  EXPECT_EQ(initial_size + 1u, registry.size_for_testing());

  {
    auto scoped = registry.Acquire(kEntryId);
    ASSERT_TRUE(scoped);
    EXPECT_EQ(image_a.get(), scoped.image().get());
  }

  // Replacing with image_b updates the entry; unregistering with stale image_a
  // must be ignored.
  registry.Register(kEntryId, image_b);
  registry.Unregister(kEntryId, image_a.get());
  EXPECT_TRUE(registry.Contains(kEntryId));
  {
    auto scoped = registry.Acquire(kEntryId);
    ASSERT_TRUE(scoped);
    EXPECT_EQ(image_b.get(), scoped.image().get());
  }

  // Unregistering with the current image_b removes the entry cleanly.
  registry.Unregister(kEntryId, image_b.get());
  EXPECT_FALSE(registry.Contains(kEntryId));
  EXPECT_EQ(initial_size, registry.size_for_testing());
}

// Verifies that ScopedRegistration RAII handles registration, in-place image
// updates (matching ServiceImageTransferCacheEntry::EnsureMips()), move
// construction, move assignment, and automatic unregistration on destruction.
TEST(CobaltInProcessImageRegistryTest,
     ScopedRegistrationHandlesUpdateMoveAndDestruction) {
  auto& registry = CobaltInProcessImageRegistry::GetInstance();
  const size_t initial_size = registry.size_for_testing();
  constexpr uint32_t kEntryId1 = 5002u;
  constexpr uint32_t kEntryId2 = 5003u;

  sk_sp<SkImage> unmipped = MakeSolidRasterImage(SK_ColorRED);
  sk_sp<SkImage> mipped = MakeSolidRasterImage(SK_ColorBLUE);
  sk_sp<SkImage> other_image = MakeSolidRasterImage(SK_ColorYELLOW);

  {
    CobaltInProcessImageRegistry::ScopedRegistration reg1;
    reg1.Register(kEntryId1, unmipped);
    EXPECT_TRUE(registry.Contains(kEntryId1));

    // In-place update replaces the stored SkImage (as in EnsureMips()).
    reg1.UpdateImage(mipped);
    {
      auto scoped = registry.Acquire(kEntryId1);
      ASSERT_TRUE(scoped);
      EXPECT_EQ(mipped.get(), scoped.image().get());
    }

    // Move construction transfers ownership without unregistering.
    CobaltInProcessImageRegistry::ScopedRegistration reg_moved(std::move(reg1));
    EXPECT_TRUE(registry.Contains(kEntryId1));
    EXPECT_EQ(CobaltInProcessImageRegistry::kInvalidEntryId, reg1.entry_id());

    // Move assignment unregisters the destination's prior entry before adopting
    // the moved source.
    CobaltInProcessImageRegistry::ScopedRegistration reg2;
    reg2.Register(kEntryId2, other_image);
    EXPECT_TRUE(registry.Contains(kEntryId2));

    reg2 = std::move(reg_moved);
    EXPECT_FALSE(registry.Contains(kEntryId2));
    EXPECT_TRUE(registry.Contains(kEntryId1));
  }

  EXPECT_FALSE(registry.Contains(kEntryId1));
  EXPECT_FALSE(registry.Contains(kEntryId2));
  EXPECT_EQ(initial_size, registry.size_for_testing());
}

// Verifies that ServiceImageTransferCacheEntry registers via
// RegisterInProcessImageIfApplicable() and unregisters automatically on move
// overwrite and destruction without needing external unregister hooks.
TEST(CobaltInProcessImageRegistryTest,
     ServiceImageTransferCacheEntryRaiiUnregistersOnMoveAndDestroy) {
  auto& registry = CobaltInProcessImageRegistry::GetInstance();
  const size_t initial_size = registry.size_for_testing();
  constexpr uint32_t kEntryId1 = 5004u;
  constexpr uint32_t kEntryId2 = 5005u;

  auto make_deserialized_entry = [](SkColor color) {
    SkBitmap bitmap;
    bitmap.allocN32Pixels(4, 4);
    bitmap.eraseColor(color);
    SkPixmap pixmap;
    EXPECT_TRUE(bitmap.peekPixels(&pixmap));
    ClientImageTransferCacheEntry::Image client_image(&pixmap);
    ClientImageTransferCacheEntry client_entry(client_image,
                                               /*needs_mips=*/false);
    std::vector<uint8_t> data(client_entry.SerializedSize());
    EXPECT_TRUE(client_entry.Serialize(data));

    ServiceImageTransferCacheEntry service_entry;
    EXPECT_TRUE(service_entry.Deserialize(/*gr_context=*/nullptr,
                                          /*graphite_recorder=*/nullptr, data));
    return service_entry;
  };

  {
    ServiceImageTransferCacheEntry entry1 =
        make_deserialized_entry(SK_ColorRED);
    // Without calling RegisterInProcessImageIfApplicable (OFF-mode default),
    // the registry remains untouched.
    EXPECT_EQ(initial_size, registry.size_for_testing());

    entry1.RegisterInProcessImageIfApplicable(kEntryId1);
    EXPECT_TRUE(registry.Contains(kEntryId1));

    ServiceImageTransferCacheEntry entry2 =
        make_deserialized_entry(SK_ColorGREEN);
    entry2.RegisterInProcessImageIfApplicable(kEntryId2);
    EXPECT_TRUE(registry.Contains(kEntryId2));

    // Move-assigning entry2 into entry1 unregisters kEntryId1 and retains
    // kEntryId2.
    entry1 = std::move(entry2);
    EXPECT_FALSE(registry.Contains(kEntryId1));
    EXPECT_TRUE(registry.Contains(kEntryId2));
  }

  // Destroying entry1 unregisters kEntryId2 automatically.
  EXPECT_FALSE(registry.Contains(kEntryId2));
  EXPECT_EQ(initial_size, registry.size_for_testing());
}

// Verifies that when a Viz display thread acquires a GPU-registered SkImage and
// the GPU transfer cache evicts that entry before Viz drops its
// ScopedInProcessImage, the final SkImage unref is posted back onto the
// registering GPU thread rather than executing on the Viz thread.
TEST(CobaltInProcessImageRegistryTest,
     EvictedScopedInProcessImageReleasesOnRegisteringGpuThread) {
  base::Thread gpu_thread("TestGpuRegistryThread");
  ASSERT_TRUE(gpu_thread.Start());

  constexpr uint32_t kEntryId = 5006u;
  auto tracker = std::make_unique<ImageReleaseTracker>();
  tracker->pixels = std::make_unique<uint32_t[]>(4 * 4);

  base::PlatformThreadId gpu_thread_id = base::kInvalidThreadId;
  const SkImage* raw_ptr = nullptr;
  base::WaitableEvent registered;
  gpu_thread.task_runner()->PostTask(
      FROM_HERE,
      base::BindOnce(
          [](uint32_t entry_id, ImageReleaseTracker* tracker_ptr,
             base::PlatformThreadId* out_tid, const SkImage** out_raw_ptr,
             base::WaitableEvent* done) {
            *out_tid = base::PlatformThread::CurrentId();
            SkImageInfo info = SkImageInfo::MakeN32Premul(4, 4);
            SkPixmap pixmap(info, tracker_ptr->pixels.get(), 4 * 4);
            sk_sp<SkImage> image = SkImages::RasterFromPixmap(
                pixmap, &OnImageReleased, tracker_ptr);
            *out_raw_ptr = image.get();
            CobaltInProcessImageRegistry::GetInstance().Register(
                entry_id, std::move(image));
            done->Signal();
          },
          kEntryId, tracker.get(), &gpu_thread_id, &raw_ptr, &registered));
  registered.Wait();
  ASSERT_NE(gpu_thread_id, base::PlatformThread::CurrentId());

  // Acquire on the test (Viz) thread, then evict on the GPU thread.
  auto scoped = CobaltInProcessImageRegistry::GetInstance().Acquire(kEntryId);
  ASSERT_TRUE(scoped);

  base::WaitableEvent evicted;
  gpu_thread.task_runner()->PostTask(
      FROM_HERE, base::BindOnce(
                     [](uint32_t entry_id, const SkImage* expected,
                        base::WaitableEvent* done) {
                       CobaltInProcessImageRegistry::GetInstance().Unregister(
                           entry_id, expected);
                       done->Signal();
                     },
                     kEntryId, base::Unretained(raw_ptr), &evicted));
  evicted.Wait();

  // Dropping |scoped| on this non-GPU thread must bounce final SkImage
  // destruction back to gpu_thread.
  EXPECT_FALSE(tracker->released_event.IsSignaled());
  scoped.Reset();

  tracker->released_event.Wait();
  EXPECT_EQ(gpu_thread_id,
            tracker->release_thread_id.load(std::memory_order_acquire));
  gpu_thread.Stop();
}

// Verifies that registering an image from a thread without a default
// SingleThreadTaskRunner cannot insert an entry with a null GPU task runner
// (which would allow deferred release on the Viz thread).
TEST(CobaltInProcessImageRegistryTest,
     RegisterRejectsThreadWithoutDefaultTaskRunner) {
  // CCTestSuite installs a suite-wide TaskEnvironment on the main thread, so
  // exercise registration on a bare SimpleThread with no default task runner.
#if DCHECK_IS_ON() && defined(GTEST_HAS_DEATH_TEST)
  EXPECT_DCHECK_DEATH({
    class BareThread final : public base::SimpleThread {
     public:
      BareThread() : base::SimpleThread("NoTaskRunnerThread") {}
      void Run() override {
        CHECK(!base::SingleThreadTaskRunner::HasCurrentDefault());
        CobaltInProcessImageRegistry::GetInstance().Register(
            5007u, MakeSolidRasterImage(SK_ColorMAGENTA));
      }
    };
    BareThread thread;
    thread.Start();
    thread.Join();
  });
#elif !DCHECK_IS_ON()
  class BareThread final : public base::SimpleThread {
   public:
    BareThread() : base::SimpleThread("NoTaskRunnerThread") {}
    void Run() override {
      CHECK(!base::SingleThreadTaskRunner::HasCurrentDefault());
      registered = CobaltInProcessImageRegistry::GetInstance().Register(
          5007u, MakeSolidRasterImage(SK_ColorMAGENTA));
    }
    bool registered = true;
  };
  BareThread thread;
  thread.Start();
  thread.Join();
  EXPECT_FALSE(thread.registered);
  EXPECT_FALSE(CobaltInProcessImageRegistry::GetInstance().Contains(5007u));
#else
  GTEST_SKIP() << "Death tests for DCHECK are unsupported on this platform.";
#endif
}

}  // namespace
}  // namespace cc
