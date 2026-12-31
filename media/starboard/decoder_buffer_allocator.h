// Copyright 2017 The Cobalt Authors. All Rights Reserved.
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

#ifndef MEDIA_STARBOARD_DECODER_BUFFER_ALLOCATOR_H_
#define MEDIA_STARBOARD_DECODER_BUFFER_ALLOCATOR_H_

#include <atomic>
#include <cstddef>
#include <memory>
#include <optional>
#include <sstream>
#include <string>

#include "base/compiler_specific.h"
#include "base/functional/callback.h"
#include "base/memory/memory_pressure_listener.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/ref_counted.h"
#include "base/synchronization/lock.h"
#include "base/task/thread_pool.h"
#include "base/thread_annotations.h"
#include "base/time/time.h"
#include "base/types/expected.h"
#include "build/build_config.h"
#include "media/base/decoder_buffer.h"
#include "media/starboard/decoder_buffer_memory_info.h"
#include "starboard/media.h"

namespace media {

class DecoderBufferAllocator : public DecoderBuffer::Allocator,
                               public DecoderBufferMemoryInfo {
 public:
  // Manages the details of the Allocate() and Free(), to allow
  // DecoderBufferAllocator to adopt different strategies at runtime.
  // The class isn't required to be thread safe, and relies on
  // DecoderBufferAllocator to properly guard calls to its member functions with
  // mutex.
  class Strategy {
   public:
    static constexpr size_t kDefaultSmallAllocationThreshold = 512;

    enum class AudioRouting {
      // Audio and video share the primary pool.
      kSharedPool,
      // Audio uses a dedicated lazy-initialized reuse pool.
      kSeparatePool,
      // Audio allocations are delegated to the default heap.
      kDefaultHeap,
    };

    // Configures how allocations are partitioned across pools and the default
    // heap.
    struct PoolConfig {
      static constexpr size_t kDefaultAudioAllocationUnit = 512 * 1024;

      AudioRouting audio_routing = AudioRouting::kSharedPool;
      // When true, sets small_allocation_threshold to 0 (pure first-fit).
      bool disable_small_allocation_threshold = false;
      // Allocations with size <= min_pool_allocation_size use the default
      // heap (0 disables the lower bound).
      size_t min_pool_allocation_size = 0;
      // Allocations with size > max_pool_allocation_size use the default heap
      // (0 disables the upper bound).
      size_t max_pool_allocation_size = 0;
      // Fallback allocation increment for the separate audio pool (0 defaults
      // to kDefaultAudioAllocationUnit clamped to the platform allocation
      // unit).
      size_t audio_allocation_unit = 0;

      bool operator==(const PoolConfig& other) const = default;
    };

    // Temporary configuration structure for experimental strategy parameters,
    // allowing strategies to selectively adopt these settings.
    struct ExperimentConfig {
      // The initial capacity of the memory pool.
      size_t initial_capacity = 0;
      // The fallback allocation increment.
      size_t allocation_increment = 0;
      // Threshold separating small (back-allocated) and large
      // (front-allocated) blocks in BidirectionalFitReuseAllocator. Set to 0
      // to disable back-allocation and always use first-fit.
      size_t small_allocation_threshold = kDefaultSmallAllocationThreshold;
      // Whether to perform any decommits when idle.
      bool enable_decommit_on_idle = false;
      // Number of blocks to keep fully committed when idle.
      size_t retain_blocks = 0;
      // Number of blocks beyond retain blocks to lazily decommit (e.g. using
      // MADV_FREE if supported). Any blocks beyond these are aggressively
      // decommitted (e.g. using MADV_DONTNEED).
      size_t conservative_decommit_blocks = 0;
      // Whether to aggressively decommit all idle blocks when app is suspended.
      bool aggressive_decommit_on_suspend = false;
      // Whether fallback allocations align to page boundary.
      bool allocate_with_page_alignment = false;
      // Whether to zero out fallback blocks on reclamation.
      bool memset_on_reclaim = false;
      // Whether to advise MADV_COLD on reclamation.
      bool mark_as_cold_on_reclaim = false;
      // Whether to track idle blocks so they are released only by an explicit
      // decommit (e.g. on memory pressure). Unlike |enable_decommit_on_idle|,
      // idle blocks are not decommitted incrementally on later allocations.
      bool enable_decommit_only_on_memory_pressure = false;
      // Pool partitioning configuration (audio routing and size-range heap
      // cutoffs). When audio_routing is kSeparatePool, audio_allocation_unit
      // holds the resolved audio pool allocation increment in bytes.
      PoolConfig pool_config;
    };

    virtual ~Strategy() {}
    virtual void* Allocate(DemuxerStream::Type type, size_t size) = 0;
    virtual void Free(DemuxerStream::Type type, void* p, size_t size) = 0;

    virtual size_t GetCapacity() const = 0;
    virtual size_t GetAllocated() const = 0;

    // Informs the strategy whether the application is currently suspended.
    virtual void SetSuspended(bool is_suspended) = 0;

    // Decommits idle blocks. When |include_retained_blocks| is true, idle
    // blocks in the retain window are decommitted as well, regardless of the
    // strategy's suspend configuration. Blocks in use are never affected.
    virtual void DecommitAllDecommitableBlocks(
        bool include_retained_blocks) = 0;
    // Decommits at most one pending idle block. Returns true if a block was
    // decommitted.
    virtual bool TryToDecommitOneBlock() = 0;
  };

  using StrategyCreateCB =
      base::RepeatingCallback<std::unique_ptr<Strategy>(int initial_capacity,
                                                        int allocation_unit)>;
  using ReuseStrategyFactoryForTesting =
      base::RepeatingCallback<std::unique_ptr<Strategy>(
          const Strategy::ExperimentConfig& config)>;

  explicit DecoderBufferAllocator();
  DecoderBufferAllocator(bool is_memory_pool_allocated_on_demand,
                         int initial_capacity,
                         int allocation_unit);
  ~DecoderBufferAllocator() override;

  static DecoderBufferAllocator* Get();

  // Updates whether the application is currently suspended.
  void SetSuspended(bool is_suspended);

  // DecoderBuffer::Allocator methods.
  Handle Allocate(DemuxerStream::Type type, size_t size) override;
  void Free(DemuxerStream::Type type, Handle p, size_t size) override;

  base::TimeDelta GetBufferGarbageCollectionDurationThreshold() const override;

  // DecoderBufferMemoryInfo methods.
  size_t GetAllocatedMemory() const override LOCKS_EXCLUDED(mutex_);
  size_t GetCurrentMemoryCapacity() const override LOCKS_EXCLUDED(mutex_);
  size_t GetMaximumMemoryCapacity() const override LOCKS_EXCLUDED(mutex_);

  void UpdateAllocatorStrategy(StrategyCreateCB create_cb);
  void SetPoolConfig(const Strategy::PoolConfig& pool_config);
  void SetReuseStrategyFactoryForTesting(
      ReuseStrategyFactoryForTesting factory);

  // Decodes an integer value for the "DecoderBuffer.PoolConfig" h5vcc setting.
  // Returns std::nullopt for non-positive (placebo/unset) values.
  static base::expected<std::optional<Strategy::PoolConfig>, std::string>
  DecodePoolConfig(int value);

  // Utility function for h5vcc settings.
  // TODO(b/460292554): To be deprecated with h5vcc settings.
  static base::expected<void, std::string> SetSetting(const std::string& name,
                                                      int value);

 private:
  // Thread-safe state container for periodic decommit tasks running on
  // ThreadPool.
  //
  // Holds a pointer to the owner DecoderBufferAllocator. Allows background
  // tasks to run safely on ThreadPool without dangling pointer risks during
  // teardown.
  class PeriodicDecommitState final
      : public base::RefCountedThreadSafe<PeriodicDecommitState> {
   public:
    explicit PeriodicDecommitState(DecoderBufferAllocator* allocator)
        : allocator_(allocator) {}

    PeriodicDecommitState(const PeriodicDecommitState&) = delete;
    PeriodicDecommitState& operator=(const PeriodicDecommitState&) = delete;

    void Detach() {
      base::AutoLock lock(lock_);
      allocator_ = nullptr;
    }

    template <typename Task>
    void RunIfValid(Task task) {
      base::AutoLock lock(lock_);
      if (allocator_) {
        task(allocator_);
      }
    }

   private:
    friend class base::RefCountedThreadSafe<PeriodicDecommitState>;
    ~PeriodicDecommitState() = default;

    base::Lock lock_;
    raw_ptr<DecoderBufferAllocator> allocator_ GUARDED_BY(lock_) = nullptr;
  };

  static void OnPeriodicDecommitTask(
      scoped_refptr<PeriodicDecommitState> state);

  // Handles memory pressure when kCobaltDecoderBufferDecommitOnMemoryPressure
  // is enabled.
  void OnMemoryPressure(
      base::MemoryPressureListener::MemoryPressureLevel level);

  // Utility functions for h5vcc settings.
  // TODO(b/460292554): To be deprecated with h5vcc settings.
  static void EnableConfigurableDecommitStrategy(
      Strategy::ExperimentConfig strategy_config,
      bool enable_decommit_on_suspend);

  std::unique_ptr<Strategy> CreateConfiguredStrategy_Locked()
      EXCLUSIVE_LOCKS_REQUIRED(mutex_);
  void EnsureStrategyIsCreated() EXCLUSIVE_LOCKS_REQUIRED(mutex_);
  void EnablePeriodicDecommitLoop();
  void StopPeriodicDecommitLoop();
  void SchedulePeriodicDecommitTask_Locked() EXCLUSIVE_LOCKS_REQUIRED(mutex_);

#if !BUILDFLAG(COBALT_IS_RELEASE_BUILD)
  void TryFlushAllocationLog_Locked() EXCLUSIVE_LOCKS_REQUIRED(mutex_);
#endif  // !BUILDFLAG(COBALT_IS_RELEASE_BUILD)

  const bool is_memory_pool_allocated_on_demand_;
  const int initial_capacity_;
  const int allocation_unit_;

  mutable base::Lock mutex_;
  std::unique_ptr<Strategy> strategy_ GUARDED_BY(mutex_);
  bool is_strategy_switch_pending_ GUARDED_BY(mutex_) = false;
  bool recreate_strategy_on_drain_ GUARDED_BY(mutex_) = false;
  StrategyCreateCB experimental_strategy_create_cb_ GUARDED_BY(mutex_);
  ReuseStrategyFactoryForTesting reuse_strategy_factory_for_testing_
      GUARDED_BY(mutex_);
  std::optional<Strategy::ExperimentConfig> decommit_strategy_config_
      GUARDED_BY(mutex_);
  std::optional<Strategy::PoolConfig> pool_config_ GUARDED_BY(mutex_);
  scoped_refptr<PeriodicDecommitState> periodic_decommit_state_
      GUARDED_BY(mutex_);
  std::unique_ptr<base::MemoryPressureListener> memory_pressure_listener_;
  // Whether |strategy_| was created for
  // kCobaltDecoderBufferDecommitOnMemoryPressure. False when another strategy
  // (e.g. from h5vcc settings) is in use, in which case memory pressure is
  // ignored.
  bool is_decommit_on_pressure_strategy_ GUARDED_BY(mutex_) = false;
  bool is_suspended_ GUARDED_BY(mutex_) = false;

#if !BUILDFLAG(COBALT_IS_RELEASE_BUILD)
  // The following variables are used for comprehensive logging of allocation
  // operations.
  std::stringstream pending_allocation_operations_ GUARDED_BY(mutex_);
  int pending_allocation_operations_count_ GUARDED_BY(mutex_) = 0;
  int allocation_operation_index_ GUARDED_BY(mutex_) = 0;
#endif  // !BUILDFLAG(COBALT_IS_RELEASE_BUILD)
  std::atomic<bool> decommit_on_suspend_enabled_{false};
};

}  // namespace media

#endif  // MEDIA_STARBOARD_DECODER_BUFFER_ALLOCATOR_H_
