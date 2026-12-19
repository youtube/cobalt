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

#ifndef COBALT_WASM_HOST_MEDIA_BUFFER_STORE_H_
#define COBALT_WASM_HOST_MEDIA_BUFFER_STORE_H_

#include <stddef.h>
#include <stdint.h>

#include <vector>

#include "base/containers/heap_array.h"
#include "base/containers/span.h"
#include "base/memory/ref_counted.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "cobalt/wasm/gen/host/buffer_store_host.h"
#include "cobalt/wasm/gen/host/runtime_host.h"
#include "cobalt/wasm/host/core/wasm_env.h"
#include "cobalt/wasm/host/core/wasm_resource.h"
#include "media/base/decoder_buffer.h"

namespace cobalt::wasm {

// A buffer store of buffer_store.widl: bytes that the guest has added. It
// does not know what they are for: a player makes samples of them. The env
// of the instance owns it, as a resource: create() gives it to the env, and
// destroy() removes it.
class BufferStore final : public WasmResource {
 public:
  static constexpr WasmResourceType kType = WasmResourceType::kBufferStore;

  // A buffer: bytes, in memory of the media allocator. It does not change
  // once it is made. The store has a reference, and so has each sample of a
  // player that was written with the buffer: a reference is taken and let go
  // on the instance's thread only.
  class Buffer : public base::RefCounted<Buffer> {
   public:
    // Copies `data`, which is not empty, into memory of the media allocator,
    // or of the heap if the process has no media allocator.
    explicit Buffer(base::span<const uint8_t> data);

    // False if the media allocator gave no memory for the buffer.
    bool is_valid() const {
      return media_memory_ !=
                 ::media::DecoderBuffer::Allocator::kInvalidHandle ||
             !heap_memory_.empty();
    }
    // The address of the bytes: what Starboard is given for a sample, and
    // what it gives back when it has done with the sample. The buffer is
    // valid.
    const void* data() const;
    // How many bytes the buffer has: what it counts for in its store.
    size_t size() const { return size_; }

   private:
    friend class base::RefCounted<Buffer>;

    // Gives the memory of the media allocator back.
    ~Buffer();

    const size_t size_;
    // The bytes of the buffer are `size_` bytes at `media_memory_`, which is
    // their address in memory of the media allocator, or they are
    // `heap_memory_`. A buffer that is not valid has neither.
    ::media::DecoderBuffer::Allocator::Handle media_memory_ =
        ::media::DecoderBuffer::Allocator::kInvalidHandle;
    base::HeapArray<uint8_t> heap_memory_;
  };

  // The buffer store with `store_handle`. Null, with a line in the log, if it
  // is not the handle of a buffer store: the guest can give any number. A
  // player keeps the result: it is null from when the store is destroyed.
  static base::WeakPtr<BufferStore> GetBufferStore(
      WasmEnv& env,
      CobaltRuntimeHandle store_handle);

  // Reserves `max_size` bytes of what the platform allows for all the stores
  // of the process together: the audio buffer budget of Starboard, and its
  // video buffer budget for the largest video that the device plays. If
  // is_valid() is true, the caller gives the object to an env, with
  // AddResource().
  explicit BufferStore(int32_t max_size);
  // Gives the reserved bytes back.
  ~BufferStore() override;

  // False if `max_size` was not more than 0, or more than the platform has
  // left.
  bool is_valid() const { return max_size_ > 0; }

  // The imports of buffer_store.widl, one for one. An add stops at the first
  // buffer that the store has no room or no slot for, or that is empty.
  uint32_t AddBuffers(base::span<const guest::CobaltBufferStoreBuffer> buffers,
                      base::span<CobaltBufferStoreBufferId> ids);
  void RemoveBuffers(base::span<const CobaltBufferStoreBufferId> buffers);
  int32_t GetBytesInUse() const;

  // For a player: the buffer with `id`, or null.
  scoped_refptr<Buffer> GetBuffer(CobaltBufferStoreBufferId id) const;

 private:
  // The place of a buffer in the store. The id of a buffer has the index of
  // its slot in its low 20 bits, and the generation of the slot in its high
  // 12 bits, as a handle of the env has. So a store has at most 2^20
  // buffers, and to add, to find and to remove a buffer each takes the same
  // time, whatever the store has.
  struct Slot {
    // Null if the slot is free.
    scoped_refptr<Buffer> buffer;
    // Goes up when the buffer is removed: the id of an earlier buffer of the
    // slot has another generation, and finds nothing, until the generation
    // has been round all its 4,095 values. It is not 0, so an id is not 0.
    uint16_t generation = 1;
  };

  // Whether the store can take one more buffer, of `size` bytes.
  bool HasRoomFor(size_t size) const;
  // Puts `buffer` in a slot, and gives its id. The store has room for it.
  CobaltBufferStoreBufferId Insert(scoped_refptr<Buffer> buffer);

  // The most bytes of buffers that the store takes. 0 if it is not valid.
  size_t max_size_ = 0;
  // The bytes of the buffers that are in the store.
  size_t bytes_in_use_ = 0;
  std::vector<Slot> slots_;
  // The indexes of the slots that are free.
  std::vector<uint32_t> free_slots_;

  base::WeakPtrFactory<BufferStore> weak_factory_{this};
};

}  // namespace cobalt::wasm

#endif  // COBALT_WASM_HOST_MEDIA_BUFFER_STORE_H_
