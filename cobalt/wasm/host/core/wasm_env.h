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

class WasmEnv;

// Rule references (R...) in this file refer to
// cobalt/wasm/cobalt_wasm_idl_spec.md.

// A weak pointer to the WasmEnv of an instance. It is null once the instance
// is dead or gone. It may be copied, kept and destroyed on any thread, and is
// dereferenced only on the instance's thread.
using WasmEnvPtr = base::WeakPtr<WasmEnv>;

// One instance of a guest module. Only the members that the glue and its
// support code use are shown.
class WasmEnv {
 public:
  // What the engine layer tells about the guest's memory (GetGuestMemory).
  struct GuestMemory {
    // The bytes of the memory, where they are now. Empty: the instance has
    // no memory yet.
    base::raw_span<uint8_t> bytes;
    // Whether the memory can't grow. It then never moves: `bytes` is good
    // for the life of the env.
    bool is_fixed = false;
  };

  // The most bytes of the guest's memory that the host uses: the largest
  // size that fits an int, 1 byte less than 2 GiB (R14.1). So every address
  // and every size that host code gets fits an int.
  static constexpr size_t kMaxGuestMemorySize = 0x7FFFFFFF;

  virtual ~WasmEnv();

  // The env of the current thread whose instance is alive, or null: the
  // thread has no env, or the instance of its env is dead. A thread has one
  // such env at a time. An env is the env of its thread from when it is
  // created until a fault is reported, or until it is destroyed.
  static WasmEnv* Current() { return current_; }

  // For the engine's import binding, when an import starts: the env of the
  // instance whose import is called, or null if the import must not run
  // (R15.5). It is Current(). If the guest's memory can grow, this also
  // finds where the memory is now (RefreshGuestMemory()): it can have grown,
  // and moved, since the last import.
  //
  // An import's function finds its env through the thread, and gets nothing
  // from the engine that names it. So a function that is left of an
  // instantiation that failed finds the env of a later instance of the
  // thread: script is not given such a function, and is trusted not to call
  // one.
  static WasmEnv* ForImport() {
    WasmEnv* env = current_;
    if (env && !env->guest_memory_.is_fixed) {
      env->RefreshGuestMemory();
    }
    return env;
  }

  // The three functions below give a view of data in the guest's memory, in
  // place, for the glue of an import and for the types of `guest.h`. A view
  // is valid until the import returns: the memory can grow, and move,
  // whenever guest code runs.
  //
  // If the data is not all inside the guest's memory, that is a bug of the
  // guest: the function reports a fault, and gives null or an empty view. A
  // count of 0 gives an empty view too, so the caller asks is_dead() to know
  // that a check failed. That the address is aligned for T (R11.3) is a
  // DCHECK only: a guest that is built with the generated binding aligns what
  // it passes. Nothing else is checked (R12.11).

  // One value of the plain type T. Null after a fault.
  template <typename T>
  T* GuestValue(uint32_t address) {
    static_assert(std::is_trivially_copyable_v<T>);
    // What the host needs to read a T. For a 64-bit number, a compiler for
    // 32-bit x86 says 4, where the wire ABI says 8.
    DCHECK(address % alignof(T) == 0);
    return reinterpret_cast<T*>(GuestBytes(address, sizeof(T)));
  }

  // `count` values of the plain type T. With a count of 0 the result is
  // empty, and the address is not looked at (R11.7). Empty after a fault.
  template <typename T>
  base::span<T> GuestArray(uint32_t address, uint32_t count) {
    static_assert(std::is_trivially_copyable_v<T>);
    if (count == 0) {
      return {};
    }
    DCHECK(address % alignof(T) == 0);
    // 64 bits, so that a large count cannot wrap around.
    uint8_t* bytes = GuestBytes(address, uint64_t{count} * sizeof(T));
    if (!bytes) {
      return {};
    }
    // SAFETY: `bytes` holds `count` values of T.
    return UNSAFE_BUFFERS(
        base::span<T>(reinterpret_cast<T*>(bytes), size_t{count}));
  }

  // The `len` bytes of a string. With a length of 0 the result is empty,
  // and the address is not looked at. The bytes are not checked for UTF-8
  // (R12.11). Empty after a fault.
  std::string_view GuestString(uint32_t address, uint32_t len) {
    if (len == 0) {
      return {};
    }
    const uint8_t* bytes = GuestBytes(address, len);
    return bytes ? std::string_view(reinterpret_cast<const char*>(bytes), len)
                 : std::string_view();
  }

  // Whether the instance is dead: a fault was reported. Inside an import it
  // says that the import reported a fault: an import does not start on a dead
  // instance.
  bool is_dead() const { return is_dead_; }

