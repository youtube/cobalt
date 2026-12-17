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

#include <array>
#include <memory>
#include <string_view>
#include <type_traits>
#include <vector>

#include "base/compiler_specific.h"
#include "base/containers/span.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "base/task/single_thread_task_runner.h"
#include "cobalt/wasm/host/core/arena.h"
#include "cobalt/wasm/host/core/payload.h"
#include "cobalt/wasm/host/core/wasm_resource.h"

namespace cobalt::wasm {

class WasmEnv;

// A weak pointer to the WasmEnv of an instance. It is null once the instance
// is dead (chapter 15) or gone. It may be copied, kept and destroyed on any
// thread, and is dereferenced only on the instance's thread.
using WasmEnvPtr = base::WeakPtr<WasmEnv>;

// The alignment of the plain type T in the guest's memory (6.12). It is
// alignof(T), but for a 64-bit number and for an array of them: Part III
// aligns these to 8, and a compiler for 32-bit x86 aligns them to 4. A
// generated struct has the alignment of Part III on every target (R16.11).
template <typename T>
struct GuestAlign {
  static constexpr size_t value =
      std::is_arithmetic_v<T> && sizeof(T) == 8 ? size_t{8} : alignof(T);
};
template <typename T, size_t N>
struct GuestAlign<std::array<T, N>> : GuestAlign<T> {};
template <typename T>
inline constexpr size_t kGuestAlignOf = GuestAlign<std::remove_cv_t<T>>::value;

// One instance of a guest module. Only the members that the glue and its
// support code use are shown.
class WasmEnv {
 public:
  // What the engine layer tells about the guest's memory (GetGuestMemory).
  struct GuestMemory {
    // The bytes of the memory, where they are now. Empty: the instance has
    // no memory yet.
    base::span<uint8_t> bytes;
    // Whether the memory can't grow. It then never moves: `bytes` is good
    // for the life of the env.
    bool is_fixed = false;
  };

  virtual ~WasmEnv();

  // The env of the current thread whose instance is alive, or null: the
  // thread has no env, or the instance of its env is dead (chapter 15). A
  // thread has one such env at a time. An env is the env of its thread from
  // when it is created until MarkDead(), or until it is destroyed.
  static WasmEnv* Current() { return current_; }

  // For the engine's import binding, when an import starts: the env of the
  // instance whose import is called, or null if the import must not run
  // (R15.5). It is Current(). If the guest's memory can grow, this also asks
  // the engine layer where the memory is now: it can have grown, and moved,
  // since the last import.
  //
  // An import's function finds its env through the thread, and gets nothing
  // from the engine that names it. So a function that is left of an
  // instantiation that failed finds the env of a later instance of the
  // thread: script is not given such a function, and is trusted not to call
  // one.
  static WasmEnv* ForImport() {
    WasmEnv* env = current_;
    if (env && !env->guest_memory_.is_fixed) {
      env->guest_memory_ = env->GetGuestMemory();
    }
    return env;
  }

  // The four functions below give a view of data in the guest's memory, in
  // place, for the glue of an import. A view is valid until the import
  // returns: the memory can grow, and move, whenever guest code runs. If an
  // address is not valid (R11.3), that is a bug of the guest: the function
  // reports a fault (chapter 15), and gives nothing. Nothing else is checked
  // (R12.11).

  // The guest's `size` bytes at `address`, or an empty span after a fault:
  // they are not all inside the guest's memory. `size` is not 0. The
  // alignment of the address is not checked here: that depends on the type
  // of the data, and GuestValue() and GuestArray() check it.
  base::span<uint8_t> GuestBytes(uint32_t address, uint64_t size) {
    const base::span<uint8_t> memory = guest_memory_.bytes;
    // Written so that no sum wraps around.
    if (size > memory.size() || address > memory.size() - size) {
      Fault();
      return {};
    }
    // SAFETY: the bytes are inside `memory`.
    return UNSAFE_BUFFERS(base::span<uint8_t>(memory.data() + address,
                                              static_cast<size_t>(size)));
  }

  // One value of the plain type T. Returns false after a fault.
  template <typename T>
  bool GuestValue(uint32_t address, T** out) {
    static_assert(std::is_trivially_copyable_v<T>);
    if (address % kGuestAlignOf<T> != 0) {
      Fault();
      return false;
    }
    base::span<uint8_t> bytes = GuestBytes(address, sizeof(T));
    if (bytes.empty()) {
      return false;
    }
    *out = reinterpret_cast<T*>(bytes.data());
    return true;
  }

  // `count` values of the plain type T. With a count of 0 the result is
  // empty, and the address is not looked at (R11.7). Returns false after a
  // fault.
  template <typename T>
  bool GuestArray(uint32_t address, uint32_t count, base::span<T>* out) {
    static_assert(std::is_trivially_copyable_v<T>);
    if (count == 0) {
      *out = base::span<T>();
      return true;
    }
    if (address % kGuestAlignOf<T> != 0) {
      Fault();
      return false;
    }
    // 64 bits, so that a large count cannot wrap around.
    base::span<uint8_t> bytes =
        GuestBytes(address, uint64_t{count} * sizeof(T));
    if (bytes.empty()) {
      return false;
    }
    // SAFETY: `bytes` holds `count` values of T.
    *out = UNSAFE_BUFFERS(
        base::span<T>(reinterpret_cast<T*>(bytes.data()), size_t{count}));
    return true;
  }

