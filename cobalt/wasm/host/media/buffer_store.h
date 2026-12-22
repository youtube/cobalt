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

// Host-side media sample buffer pool owned by a WasmEnv. Stores opaque guest
// byte buffers referenced by Players when submitting samples to Starboard.
class BufferStore final : public WasmResource {
 public:
  static constexpr WasmResourceType kType = WasmResourceType::kBufferStore;

  // Immutable ref-counted byte buffer backed by the media allocator (or heap
  // fallback). Referenced by the store and in-flight Player samples on the
  // instance thread only.
  class Buffer : public base::RefCounted<Buffer> {
   public:
    // Copies non-empty `data` into the media allocator, or heap if unavailable.
    explicit Buffer(base::span<const uint8_t> data);

    // False if media allocation failed.
    bool is_valid() const {
      return media_memory_ !=
                 ::media::DecoderBuffer::Allocator::kInvalidHandle ||
             !heap_memory_.empty();
    }

    // Address passed to Starboard for samples (and returned on deallocation).
    const void* data() const;
    size_t size() const { return size_; }

   private:
    friend class base::RefCounted<Buffer>;

    ~Buffer();

    const size_t size_;
    ::media::DecoderBuffer::Allocator::Handle media_memory_ =
        ::media::DecoderBuffer::Allocator::kInvalidHandle;
    base::HeapArray<uint8_t> heap_memory_;
  };

  // Looks up a BufferStore by handle, logging an error and returning null if
  // invalid. Players retain the WeakPtr to detect store destruction.
  static base::WeakPtr<BufferStore> GetBufferStore(
      WasmEnv& env,
      CobaltRuntimeHandle store_handle);

  // Makes a store that holds at most `max_size` bytes of buffers. The guest
  // chooses `max_size`; it is not checked against the platform's buffer
  // budgets. If is_valid() is true, register with WasmEnv::AddResource().
  explicit BufferStore(int32_t max_size);
  ~BufferStore() override;

  // False if `max_size <= 0`.
  bool is_valid() const { return max_size_ > 0; }

  // Adds buffers in order, stopping at the first empty buffer, allocation
  // failure, or when capacity / `ids` limits are reached.
  uint32_t AddBuffers(base::span<const guest::CobaltBufferStoreBuffer> buffers,
                      base::span<CobaltBufferStoreBufferId> ids);
  void RemoveBuffers(base::span<const CobaltBufferStoreBufferId> ids);
  int32_t GetBytesInUse() const;

  scoped_refptr<Buffer> GetBuffer(CobaltBufferStoreBufferId id) const;

 private:
  bool HasRoomFor(size_t size) const;
  CobaltBufferStoreBufferId Insert(scoped_refptr<Buffer> buffer);

  // 0 if invalid.
  size_t max_size_ = 0;
  size_t bytes_in_use_ = 0;
  // Indexed by buffer ID. Entry 0 is unused; other null entries are free and
  // listed in `free_ids_`.
  std::vector<scoped_refptr<Buffer>> buffers_;
  std::vector<CobaltBufferStoreBufferId> free_ids_;

  base::WeakPtrFactory<BufferStore> weak_factory_{this};
};

}  // namespace cobalt::wasm

#endif  // COBALT_WASM_HOST_MEDIA_BUFFER_STORE_H_
