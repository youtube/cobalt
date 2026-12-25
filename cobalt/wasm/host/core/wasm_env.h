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

#ifndef COBALT_WASM_HOST_CORE_WASM_ENV_H_
#define COBALT_WASM_HOST_CORE_WASM_ENV_H_

#include <stddef.h>
#include <stdint.h>

#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include "base/check.h"
#include "base/compiler_specific.h"
#include "base/containers/span.h"
#include "base/memory/raw_span.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "base/task/single_thread_task_runner.h"
#include "cobalt/wasm/host/core/payload.h"
#include "cobalt/wasm/host/core/wasm_resource.h"

namespace cobalt::wasm {

class FetchBackend;
class WasmEnv;

// Weak pointer to a WasmEnv, invalidated on Fault() or destruction.
// May be copied and destroyed on any thread, but dereferenced only on the
// instance thread.
using WasmEnvPtr = base::WeakPtr<WasmEnv>;

// Host-side environment for a single Wasm guest instance (one active per
// thread). Manages guest memory access, payload transfer, and host resources.
class WasmEnv {
 public:
  struct GuestMemory {
    base::raw_span<uint8_t> bytes;
    // If true, the memory cannot grow and `bytes` stays valid for the env's
    // lifetime.
    bool is_fixed = false;
  };

  // Maximum guest memory size addressable by the host (2 GiB - 1), ensuring
  // all offsets and sizes fit in a signed 32-bit int.
  static constexpr size_t kMaxGuestMemorySize = 0x7FFFFFFF;

  virtual ~WasmEnv();

  // Returns the active env for the current thread, or nullptr if none exists
  // or the instance has faulted.
  static WasmEnv* Current() { return current_; }

  // Entry point for engine import bindings. Returns Current() and refreshes
  // the cached guest memory view if the memory can grow.
  // Note: relies on thread-local lookup rather than engine-supplied context,
  // so stale import functions from failed instantiations must not be exposed
  // to script.
  static WasmEnv* ForImport() {
    WasmEnv* env = current_;
    if (env && !env->guest_memory_.is_fixed) {
      env->RefreshGuestMemory();
    }
    return env;
  }

  // In-place views into guest memory, valid only until the current import
  // returns (guest memory may relocate when guest code runs). Out-of-bounds
  // accesses are guest bugs: they trigger Fault() and return nullptr or an
  // empty view; callers must check is_dead() to distinguish a fault from a
  // zero-length view. Alignment is DCHECK-only.

  template <typename T>
  T* GuestValue(uint32_t address) {
    static_assert(std::is_trivially_copyable_v<T>);
    DCHECK(address % alignof(T) == 0);
    return reinterpret_cast<T*>(GuestBytes(address, sizeof(T)));
  }

  // Zero-count arrays return empty without validating `address`.
  template <typename T>
  base::span<T> GuestArray(uint32_t address, uint32_t count) {
    static_assert(std::is_trivially_copyable_v<T>);
    if (count == 0) {
      return {};
    }
    DCHECK(address % alignof(T) == 0);
    // Multiply in 64 bits to avoid overflow.
    uint8_t* bytes = GuestBytes(address, uint64_t{count} * sizeof(T));
    if (!bytes) {
      return {};
    }
    // SAFETY: GuestBytes() verified `count * sizeof(T)` bytes are in bounds.
    return UNSAFE_BUFFERS(
        base::span<T>(reinterpret_cast<T*>(bytes), size_t{count}));
  }

  // Zero-length strings return empty without validating `address`. UTF-8 is
  // not validated.
  std::string_view GuestString(uint32_t address, uint32_t len) {
    if (len == 0) {
      return {};
    }
    const uint8_t* bytes = GuestBytes(address, len);
    return bytes ? std::string_view(reinterpret_cast<const char*>(bytes), len)
                 : std::string_view();
  }

  bool is_dead() const { return is_dead_; }