  // The `len` bytes of a string. With a length of 0 the result is empty,
  // and the address is not looked at. The bytes are not checked for UTF-8
  // (R12.11). Returns false after a fault.
  bool GuestString(uint32_t address, uint32_t len, std::string_view* out) {
    if (len == 0) {
      *out = std::string_view();
      return true;
    }
    base::span<uint8_t> bytes = GuestBytes(address, len);
    if (bytes.empty()) {
      return false;
    }
    *out = std::string_view(reinterpret_cast<const char*>(bytes.data()),
                            bytes.size());
    return true;
  }

  // Reports a fault (chapter 15): a bug of the guest. It makes the instance
  // dead, with MarkDead().
  void Fault();

  // Takes `resource`, and gives its handle, which is not 0 (16.10). A handle
  // has the index of a slot in its low 16 bits and the generation of the slot
  // in its high 16 bits, as a callback id of the guest binding has. If the
  // instance has 65,536 resources already, this is a fault. On a dead
  // instance it destroys `resource` and gives 0.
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

  // For the glue of an import: the arena for the temporary arrays of an
  // import. Imports of one instance never nest (R7.15), so one arena is
  // enough. Nothing clears it yet: it keeps the arrays of every import until
  // the env is destroyed.
  Arena& import_arena() { return import_arena_; }

  // For the glue of an export or a callback, and for the raw function of
  // take (13.4): the payload of a call from host to guest. At most one such
  // call is in progress (R7.15), so one payload is enough. It is empty once
  // the guest has taken it, and on a dead instance. Nothing clears it when
  // the call ends yet: a payload that the guest did not take stays, with
  // its pointers to the data of the host.
  Payload& export_payload() { return export_payload_; }

  // The four functions below find bugs of the host (R7.14, R7.15), in a
  // build that has DCHECKs enabled. The glue calls each inside a DCHECK:
  // `DCHECK(env.BeginImport());`. So a build without DCHECKs does not call
  // them, and nothing but these functions depends on what they keep. Each
  // DCHECKs what it expects, and returns true.

  // For the glue of an import: the import starts, and ends. The caller is
  // on the instance's thread, and no import of the instance is running
  // already: imports do not nest. An import whose glue finds a fault returns
  // with no EndImport(): the instance is dead, and no import or call to the
  // guest of it starts again.
  [[nodiscard]] bool BeginImport();
  [[nodiscard]] bool EndImport();

  // For the glue of an export or a callback: the call from host to guest
  // starts, and ends. The caller is on the instance's thread, no import of
  // the instance is running (16.6, 16.7), and no other call from host to
  // guest is in progress. The env can be dead or gone when the call has
  // returned: the glue then does not call EndExport().
  [[nodiscard]] bool BeginExport();
  [[nodiscard]] bool EndExport();

 protected:
  // `task_runner` runs tasks on the instance's thread.
  explicit WasmEnv(scoped_refptr<base::SingleThreadTaskRunner> task_runner);

  // The engine layer defines it: where the guest's memory is now, and
  // whether it can grow. ForImport() calls it when an import starts, until
  // it has said once that the memory is fixed. It can be called from the
  // engine's fastest path of an import, so it runs no code of a guest or of
  // a script.
  virtual GuestMemory GetGuestMemory() = 0;

  // The first step of the end of an instance (R15.7), on the instance's
  // thread: the instance is dead from now on. Every WasmEnvPtr to it is
  // null, and the payload of a call in progress is dropped. The resources of
  // the instance are told and destroyed later, from a task. Does nothing on
  // a dead instance.
  //
  // Fault() calls it for a bug of the guest. The engine layer calls it when
  // the instance ends with no fault: when the engine has collected it. It
  // calls nothing of the engine, and runs no code of a resource, so it can
  // be called inside an import, inside a call from host to guest, and inside
  // a garbage collection of the engine.
  void MarkDead();

 private:
  // One slot of the table of resources.
  struct ResourceSlot {
    // Null: the slot is free.
    std::unique_ptr<WasmResource> resource;
    // Of the resource in the slot or, if the slot is free, of the next one.
    // It goes from 1 to 65,535, and then starts at 1 again. A handle of an
    // earlier use of the slot has another generation, and finds nothing,
    // until the slot has been used 65,534 more times.
    uint16_t generation = 1;
  };

  // The second step of the end of an instance (R15.7): tells the resources,
  // and destroys them. It runs once: from the task of MarkDead(), or from
  // the destructor.
  void Shutdown();

  // Current(). Not a member of an object: it is the same for every env of
  // the thread.
  static constinit thread_local WasmEnv* current_;

  const scoped_refptr<base::SingleThreadTaskRunner> task_runner_;
  // The guest's memory, as GetGuestMemory() last gave it. Empty until the
  // first import, and while the instance has no memory: every address is
  // then a fault. Once it is fixed, GetGuestMemory() is not asked again.
  GuestMemory guest_memory_;
  // What BeginImport() and BeginExport() keep. They change only in a build
  // that has DCHECKs enabled.
  bool is_import_running_ = false;
  bool is_export_running_ = false;
  bool is_shut_down_ = false;
  Arena import_arena_;
  Payload export_payload_;
  std::vector<ResourceSlot> resource_slots_;
  // The indexes of the slots that are free.
  std::vector<uint16_t> free_resource_slots_;
  WasmEnvPtr weak_this_;
  // For WasmEnvPtr. MarkDead() makes its pointers null.
  base::WeakPtrFactory<WasmEnv> weak_factory_{this};
  // For the env's own use: the task of MarkDead(). Its pointers are null
  // when the env is destroyed, and not before. No WasmEnvPtr of host code
  // comes from it.
  base::WeakPtrFactory<WasmEnv> lifetime_weak_factory_{this};
};

}  // namespace cobalt::wasm

#endif  // COBALT_WASM_HOST_CORE_WASM_ENV_H_
