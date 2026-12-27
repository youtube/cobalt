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

#include <utility>

#include "base/check.h"
#include "base/check_op.h"
#include "base/functional/bind.h"
#include "base/location.h"
#include "cc/paint/image_transfer_cache_entry.h"
#include "third_party/skia/include/core/SkImage.h"

namespace cc {

static_assert(CobaltInProcessImageRegistry::kInvalidEntryId ==
                  kInvalidImageTransferCacheEntryId,
              "Invalid transfer cache entry ID sentinels must match.");

CobaltInProcessImageRegistry::ScopedInProcessImage::ScopedInProcessImage() =
    default;

CobaltInProcessImageRegistry::ScopedInProcessImage::ScopedInProcessImage(
    uint32_t entry_id,
    sk_sp<SkImage> image,
    scoped_refptr<base::SingleThreadTaskRunner> gpu_task_runner,
    MakeCurrentCallback make_current_cb)
    : entry_id_(entry_id),
      image_(std::move(image)),
      gpu_task_runner_(std::move(gpu_task_runner)),
      make_current_cb_(std::move(make_current_cb)) {}

CobaltInProcessImageRegistry::ScopedInProcessImage::ScopedInProcessImage(
    ScopedInProcessImage&& other) noexcept
    : entry_id_(std::exchange(other.entry_id_, kInvalidEntryId)),
      image_(std::move(other.image_)),
      gpu_task_runner_(std::move(other.gpu_task_runner_)),
      make_current_cb_(std::move(other.make_current_cb_)) {}

CobaltInProcessImageRegistry::ScopedInProcessImage&
CobaltInProcessImageRegistry::ScopedInProcessImage::operator=(
    ScopedInProcessImage&& other) noexcept {
  if (this != &other) {
    Reset();
    entry_id_ = std::exchange(other.entry_id_, kInvalidEntryId);
    image_ = std::move(other.image_);
    gpu_task_runner_ = std::move(other.gpu_task_runner_);
    make_current_cb_ = std::move(other.make_current_cb_);
  }
  return *this;
}

CobaltInProcessImageRegistry::ScopedInProcessImage::~ScopedInProcessImage() {
  Reset();
}

void CobaltInProcessImageRegistry::ScopedInProcessImage::Reset() {
  if (!image_) {
    return;
  }
  const uint32_t id = std::exchange(entry_id_, kInvalidEntryId);
  CobaltInProcessImageRegistry::GetInstance().ReleaseScopedRef(
      id, std::move(image_), std::move(gpu_task_runner_),
      std::move(make_current_cb_));
}

CobaltInProcessImageRegistry::ScopedProducer::ScopedProducer() : active_(true) {
  auto& instance = CobaltInProcessImageRegistry::GetInstance();
  instance.active_producers_.fetch_add(1, std::memory_order_release);
  instance.eviction_generation_.fetch_add(1, std::memory_order_release);
}

CobaltInProcessImageRegistry::ScopedProducer::ScopedProducer(
    ScopedProducer&& other) noexcept
    : active_(std::exchange(other.active_, false)) {}

CobaltInProcessImageRegistry::ScopedProducer&
CobaltInProcessImageRegistry::ScopedProducer::operator=(
    ScopedProducer&& other) noexcept {
  if (this != &other) {
    Reset();
    active_ = std::exchange(other.active_, false);
  }
  return *this;
}

CobaltInProcessImageRegistry::ScopedProducer::~ScopedProducer() {
  Reset();
}

void CobaltInProcessImageRegistry::ScopedProducer::Reset() {
  if (!std::exchange(active_, false)) {
    return;
  }
  auto& instance = CobaltInProcessImageRegistry::GetInstance();
  const uint32_t prev =
      instance.active_producers_.fetch_sub(1, std::memory_order_acq_rel);
  DCHECK_GT(prev, 0u);
  instance.eviction_generation_.fetch_add(1, std::memory_order_release);
}

CobaltInProcessImageRegistry::ScopedRegistration::ScopedRegistration() =
    default;

CobaltInProcessImageRegistry::ScopedRegistration::ScopedRegistration(
    ScopedRegistration&& other) noexcept
    : entry_id_(std::exchange(other.entry_id_, kInvalidEntryId)),
      expected_image_key_(std::exchange(other.expected_image_key_, 0)),
      make_current_cb_(std::move(other.make_current_cb_)) {}

CobaltInProcessImageRegistry::ScopedRegistration&
CobaltInProcessImageRegistry::ScopedRegistration::operator=(
    ScopedRegistration&& other) noexcept {
  if (this != &other) {
    Reset();
    entry_id_ = std::exchange(other.entry_id_, kInvalidEntryId);
    expected_image_key_ = std::exchange(other.expected_image_key_, 0);
    make_current_cb_ = std::move(other.make_current_cb_);
  }
  return *this;
}

CobaltInProcessImageRegistry::ScopedRegistration::~ScopedRegistration() {
  Reset();
}

void CobaltInProcessImageRegistry::ScopedRegistration::Register(
    uint32_t entry_id,
    const sk_sp<SkImage>& image,
    MakeCurrentCallback make_current_cb) {
  if (!image || entry_id == kInvalidEntryId) {
    Reset();
    return;
  }
  if (entry_id_ != kInvalidEntryId && entry_id_ != entry_id) {
    Reset();
  }
  if (!CobaltInProcessImageRegistry::GetInstance().Register(entry_id, image,
                                                            make_current_cb)) {
    Reset();
    return;
  }
  entry_id_ = entry_id;
  expected_image_key_ = reinterpret_cast<uintptr_t>(image.get());
  make_current_cb_ = std::move(make_current_cb);
}

void CobaltInProcessImageRegistry::ScopedRegistration::UpdateImage(
    const sk_sp<SkImage>& image) {
  if (entry_id_ == kInvalidEntryId) {
    return;
  }
  if (!image) {
    Reset();
    return;
  }
  if (!CobaltInProcessImageRegistry::GetInstance().Register(entry_id_, image,
                                                            make_current_cb_)) {
    Reset();
    return;
  }
  expected_image_key_ = reinterpret_cast<uintptr_t>(image.get());
}

void CobaltInProcessImageRegistry::ScopedRegistration::Reset() {
  make_current_cb_.Reset();
  if (entry_id_ == kInvalidEntryId) {
    return;
  }
  const uint32_t id = std::exchange(entry_id_, kInvalidEntryId);
  const uintptr_t expected_key = std::exchange(expected_image_key_, 0);
  CobaltInProcessImageRegistry::GetInstance().UnregisterByKey(id, expected_key);
}

CobaltInProcessImageRegistry::Entry::Entry() = default;

CobaltInProcessImageRegistry::Entry::Entry(
    sk_sp<SkImage> image,
    scoped_refptr<base::SingleThreadTaskRunner> gpu_task_runner,
    MakeCurrentCallback make_current_cb)
    : image(std::move(image)),
      gpu_task_runner(std::move(gpu_task_runner)),
      make_current_cb(std::move(make_current_cb)) {}

CobaltInProcessImageRegistry::Entry::Entry(Entry&& other) noexcept = default;
CobaltInProcessImageRegistry::Entry&
CobaltInProcessImageRegistry::Entry::operator=(Entry&& other) noexcept =
    default;
CobaltInProcessImageRegistry::Entry::~Entry() = default;

// static
CobaltInProcessImageRegistry& CobaltInProcessImageRegistry::GetInstance() {
  static base::NoDestructor<CobaltInProcessImageRegistry> instance;
  return *instance;
}

CobaltInProcessImageRegistry::CobaltInProcessImageRegistry() = default;
CobaltInProcessImageRegistry::~CobaltInProcessImageRegistry() = default;

bool CobaltInProcessImageRegistry::Register(
    uint32_t entry_id,
    sk_sp<SkImage> image,
    MakeCurrentCallback make_current_cb) {
  if (!image || entry_id == kInvalidEntryId) {
    return false;
  }
  const bool has_task_runner =
      base::SingleThreadTaskRunner::HasCurrentDefault();
  DCHECK(has_task_runner)
      << "CobaltInProcessImageRegistry::Register requires a default "
         "SingleThreadTaskRunner so evicted images release on the GPU thread.";
  if (!has_task_runner) {
    return false;
  }
  scoped_refptr<base::SingleThreadTaskRunner> task_runner =
      base::SingleThreadTaskRunner::GetCurrentDefault();
  sk_sp<SkImage> replaced_image;
  scoped_refptr<base::SingleThreadTaskRunner> replaced_task_runner;
  MakeCurrentCallback replaced_make_current_cb;
  {
    base::AutoLock lock(lock_);
    auto it = entries_.find(entry_id);
    if (it != entries_.end()) {
      replaced_image = std::move(it->second.image);
      replaced_task_runner = std::move(it->second.gpu_task_runner);
      replaced_make_current_cb = std::move(it->second.make_current_cb);
      it->second.image = std::move(image);
      it->second.gpu_task_runner = std::move(task_runner);
      it->second.make_current_cb = std::move(make_current_cb);
    } else {
      entries_.emplace(entry_id, Entry(std::move(image), std::move(task_runner),
                                       std::move(make_current_cb)));
    }
  }
  if (replaced_image) {
    eviction_generation_.fetch_add(1, std::memory_order_release);
  }
  ReleaseImageOnGpuThread(std::move(replaced_image),
                          std::move(replaced_task_runner),
                          std::move(replaced_make_current_cb));
  return true;
}

void CobaltInProcessImageRegistry::Unregister(uint32_t entry_id,
                                              const SkImage* expected_image) {
  if (!expected_image) {
    return;
  }
  UnregisterByKey(entry_id, reinterpret_cast<uintptr_t>(expected_image));
}

void CobaltInProcessImageRegistry::UnregisterByKey(
    uint32_t entry_id,
    uintptr_t expected_image_key) {
  if (entry_id == kInvalidEntryId || expected_image_key == 0) {
    return;
  }
  sk_sp<SkImage> removed_image;
  scoped_refptr<base::SingleThreadTaskRunner> removed_task_runner;
  MakeCurrentCallback removed_make_current_cb;
  {
    base::AutoLock lock(lock_);
    auto it = entries_.find(entry_id);
    if (it != entries_.end() &&
        reinterpret_cast<uintptr_t>(it->second.image.get()) ==
            expected_image_key) {
      removed_image = std::move(it->second.image);
      removed_task_runner = std::move(it->second.gpu_task_runner);
      removed_make_current_cb = std::move(it->second.make_current_cb);
      entries_.erase(it);
    }
  }
  if (removed_image) {
    eviction_generation_.fetch_add(1, std::memory_order_release);
  }
  ReleaseImageOnGpuThread(std::move(removed_image),
                          std::move(removed_task_runner),
                          std::move(removed_make_current_cb));
}

bool CobaltInProcessImageRegistry::Contains(uint32_t entry_id) const {
  base::AutoLock lock(lock_);
  return entries_.contains(entry_id);
}

bool CobaltInProcessImageRegistry::IsActive() const {
  return active_producers_.load(std::memory_order_acquire) > 0;
}

uint64_t CobaltInProcessImageRegistry::eviction_generation() const {
  return eviction_generation_.load(std::memory_order_acquire);
}

CobaltInProcessImageRegistry::ScopedInProcessImage
CobaltInProcessImageRegistry::Acquire(uint32_t entry_id) {
  base::AutoLock lock(lock_);
  auto it = entries_.find(entry_id);
  if (it == entries_.end() || !it->second.image) {
    return ScopedInProcessImage();
  }
  return ScopedInProcessImage(entry_id, it->second.image,
                              it->second.gpu_task_runner,
                              it->second.make_current_cb);
}

void CobaltInProcessImageRegistry::ReleaseScopedRef(
    uint32_t entry_id,
    sk_sp<SkImage> image,
    scoped_refptr<base::SingleThreadTaskRunner> gpu_task_runner,
    MakeCurrentCallback make_current_cb) {
  if (!image) {
    return;
  }
  {
    base::AutoLock lock(lock_);
    auto it = entries_.find(entry_id);
    if (it != entries_.end() && it->second.image.get() == image.get()) {
      // The service transfer cache still holds a strong reference on the GPU
      // thread, so resetting under the lock only decrements refCnt (>= 2 ->
      // >= 1) and never destroys Ganesh proxies on the caller thread.
      image.reset();
      return;
    }
  }
  ReleaseImageOnGpuThread(std::move(image), std::move(gpu_task_runner),
                          std::move(make_current_cb));
}

size_t CobaltInProcessImageRegistry::size_for_testing() const {
  base::AutoLock lock(lock_);
  return entries_.size();
}

// static
void CobaltInProcessImageRegistry::ReleaseImageOnGpuThread(
    sk_sp<SkImage> image,
    scoped_refptr<base::SingleThreadTaskRunner> gpu_task_runner,
    MakeCurrentCallback make_current_cb) {
  if (!image) {
    return;
  }
  auto release_now = [](SkImage* raw, MakeCurrentCallback make_current) {
    // Ensure the owning SharedContextState is current before dropping a
    // texture-backed Ganesh SkImage so unbudgeted glDeleteTextures calls run in
    // the right GL context/share group. If the context is gone or cannot be
    // made current, intentionally leak the texture-backed SkImage instead of
    // deleting on an unrelated or null context.
    if (raw->isTextureBacked() && make_current && !make_current.Run()) {
      return;
    }
    sk_sp<SkImage> adopted(raw);
  };
  if (gpu_task_runner && !gpu_task_runner->BelongsToCurrentThread()) {
    // Transfer raw ownership into the closure so that if PostTask() fails
    // during GPU-thread shutdown (or the task is dropped unexecuted), a
    // texture-backed Ganesh SkImage is intentionally leaked rather than
    // destroyed on a non-GPU thread.
    SkImage* raw_image = image.release();
    if (!gpu_task_runner->PostTask(
            FROM_HERE, base::BindOnce(release_now, base::Unretained(raw_image),
                                      std::move(make_current_cb)))) {
      if (!raw_image->isTextureBacked()) {
        sk_sp<SkImage> adopted(raw_image);
      }
    }
    return;
  }
  release_now(image.release(), std::move(make_current_cb));
}

}  // namespace cc
