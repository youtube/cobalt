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

#include "cobalt/wasm/host/media/buffer_store.h"

#include <atomic>
#include <utility>

#include "base/check.h"
#include "base/compiler_specific.h"
#include "base/logging.h"
#include "media/base/demuxer_stream.h"
#include "media/base/starboard/sbmedia_interface.h"
#include "starboard/media.h"

namespace cobalt::wasm {

namespace {

// Total bytes reserved across all live BufferStores in the process.
std::atomic<int64_t> g_reserved_size{0};

constexpr uint32_t kSlotIndexBits = 20;
constexpr uint32_t kMaxSlotCount = 1u << kSlotIndexBits;
constexpr uint32_t kMaxSlotGeneration = (1u << (32 - kSlotIndexBits)) - 1;

// BufferStore does not know whether a buffer holds audio or video.
constexpr ::media::DemuxerStream::Type kAllocatorStreamType =
    ::media::DemuxerStream::UNKNOWN;

struct VideoProbe {
  const char* mime;
  SbMediaVideoCodec codec;
  int width;
  int height;
  int bits_per_pixel;
};

// Ordered largest-to-smallest budget; codec strings match
// starboard/nplb/media_can_play_mime_and_key_system_test.cc.
constexpr VideoProbe kVideoProbes[] = {
    // 8K.
    {"video/mp4; codecs=\"av01.0.17M.10.0.110.09.16.09.0\"; width=7680; "
     "height=4320",
     kSbMediaVideoCodecAv1, 7680, 4320, 10},
    {"video/mp4; codecs=\"av01.0.16M.08\"; width=7680; height=4320",
     kSbMediaVideoCodecAv1, 7680, 4320, 8},
    // 4K 10-bit (HDR).
    {"video/mp4; codecs=\"av01.0.13M.10.0.110.09.16.09.0\"; width=3840; "
     "height=2160",
     kSbMediaVideoCodecAv1, 3840, 2160, 10},
    {"video/webm; codecs=\"vp09.02.51.10.01.09.16.09.00\"; width=3840; "
     "height=2160",
     kSbMediaVideoCodecVp9, 3840, 2160, 10},
    // 4K 8-bit.
    {"video/mp4; codecs=\"av01.0.12M.08\"; width=3840; height=2160",
     kSbMediaVideoCodecAv1, 3840, 2160, 8},
    {"video/webm; codecs=\"vp9\"; width=3840; height=2160",
     kSbMediaVideoCodecVp9, 3840, 2160, 8},
};

// Returns Starboard's audio budget plus the video budget for the highest
// supported profile in `kVideoProbes` (falling back to 1080p H.264).
int64_t FindPlatformMaxSize() {
  ::media::SbMediaInterface* sb_media = ::media::GetSbMediaInterface();
  const int64_t audio_budget = sb_media->GetAudioBufferBudget();
  for (const VideoProbe& probe : kVideoProbes) {
    if (sb_media->CanPlayMimeAndKeySystem(probe.mime, "") ==
        kSbMediaSupportTypeProbably) {
      return audio_budget +
             sb_media->GetVideoBufferBudget(probe.codec, probe.width,
                                            probe.height, probe.bits_per_pixel);
    }
  }
  return audio_budget +
         sb_media->GetVideoBufferBudget(kSbMediaVideoCodecH264, 1920, 1080, 8);
}

int64_t GetPlatformMaxSize() {
  static const int64_t platform_max_size = FindPlatformMaxSize();
  return platform_max_size;
}

}  // namespace

BufferStore::Buffer::Buffer(base::span<const uint8_t> data)
    : size_(data.size()) {
  DCHECK(!data.empty());
  ::media::DecoderBuffer::Allocator* allocator =
      ::media::DecoderBuffer::Allocator::Get();
  if (!allocator) {
    // Fallback when kCobaltDisableDecoderBufferAllocator is enabled.
    heap_memory_ = base::HeapArray<uint8_t>::CopiedFrom(data);
    return;
  }
  media_memory_ = allocator->Allocate(kAllocatorStreamType, data.size());
  if (media_memory_ != ::media::DecoderBuffer::Allocator::kInvalidHandle) {
    // SAFETY: Allocate() returned `data.size()` writable bytes at the handle.
    UNSAFE_BUFFERS(
        base::span(reinterpret_cast<uint8_t*>(media_memory_), data.size()))
        .copy_from(data);
  }
}

BufferStore::Buffer::~Buffer() {
  if (media_memory_ != ::media::DecoderBuffer::Allocator::kInvalidHandle) {
    ::media::DecoderBuffer::Allocator* allocator =
        ::media::DecoderBuffer::Allocator::Get();
    CHECK(allocator);
    allocator->Free(kAllocatorStreamType, media_memory_, size_);
  }
}

const void* BufferStore::Buffer::data() const {
  return media_memory_ != ::media::DecoderBuffer::Allocator::kInvalidHandle
             ? reinterpret_cast<const void*>(media_memory_)
             : heap_memory_.data();
}

// static
base::WeakPtr<BufferStore> BufferStore::GetBufferStore(
    WasmEnv& env,
    CobaltRuntimeHandle store_handle) {
  auto* store = static_cast<BufferStore*>(env.GetResource(store_handle, kType));
  if (!store) {
    LOG(ERROR) << "buffer_store: " << store_handle
               << " is not the handle of a buffer store.";
    return nullptr;
  }
  return store->weak_factory_.GetWeakPtr();
}

BufferStore::BufferStore(int32_t max_size) : WasmResource(kType) {
  if (max_size <= 0) {
    LOG(ERROR) << "buffer_store: the size of a store is more than 0, and not "
               << max_size << ".";
    return;
  }
  const int64_t platform_max_size = GetPlatformMaxSize();
  const int64_t reserved = g_reserved_size.fetch_add(max_size);
  if (reserved + max_size > platform_max_size) {
    g_reserved_size.fetch_sub(max_size);
    LOG(ERROR) << "buffer_store: no room for a store of " << max_size
               << " bytes: the platform allows " << platform_max_size
               << " bytes for all the stores together, and " << reserved
               << " are taken.";
    return;
  }
  max_size_ = static_cast<size_t>(max_size);
}

BufferStore::~BufferStore() {
  g_reserved_size.fetch_sub(static_cast<int64_t>(max_size_));
}

uint32_t BufferStore::AddBuffers(
    base::span<const guest::CobaltBufferStoreBuffer> buffers,
    base::span<CobaltBufferStoreBufferId> ids) {
  uint32_t added = 0;
  for (const guest::CobaltBufferStoreBuffer& buffer : buffers) {
    if (added == ids.size()) {
      break;
    }
    // Validate and read before writing `ids` in case the guest overlapped them.
    const base::span<const uint8_t> data = buffer.data.get();
    // Starboard rejects empty samples.
    if (data.empty()) {
      break;
    }
    if (!HasRoomFor(data.size())) {
      break;
    }
    scoped_refptr<Buffer> stored = base::MakeRefCounted<Buffer>(data);
    if (!stored->is_valid()) {
      break;
    }
    ids[added++] = Insert(std::move(stored));
  }
  return added;
}

void BufferStore::RemoveBuffers(
    base::span<const CobaltBufferStoreBufferId> buffers) {
  for (CobaltBufferStoreBufferId id : buffers) {
    if (!GetBuffer(id)) {
      continue;
    }
    const uint32_t index = id & (kMaxSlotCount - 1);
    Slot& slot = slots_[index];
    // Account removal immediately; underlying memory stays alive while any
    // in-flight Player sample holds a reference.
    bytes_in_use_ -= slot.buffer->size();
    slot.buffer.reset();
    slot.generation =
        slot.generation == kMaxSlotGeneration ? 1 : slot.generation + 1;
    free_slots_.push_back(index);
  }
}

int32_t BufferStore::GetBytesInUse() const {
  return static_cast<int32_t>(bytes_in_use_);
}

scoped_refptr<BufferStore::Buffer> BufferStore::GetBuffer(
    CobaltBufferStoreBufferId id) const {
  const size_t index = id & (kMaxSlotCount - 1);
  if (index >= slots_.size()) {
    return nullptr;
  }
  const Slot& slot = slots_[index];
  if (slot.generation != id >> kSlotIndexBits) {
    return nullptr;
  }
  return slot.buffer;
}

bool BufferStore::HasRoomFor(size_t size) const {
  return size <= max_size_ - bytes_in_use_ &&
         (!free_slots_.empty() || slots_.size() < kMaxSlotCount);
}

CobaltBufferStoreBufferId BufferStore::Insert(scoped_refptr<Buffer> buffer) {
  uint32_t index;
  if (!free_slots_.empty()) {
    index = free_slots_.back();
    free_slots_.pop_back();
  } else {
    index = static_cast<uint32_t>(slots_.size());
    slots_.emplace_back();
  }
  Slot& slot = slots_[index];
  bytes_in_use_ += buffer->size();
  slot.buffer = std::move(buffer);
  return uint32_t{slot.generation} << kSlotIndexBits | index;
}

}  // namespace cobalt::wasm