  // Reports a guest bug. Logs `message`, DCHECKs, marks the instance dead,
  // invalidates all WasmEnvPtrs, and posts a task to shut down and destroy
  // resources. Safe to call during an import or export because it does not
  // invoke engine or resource code synchronously. No-op if already dead.
  void Fault(std::string message);

  // The message of the fault that ended the instance; empty if the instance
  // has not faulted.
  const std::string& fault_message() const { return fault_message_; }

  // Takes ownership of `resource` and returns a non-zero handle (high 16 bits:
  // generation, low 16 bits: slot index). Faults and returns 0 if the table is
  // full (65,536 live resources) or the instance is already dead.
  uint32_t AddResource(std::unique_ptr<WasmResource> resource);

  // Returns the resource for `handle` if it exists and matches `type`, or
  // nullptr otherwise.
  WasmResource* GetResource(uint32_t handle, WasmResourceType type);

  // Destroys the resource for `handle` if it exists and matches `type`. Safe
  // for a resource to call on itself. Removing a resource that another one
  // still depends on (see AddResourceDependency()) is a guest bug: it faults,
  // and the resource stays until shutdown.
  void RemoveResource(uint32_t handle, WasmResourceType type);

  // Declares that the resource `dependent` uses the resource `dependency`
  // until `dependent` is removed. Both must be handles of live resources and
  // must differ: the caller checks them first, and anything else faults.
  // Dependencies must not form a cycle.
  void AddResourceDependency(uint32_t dependent, uint32_t dependency);

  const scoped_refptr<base::SingleThreadTaskRunner>& task_runner() const {
    return task_runner_;
  }

  bool IsOnInstanceThread() const {
    return task_runner_->RunsTasksInCurrentSequence();
  }

  // Returns the backend handling `fetch` requests, or nullptr if none was
  // provided (start() returns 0). Owned by the env; valid on the instance
  // thread for the env's lifetime.
  FetchBackend* fetch_backend() const { return fetch_backend_.get(); }
  const WasmEnvPtr& GetWeakPtr() const { return weak_this_; }

  // Host-to-guest payload transfer (at most one call in flight at a time).
  // Payloads fitting in `payload_capacity()` are written directly into the
  // guest's reusable buffer via StartPayloadWrite(); larger payloads are
  // deferred via KeepPayloadForTake() until the guest calls `take`.

  size_t payload_capacity() const { return payload_writer_.capacity(); }

  // Resets the reusable buffer writer for a new payload that fits in
  // `payload_capacity()`, refreshing guest memory first if it can grow.
  PayloadWriter& StartPayloadWrite() {
    if (!guest_memory_.is_fixed) {
      RefreshGuestMemory();
    }
    payload_writer_.Restart();
    return payload_writer_;
  }

  // Defers writing an oversized payload until the guest calls TakePayload().
  // Caller must keep data referenced by `write` alive until ClearPayload().
  void KeepPayloadForTake(size_t size, PayloadWriteCallback write);

  // Drops any untaken pending payload when the host-to-guest call returns.
  void ClearPayload() { pending_payload_write_.Reset(); }

  // Writes the pending payload into `size` bytes at `dst`. If `capacity > 0`,
  // adopts `[dst, dst + capacity)` as the reusable payload buffer for future
  // calls. Faults and returns false on invalid arguments or unexpected state.
  bool TakePayload(uint32_t dst, uint32_t size, uint32_t capacity);

  // Re-entrancy and thread guards invoked inside DCHECK() by generated glue,
  // compiled out in release builds. Imports cannot nest, and exports cannot
  // nest or run during an import. EndImport()/EndExport() are skipped if the
  // instance faults or is destroyed mid-call.
  [[nodiscard]] bool BeginImport();
  [[nodiscard]] bool EndImport();
  [[nodiscard]] bool BeginExport();
  [[nodiscard]] bool EndExport();

