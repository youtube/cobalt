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

#ifndef CC_PAINT_COBALT_IN_PROCESS_IMAGE_REGISTRY_H_
#define CC_PAINT_COBALT_IN_PROCESS_IMAGE_REGISTRY_H_

#include <stddef.h>
#include <stdint.h>

#include <atomic>

#include "base/containers/flat_map.h"
#include "base/functional/callback.h"
#include "base/memory/scoped_refptr.h"
#include "base/no_destructor.h"
#include "base/synchronization/lock.h"
#include "base/task/single_thread_task_runner.h"
#include "base/thread_annotations.h"
#include "cc/paint/paint_export.h"
#include "third_party/skia/include/core/SkRefCnt.h"

class SkImage;

namespace cc {

// Process-local thread-safe registry exposing GPU-uploaded transfer-cache
// SkImages from the GPU thread to Viz display replay when Cobalt direct
// PictureDrawQuad rendering is active in single-process mode.
class CC_PAINT_EXPORT CobaltInProcessImageRegistry {
 public:
  static constexpr uint32_t kInvalidEntryId = static_cast<uint32_t>(-1);
  // Invoked on the registering GPU task runner before dropping a
  // texture-backed SkImage. Must return true if the owning graphics context is
  // current (or already lost/abandoned and safe to release without GL calls),
  // and false if the context is unavailable or cannot be made current.
  using MakeCurrentCallback = base::RepeatingCallback<bool()>;

  // Scoped strong reference to a registered SkImage acquired by a display
  // thread. On destruction, drops its refcount on the caller thread only when
  // the registry still holds the same SkImage; otherwise posts the final drop
  // back to the registering GPU task runner.
  class CC_PAINT_EXPORT ScopedInProcessImage {
   public:
    ScopedInProcessImage();
    ScopedInProcessImage(
        uint32_t entry_id,
        sk_sp<SkImage> image,
        scoped_refptr<base::SingleThreadTaskRunner> gpu_task_runner,
        MakeCurrentCallback make_current_cb = {});
    ScopedInProcessImage(ScopedInProcessImage&& other) noexcept;
    ScopedInProcessImage& operator=(ScopedInProcessImage&& other) noexcept;
    ScopedInProcessImage(const ScopedInProcessImage&) = delete;
    ScopedInProcessImage& operator=(const ScopedInProcessImage&) = delete;
    ~ScopedInProcessImage();

    explicit operator bool() const { return static_cast<bool>(image_); }
    const sk_sp<SkImage>& image() const { return image_; }
    void Reset();

   private:
    uint32_t entry_id_ = kInvalidEntryId;
    sk_sp<SkImage> image_;
    scoped_refptr<base::SingleThreadTaskRunner> gpu_task_runner_;
    MakeCurrentCallback make_current_cb_;
  };

  // RAII token held by a producer (e.g. ServiceTransferCache when in-process
  // image registration is enabled) so readers such as GpuImageDecodeCache can
  // tell whether this registry is actively populated without duplicating
  // feature/switch/DRDC checks.
  class CC_PAINT_EXPORT ScopedProducer {
   public:
    ScopedProducer();
    ScopedProducer(ScopedProducer&& other) noexcept;
    ScopedProducer& operator=(ScopedProducer&& other) noexcept;
    ScopedProducer(const ScopedProducer&) = delete;
    ScopedProducer& operator=(const ScopedProducer&) = delete;
    ~ScopedProducer();

    void Reset();

   private:
    bool active_ = false;
  };

  // RAII handle owned by ServiceImageTransferCacheEntry to unregister on
  // destruction, eviction, move-overwrite, or cache teardown without requiring
  // per-eviction-site hooks in ServiceTransferCache.
  class CC_PAINT_EXPORT ScopedRegistration {
   public:
    ScopedRegistration();
    ScopedRegistration(ScopedRegistration&& other) noexcept;
    ScopedRegistration& operator=(ScopedRegistration&& other) noexcept;
    ScopedRegistration(const ScopedRegistration&) = delete;
    ScopedRegistration& operator=(const ScopedRegistration&) = delete;
    ~ScopedRegistration();

    void Register(uint32_t entry_id,
                  const sk_sp<SkImage>& image,
                  MakeCurrentCallback make_current_cb = {});
    void UpdateImage(const sk_sp<SkImage>& image);
    void Reset();

    uint32_t entry_id() const { return entry_id_; }

   private:
    uint32_t entry_id_ = kInvalidEntryId;
    uintptr_t expected_image_key_ = 0;
    MakeCurrentCallback make_current_cb_;
  };

  static CobaltInProcessImageRegistry& GetInstance();

  CobaltInProcessImageRegistry(const CobaltInProcessImageRegistry&) = delete;
  CobaltInProcessImageRegistry& operator=(const CobaltInProcessImageRegistry&) =
      delete;

  // Registers |image| under |entry_id| using the current thread's default
  // SingleThreadTaskRunner for deferred final release. Returns false (and
  // skips registration) if |image| is null, |entry_id| is invalid, or the
  // calling thread has no default SingleThreadTaskRunner.
  bool Register(uint32_t entry_id,
                sk_sp<SkImage> image,
                MakeCurrentCallback make_current_cb = {});
  // Removes |entry_id| only if the currently stored SkImage pointer matches
  // |expected_image|, preventing cross-decoder or stale-entry clobbering.
  void Unregister(uint32_t entry_id, const SkImage* expected_image);
  bool Contains(uint32_t entry_id) const;
  bool IsActive() const;
  uint64_t eviction_generation() const;
  ScopedInProcessImage Acquire(uint32_t entry_id);

  void ReleaseScopedRef(
      uint32_t entry_id,
      sk_sp<SkImage> image,
      scoped_refptr<base::SingleThreadTaskRunner> gpu_task_runner,
      MakeCurrentCallback make_current_cb = {});

  size_t size_for_testing() const;

 private:
  friend class base::NoDestructor<CobaltInProcessImageRegistry>;

  struct Entry {
    Entry();
    Entry(sk_sp<SkImage> image,
          scoped_refptr<base::SingleThreadTaskRunner> gpu_task_runner,
          MakeCurrentCallback make_current_cb);
    Entry(Entry&& other) noexcept;
    Entry& operator=(Entry&& other) noexcept;
    ~Entry();

    sk_sp<SkImage> image;
    scoped_refptr<base::SingleThreadTaskRunner> gpu_task_runner;
    MakeCurrentCallback make_current_cb;
  };

  CobaltInProcessImageRegistry();
  ~CobaltInProcessImageRegistry();

  void UnregisterByKey(uint32_t entry_id, uintptr_t expected_image_key);
  static void ReleaseImageOnGpuThread(
      sk_sp<SkImage> image,
      scoped_refptr<base::SingleThreadTaskRunner> gpu_task_runner,
      MakeCurrentCallback make_current_cb);

  std::atomic<uint32_t> active_producers_{0};
  std::atomic<uint64_t> eviction_generation_{0};
  mutable base::Lock lock_;
  base::flat_map<uint32_t, Entry> entries_ GUARDED_BY(lock_);
};

}  // namespace cc

#endif  // CC_PAINT_COBALT_IN_PROCESS_IMAGE_REGISTRY_H_