  // Reports a fault: a bug of the guest. It is the first step of the end of
  // an instance (R15.7), on the instance's thread: the instance is dead from
  // now on. Every WasmEnvPtr to it is null. The resources of the instance are
  // told and destroyed later, from a task. Does nothing on a dead instance.
  //
  // It calls nothing of the engine, and runs no code of a resource, so it
  // can be called inside an import, and inside a call from host to guest.
  void Fault();

  // Takes `resource`, and gives its handle, which is not 0. A handle has the
  // index of a slot in its low 16 bits and the generation of the slot in its
  // high 16 bits, as a callback id of the guest binding has. If the instance
  // has 65,536 resources already, this is a fault. On a dead instance it
  // destroys `resource` and gives 0.
  uint32_t AddResource(std::unique_ptr<WasmResource> resource);

  // The resource with `handle`, or null if there is none or it is of another
  // type. The guest gives the handle, so it can be any number.
  WasmResource* GetResource(uint32_t handle, WasmResourceType type);

  // Destroys the resource with `handle`. Does nothing if there is none or it
  // is of another type. A resource can remove itself: it is destroyed before
  // this returns.
  void RemoveResource(uint32_t handle, WasmResourceType type);

  // The task runner of the instance's thread.
  const scoped_refptr<base::SingleThreadTaskRunner>& task_runner() const {
    return task_runner_;
  }

  // Whether the caller is on the instance's thread.
  bool IsOnInstanceThread() const {
    return task_runner_->RunsTasksInCurrentSequence();
  }

  // The WasmEnvPtr of this env. It is the same object each time, so a caller
  // that passes it on copies nothing.
  const WasmEnvPtr& GetWeakPtr() const { return weak_this_; }

  // The functions below, to TakePayload(), are for the payload of a call from
  // host to guest. At most one such call is in progress (R7.15). The glue has
  // worked out the size of the payload.

  // For the glue of an export or a callback: the size of the buffer that the
  // guest gave with take (R13.12), and 0 if it has given none. A payload of
  // at most that many bytes is written there, by the glue, and the guest
  // calls no take: the guest has the same rule.
  size_t payload_capacity() const { return payload_writer_.capacity(); }

  // For the glue, for a payload that fits the buffer: the writer of it. It
  // writes into the buffer, from the start. Nothing of the buffer is changed
  // here. If the guest's memory can grow, the buffer can have moved with it:
  // RefreshGuestMemory() finds it.
  PayloadWriter& StartPayloadWrite() {
    if (!guest_memory_.is_fixed) {
      RefreshGuestMemory();
    }
    payload_writer_.Restart();
    return payload_writer_;
  }

  // For the glue, for a payload of `size` bytes that does not fit: take
  // runs `write` with its writer, during the call from host to guest. What
  // `write` refers to stays valid until that call returns: the glue then
  // calls ClearPayload(). The payload does not fit the buffer, and no other
  // payload waits: DCHECKs. A payload is smaller than 4 GB: with more, the
  // writer of take stops at the end of the guest's memory for it, with a
  // CHECK.
  void KeepPayloadForTake(size_t size, PayloadWriteCallback write);

  // For the glue, when a call from host to guest whose payload did not fit
  // has returned, on an instance that is not dead or gone: drops the payload
  // that waits, if the guest did not take it. Fault() does the same for an
  // instance that dies during the call. So no payload waits outside such a
  // call, and a take then is a fault (R13.16).
  void ClearPayload() { pending_payload_write_.Reset(); }

  // For the raw function of take: what take does (R13.14). It writes the
  // payload that waits to the `size` bytes at `dst`. With a `capacity` above
  // 0, later payloads of up to `capacity` bytes are written at `dst`. False
  // after a fault (R13.16).
  bool TakePayload(uint32_t dst, uint32_t size, uint32_t capacity);

  // The four functions below find bugs of the host (R7.14, R7.15), in a
  // build that has DCHECKs enabled. The glue calls each inside a DCHECK:
  // `DCHECK(env.BeginImport());`. So a build without DCHECKs does not call
  // them, and nothing but these functions depends on what they keep. Each
  // DCHECKs what it expects, and returns true.

  // For the glue of an import: the import starts, and ends. The caller is
  // on the instance's thread, and no import of the instance is running
  // already: imports do not nest. The guest's memory is read only between
  // the two. An import whose glue finds a fault returns with no EndImport():
  // the instance is dead, and no import or call to the guest of it starts
  // again.
  [[nodiscard]] bool BeginImport();
  [[nodiscard]] bool EndImport();

  // For the glue of an export or a callback: the call from host to guest
  // starts, and ends. The caller is on the instance's thread, no import of
  // the instance is running (R7.15), and no other call from host to guest is
  // in progress. The env can be dead or gone when the call has returned: the
  // glue then does not call EndExport().
  [[nodiscard]] bool BeginExport();
  [[nodiscard]] bool EndExport();