 protected:
  // `fetch_backend` may be null for an instance without network access; it is
  // destroyed after all resources.
  WasmEnv(scoped_refptr<base::SingleThreadTaskRunner> task_runner,
          std::unique_ptr<FetchBackend> fetch_backend);

  // Implemented by the engine layer to return the current guest memory span.
  // Called until `is_fixed` is reported true. Must not invoke guest or script
  // code, as it may run on the fast import path.
  virtual GuestMemory GetGuestMemory() = 0;

 private:
  struct ResourceSlot {
    // Out-of-line to satisfy the Chromium style plugin.
    ResourceSlot();
    ResourceSlot(ResourceSlot&&) noexcept;
    ResourceSlot& operator=(ResourceSlot&&) noexcept;
    ~ResourceSlot();

    std::unique_ptr<WasmResource> resource;
    // Wraps 1..65535 (never 0) to detect stale handles.
    uint16_t generation = 1;
    // Number of dependencies that other resources have declared on this one.
    uint32_t dependent_count = 0;
    // Handles of the resources this one depends on. They stay valid while
    // listed: a resource with dependents cannot be removed.
    std::vector<uint32_t> dependencies;
  };

  // Returns the slot of the resource for `handle`, or nullptr if there is no
  // such resource.
  ResourceSlot* FindResourceSlot(uint32_t handle);

  // Notifies and destroys all resources. Idempotent; runs from Fault()'s
  // posted task or ~WasmEnv().
  void Shutdown();

  // Refreshes `guest_memory_` and updates `payload_writer_` for growable
  // memory. Kept out-of-line to avoid bloating inline import/export paths.
  void RefreshGuestMemory();

  // Faults with a message describing the out-of-bounds access. Kept
  // out-of-line to avoid bloating GuestBytes().
  void FaultOutOfBounds(uint32_t address, uint64_t size);

  // Bounds-checks `[address, address + size)` against `guest_memory_` (`size`
  // must be non-zero). Faults and returns nullptr if out of bounds.
  uint8_t* GuestBytes(uint32_t address, uint64_t size) {
    DCHECK(is_import_running_);
    const base::span<uint8_t> memory = guest_memory_.bytes;
    if (size > memory.size() || address > memory.size() - size) {
      FaultOutOfBounds(address, size);
      return nullptr;
    }
    // SAFETY: bounds checked above.
    return UNSAFE_BUFFERS(memory.data() + address);
  }

  static constinit thread_local WasmEnv* current_;

  const scoped_refptr<base::SingleThreadTaskRunner> task_runner_;
  const std::unique_ptr<FetchBackend> fetch_backend_;
  // Cached guest memory, capped at kMaxGuestMemorySize.
  GuestMemory guest_memory_;
  // Re-entrancy flags updated only when DCHECK is enabled.
  bool is_import_running_ = false;
  bool is_export_running_ = false;
  bool is_dead_ = false;
  bool is_shut_down_ = false;
  // Set by the first Fault().
  std::string fault_message_;
  // Reusable writer for the guest-registered payload buffer (capacity 0 until
  // registered via TakePayload()).
  PayloadWriter payload_writer_;
  // Pending callback/size for an oversized payload awaiting TakePayload().
  PayloadWriteCallback pending_payload_write_;
  uint32_t pending_payload_size_ = 0;
  std::vector<ResourceSlot> resource_slots_;
  std::vector<uint16_t> free_resource_slots_;
  WasmEnvPtr weak_this_;
  // Exposed as WasmEnvPtr; invalidated on Fault() or destruction.
  base::WeakPtrFactory<WasmEnv> weak_factory_{this};
  // Internal-only (for Fault()'s deferred Shutdown task); invalidated only on
  // destruction.
  base::WeakPtrFactory<WasmEnv> lifetime_weak_factory_{this};
};

}  // namespace cobalt::wasm

#endif  // COBALT_WASM_HOST_CORE_WASM_ENV_H_