 protected:
  // `task_runner` runs tasks on the instance's thread.
  explicit WasmEnv(scoped_refptr<base::SingleThreadTaskRunner> task_runner);

  // The engine layer defines it: where the guest's memory is now, and
  // whether it can grow. RefreshGuestMemory() calls it, until it has said
  // once that the memory is fixed. It can be called from the engine's fastest
  // path of an import, so it runs no code of a guest or of a script.
  virtual GuestMemory GetGuestMemory() = 0;

 private:
  // One slot of the table of resources.
  struct ResourceSlot {
    // Not inline, and so the move operations are declared too: the
    // Chromium style plugin asks that of a struct with a std::unique_ptr.
    ResourceSlot();
    ResourceSlot(ResourceSlot&&) noexcept;
    ResourceSlot& operator=(ResourceSlot&&) noexcept;
    ~ResourceSlot();

    // Null: the slot is free.
    std::unique_ptr<WasmResource> resource;
    // Of the resource in the slot or, if the slot is free, of the next one.
    // It goes from 1 to 65,535, and then starts at 1 again. A handle of an
    // earlier use of the slot has another generation, and finds nothing,
    // until the slot has been used 65,534 more times.
    uint16_t generation = 1;
  };

  // The second step of the end of an instance (R15.7): tells the resources,
  // and destroys them. It runs once: from the task of Fault(), or from
  // the destructor.
  void Shutdown();

  // For a memory that can grow, when an import starts and when a payload is
  // written to the guest's buffer: asks the engine layer where the memory is
  // now, and tells the writer of payloads, whose buffer moves with the
  // memory. So the writer is right also when this finds that the memory is
  // fixed, after which nothing calls it. It is the path of a memory that can
  // grow only, and is not defined here: the code of every import and of
  // every export and callback with a payload stays small.
  void RefreshGuestMemory();

  // Where the guest's `size` bytes at `address` are, or null after a fault:
  // they are not all inside the guest's memory. `size` is not 0. The
  // alignment of the address depends on the type of the data: the callers
  // look at it.
  uint8_t* GuestBytes(uint32_t address, uint64_t size) {
    // The memory is where ForImport() last found it. So it is read only
    // while an import runs: host code keeps no `guest::` value for later.
    DCHECK(is_import_running_);
    const base::span<uint8_t> memory = guest_memory_.bytes;
    // Written so that no sum wraps around.
    if (size > memory.size() || address > memory.size() - size) {
      Fault();
      return nullptr;
    }
    // SAFETY: the bytes are inside `memory`.
    return UNSAFE_BUFFERS(memory.data() + address);
  }

  // Current(). Not a member of an object: it is the same for every env of
  // the thread.
  static constinit thread_local WasmEnv* current_;

  const scoped_refptr<base::SingleThreadTaskRunner> task_runner_;
  // The guest's memory, as GetGuestMemory() last gave it, and no more than
  // the first kMaxGuestMemorySize bytes of it. Empty until the first import,
  // and while the instance has no memory: every address is then a fault.
  // Once it is fixed, GetGuestMemory() is not asked again.
  GuestMemory guest_memory_;
  // What BeginImport() and BeginExport() keep. They change only in a build
  // that has DCHECKs enabled.
  bool is_import_running_ = false;
  bool is_export_running_ = false;
  // Fault() sets it. `weak_this_` is null from then on.
  bool is_dead_ = false;
  bool is_shut_down_ = false;
  // The writer for the buffer that the guest gave with take, for the
  // payloads that fit in it. It has the address and the capacity of the
  // buffer: a capacity of 0 if the guest has given none. take has checked
  // that the buffer is inside the guest's memory, which does not shrink.
  PayloadWriter payload_writer_;
  // The payload that waits for take: what KeepPayloadForTake() was given.
  // `pending_payload_write_` is null if none waits, as it is outside a call
  // from host to guest whose payload does not fit the buffer.
  PayloadWriteCallback pending_payload_write_;
  uint32_t pending_payload_size_ = 0;
  std::vector<ResourceSlot> resource_slots_;
  // The indexes of the slots that are free.
  std::vector<uint16_t> free_resource_slots_;
  WasmEnvPtr weak_this_;
  // For WasmEnvPtr. Fault() makes its pointers null.
  base::WeakPtrFactory<WasmEnv> weak_factory_{this};
  // For the env's own use: the task of Fault(). Its pointers are null
  // when the env is destroyed, and not before. No WasmEnvPtr of host code
  // comes from it.
  base::WeakPtrFactory<WasmEnv> lifetime_weak_factory_{this};
};

}  // namespace cobalt::wasm

#endif  // COBALT_WASM_HOST_CORE_WASM_ENV_H_
