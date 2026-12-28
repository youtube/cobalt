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

#include "media/starboard/decoder_buffer_allocator.h"

#include <sys/mman.h>  // For MADV_COLD

#include <algorithm>
#include <cstdint>
#include <optional>
#include <sstream>
#include <utility>

#include "base/feature_list.h"
#include "base/functional/bind.h"
#include "base/logging.h"
#include "base/metrics/histogram_functions.h"
#include "base/types/expected.h"
#include "build/build_config.h"
#include "media/base/media_switches.h"
#include "media/base/starboard/sbmedia_histograms.h"
#include "media/base/starboard/sbmedia_interface.h"
#include "media/starboard/bidirectional_fit_decoder_buffer_allocator_strategy.h"
#include "media/starboard/partitioned_decoder_buffer_allocator_strategy.h"
#include "starboard/common/allocator.h"
#include "starboard/common/embedded_metadata_reuse_allocator_base.h"
#include "starboard/common/log.h"

namespace media {

namespace {

constexpr base::TimeDelta kDefaultPeriodicDecommitInterval = base::Seconds(5);
constexpr int kMaxBufferAllocationUnitMiB = 32;

// The current default AllocatorStrategy is EmbeddedMetadataReuseAllocatorBase.
// To see more context as to why this is the case, see b/487332929.
using DefaultReuseAllocatorStrategy =
    BidirectionalFitDecoderBufferAllocatorStrategy<
        starboard::EmbeddedMetadataReuseAllocatorBase>;

const char* ToString(bool value) {
  return value ? "enabled" : "disabled";
}

const char* AudioRoutingToString(
    DecoderBufferAllocator::Strategy::AudioRouting routing) {
  switch (routing) {
    case DecoderBufferAllocator::Strategy::AudioRouting::kSharedPool:
      return "shared_pool";
    case DecoderBufferAllocator::Strategy::AudioRouting::kSeparatePool:
      return "separate_pool";
    case DecoderBufferAllocator::Strategy::AudioRouting::kDefaultHeap:
      return "default_heap";
  }
}

bool NeedsPartitionedStrategy(
    const DecoderBufferAllocator::Strategy::PoolConfig& pool_config) {
  return pool_config.audio_routing !=
             DecoderBufferAllocator::Strategy::AudioRouting::kSharedPool ||
         pool_config.min_pool_allocation_size > 0 ||
         pool_config.max_pool_allocation_size > 0;
}

std::unique_ptr<DecoderBufferAllocator::Strategy> CreateReuseStrategy(
    const DecoderBufferAllocator::Strategy::ExperimentConfig& config,
    const DecoderBufferAllocator::ReuseStrategyFactoryForTesting& factory) {
  if (!factory.is_null()) {
    return factory.Run(config);
  }
  return std::make_unique<DefaultReuseAllocatorStrategy>(config);
}

std::string FormatDecommitLogFields(
    const DecoderBufferAllocator::Strategy::ExperimentConfig& config,
    bool enable_decommit_on_suspend) {
  std::ostringstream oss;
  oss << ", retain_blocks=" << config.retain_blocks
      << ", conservative_decommit_blocks="
      << config.conservative_decommit_blocks
      << ", enable_decommit_on_suspend=" << ToString(enable_decommit_on_suspend)
      << ", allocate_with_page_alignment="
      << ToString(config.allocate_with_page_alignment)
      << ", aggressive_decommit_on_suspend="
      << ToString(config.aggressive_decommit_on_suspend)
      << ", memset_on_reclaim=" << ToString(config.memset_on_reclaim)
      << ", mark_as_cold_on_reclaim="
      << ToString(config.mark_as_cold_on_reclaim);
  return oss.str();
}

}  // namespace

DecoderBufferAllocator::DecoderBufferAllocator()
    : DecoderBufferAllocator(
          GetSbMediaInterface()->IsBufferPoolAllocateOnDemand(),
          GetSbMediaInterface()->GetInitialBufferCapacity(),
          GetSbMediaInterface()->GetBufferAllocationUnit()) {}

DecoderBufferAllocator::DecoderBufferAllocator(
    bool is_memory_pool_allocated_on_demand,
    int initial_capacity,
    int allocation_unit)
    : is_memory_pool_allocated_on_demand_(is_memory_pool_allocated_on_demand),
      initial_capacity_(initial_capacity),
      allocation_unit_(allocation_unit) {
  if (base::FeatureList::IsEnabled(
          media::kCobaltDisableDecoderBufferAllocator)) {
    LOG(INFO) << "DecoderBufferAllocator is disabled via feature flag.";
    return;
  }

  DCHECK_GE(initial_capacity_, 0);
  DCHECK_GE(allocation_unit_, 0);

  base::UmaHistogramBoolean(kIsBufferPoolAllocateOnDemandHistogram,
                            is_memory_pool_allocated_on_demand_);
  base::UmaHistogramExactLinear(kBufferAllocationUnitHistogram,
                                BytesToHistogramMiB(allocation_unit_),
                                kMaxBufferAllocationUnitMiB + 1);
  base::UmaHistogramSparse(kInitialBufferCapacityHistogram,
                           BytesToHistogramMiB(initial_capacity_));

  if (base::FeatureList::IsEnabled(
          media::kCobaltDecoderBufferDecommitOnMemoryPressure)) {
    // The allocator is owned by MediaClient and lives for the lifetime of the
    // process, and the listener is destroyed first in the destructor, so
    // base::Unretained() is safe.
    memory_pressure_listener_ = std::make_unique<base::MemoryPressureListener>(
        FROM_HERE,
        base::BindRepeating(&DecoderBufferAllocator::OnMemoryPressure,
                            base::Unretained(this)));
    LOG(INFO) << "DecoderBufferAllocator decommits idle blocks on memory "
                 "pressure.";
  }

  if (is_memory_pool_allocated_on_demand_) {
    LOG(INFO) << "Allocated decoder buffer pool on demand.";
    return;
  }

  base::AutoLock scoped_lock(mutex_);
  EnsureStrategyIsCreated();
}

DecoderBufferAllocator::~DecoderBufferAllocator() {
  memory_pressure_listener_.reset();
  StopPeriodicDecommitLoop();

  base::AutoLock scoped_lock(mutex_);

  if (strategy_) {
    DCHECK_EQ(strategy_->GetAllocated(), 0u);
    strategy_.reset();
  }
}

// static
DecoderBufferAllocator* DecoderBufferAllocator::Get() {
  return static_cast<DecoderBufferAllocator*>(DecoderBuffer::Allocator::Get());
}

void DecoderBufferAllocator::SetSuspended(bool is_suspended) {
  if (!decommit_on_suspend_enabled_.load(std::memory_order_acquire)) {
    return;
  }
  base::AutoLock scoped_lock(mutex_);
  if (is_suspended_ == is_suspended) {
    return;
  }
  is_suspended_ = is_suspended;
  LOG(INFO) << "DecoderBufferAllocator suspend state changed to "
            << (is_suspended ? "suspended." : "resumed.");
  // Skip forwarding while a Finch memory-pressure strategy is still draining a
  // pending switch to V3.
  if (strategy_ && !is_decommit_on_pressure_strategy_) {
    strategy_->SetSuspended(is_suspended);
  }
}

DecoderBuffer::Allocator::Handle DecoderBufferAllocator::Allocate(
    DemuxerStream::Type type,
    size_t size) {
  base::AutoLock scoped_lock(mutex_);

  EnsureStrategyIsCreated();

  void* p = strategy_->Allocate(type, size);
  CHECK(p);

#if !BUILDFLAG(COBALT_IS_RELEASE_BUILD)
  if (starboard::Allocator::ExtraLogLevel() >= 2) {
    ++pending_allocation_operations_count_;
    pending_allocation_operations_ << " a " << p << " " << type << " " << size;
    TryFlushAllocationLog_Locked();
  }
#endif  // !BUILDFLAG(COBALT_IS_RELEASE_BUILD)

  return reinterpret_cast<Handle>(p);
}

void DecoderBufferAllocator::Free(DemuxerStream::Type type,
                                  Handle handle,
                                  size_t size) {
  void* p = reinterpret_cast<void*>(handle);

  if (p == nullptr) {
    DCHECK_EQ(size, 0u);
    return;
  }

  base::AutoLock scoped_lock(mutex_);

  DCHECK(strategy_);

  strategy_->Free(type, p, size);

#if !BUILDFLAG(COBALT_IS_RELEASE_BUILD)
  if (starboard::Allocator::ExtraLogLevel() >= 2) {
    ++pending_allocation_operations_count_;
    pending_allocation_operations_ << " f " << p;
    TryFlushAllocationLog_Locked();
  }
#endif  // !BUILDFLAG(COBALT_IS_RELEASE_BUILD)

  bool should_reset_strategy =
      is_strategy_switch_pending_ || is_memory_pool_allocated_on_demand_;

  if (should_reset_strategy && strategy_->GetAllocated() == 0) {
    const bool should_recreate = is_strategy_switch_pending_ &&
                                 recreate_strategy_on_drain_ &&
                                 !is_memory_pool_allocated_on_demand_;
    // `strategy_->PrintAllocations()` will be called inside the dtor when
    // supported, so it shouldn't be called here.
    LOG(INFO) << "Freeing " << strategy_->GetCapacity()
              << " bytes of decoder buffer pool.";
    strategy_.reset();
    if (should_recreate) {
      EnsureStrategyIsCreated();
    }
  }
}

void DecoderBufferAllocator::OnMemoryPressure(
    base::MemoryPressureListener::MemoryPressureLevel level) {
  if (level == base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_NONE) {
    return;
  }
  // MODERATE releases idle blocks beyond the retain window. CRITICAL also
  // releases retained idle blocks. Blocks holding live buffers are untouched.
  const bool include_retained_blocks =
      level == base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_CRITICAL &&
      kCobaltDecoderBufferDecommitReleaseRetainedOnCritical.Get();
  base::AutoLock scoped_lock(mutex_);
  if (!strategy_ || !is_decommit_on_pressure_strategy_) {
    return;
  }
  strategy_->DecommitAllDecommitableBlocks(include_retained_blocks);
}

base::TimeDelta
DecoderBufferAllocator::GetBufferGarbageCollectionDurationThreshold() const {
  return base::Microseconds(
      GetSbMediaInterface()->GetBufferGarbageCollectionDurationThreshold());
}

size_t DecoderBufferAllocator::GetAllocatedMemory() const {
  base::AutoLock scoped_lock(mutex_);
  return strategy_ ? strategy_->GetAllocated() : 0;
}

size_t DecoderBufferAllocator::GetCurrentMemoryCapacity() const {
  base::AutoLock scoped_lock(mutex_);
  return strategy_ ? strategy_->GetCapacity() : 0;
}

size_t DecoderBufferAllocator::GetMaximumMemoryCapacity() const {
  // Always returns 0, as we no longer cap the capacity since Cobalt 25.
  //
  // base::AutoLock scoped_lock(mutex_);
  return 0;
}

void DecoderBufferAllocator::UpdateAllocatorStrategy(
    StrategyCreateCB create_cb) {
  DCHECK(!create_cb.is_null());

  base::AutoLock scoped_lock(mutex_);
  experimental_strategy_create_cb_ = std::move(create_cb);
  is_strategy_switch_pending_ = true;
  recreate_strategy_on_drain_ = false;

  if (strategy_ && strategy_->GetAllocated() > 0) {
    LOG(INFO) << "Strategy switch pending. Waiting for memory to drain.";
    return;
  }
  strategy_.reset();
}

void DecoderBufferAllocator::SetReuseStrategyFactoryForTesting(
    ReuseStrategyFactoryForTesting factory) {
  base::AutoLock scoped_lock(mutex_);
  reuse_strategy_factory_for_testing_ = std::move(factory);
  is_strategy_switch_pending_ = true;
  recreate_strategy_on_drain_ = false;
  if (!strategy_ || strategy_->GetAllocated() == 0) {
    strategy_.reset();
  }
}

void DecoderBufferAllocator::SetPoolConfig(
    const Strategy::PoolConfig& pool_config) {
  base::AutoLock scoped_lock(mutex_);
  if (pool_config_.has_value() && *pool_config_ == pool_config) {
    return;
  }
  pool_config_ = pool_config;
  is_strategy_switch_pending_ = true;
  // Preserve Control's pre-allocated idle footprint only for PoolConfig-only
  // switches on platforms that do not allocate on demand.
  const bool preserve_preallocated_pool =
      !is_memory_pool_allocated_on_demand_ &&
      !decommit_strategy_config_.has_value() &&
      experimental_strategy_create_cb_.is_null();

  if (strategy_ && strategy_->GetAllocated() > 0) {
    recreate_strategy_on_drain_ = preserve_preallocated_pool;
    LOG(INFO) << "PoolConfig strategy switch pending. Waiting for memory to "
                 "drain.";
    return;
  }
  const bool had_strategy = strategy_ != nullptr;
  recreate_strategy_on_drain_ = false;
  strategy_.reset();
  // Recreate eagerly when the pool is not allocated on demand so applying
  // PoolConfig on Home preserves the same pre-allocated footprint as Control.
  if (had_strategy && preserve_preallocated_pool) {
    EnsureStrategyIsCreated();
  }
}

// static
base::expected<std::optional<DecoderBufferAllocator::Strategy::PoolConfig>,
               std::string>
DecoderBufferAllocator::DecodePoolConfig(int value) {
  if (value <= 0) {
    // Allow non-positive values as unset/placebo.
    return std::nullopt;
  }

  // Bit layout of the positive 32-bit integer value:
  //   - bits 0..1: audio routing (0=shared_pool, 1=separate_pool,
  //     2=default_heap, 3=invalid)
  //   - bit 2: disable small-allocation back-fit threshold (sets threshold=0)
  //   - bit 3: reserved (must be 0)
  //   - bits 4..7: min_pool_size code (0=none; n in 1..15 =>
  //     size <= (1 << (n + 7)) bytes goes to default heap, i.e. 256 B..4 MiB)
  //   - bits 8..15: max_pool_size_mb (0=none; size > max_mb * 1 MiB goes to
  //     default heap)
  //   - bits 16..23: audio_allocation_unit in 64 KiB steps (0=default 512 KiB)
  //   - bits 24..31: reserved (must be 0)
  const uint32_t unsigned_value = static_cast<uint32_t>(value);
  if ((unsigned_value & 0xFF000008u) != 0) {
    return base::unexpected(
        "DecoderBuffer.PoolConfig has non-zero reserved bits.");
  }

  Strategy::PoolConfig config;
  const uint32_t audio_routing_bits = unsigned_value & 0x03u;
  switch (audio_routing_bits) {
    case 0:
      config.audio_routing = Strategy::AudioRouting::kSharedPool;
      break;
    case 1:
      config.audio_routing = Strategy::AudioRouting::kSeparatePool;
      break;
    case 2:
      config.audio_routing = Strategy::AudioRouting::kDefaultHeap;
      break;
    default:
      return base::unexpected(
          "DecoderBuffer.PoolConfig has invalid audio routing mode.");
  }

  config.disable_small_allocation_threshold = (unsigned_value & 0x04u) != 0;

  const uint32_t min_size_code = (unsigned_value >> 4) & 0x0Fu;
  if (min_size_code > 0) {
    config.min_pool_allocation_size = size_t{1} << (min_size_code + 7);
  }

  const uint32_t max_size_mb = (unsigned_value >> 8) & 0xFFu;
  config.max_pool_allocation_size =
      static_cast<size_t>(max_size_mb) * 1024 * 1024;

  if (config.min_pool_allocation_size > 0 &&
      config.max_pool_allocation_size > 0 &&
      config.min_pool_allocation_size >= config.max_pool_allocation_size) {
    return base::unexpected(
        "DecoderBuffer.PoolConfig min_pool_allocation_size must be less than "
        "max_pool_allocation_size.");
  }

  const uint32_t audio_unit_64kb = (unsigned_value >> 16) & 0xFFu;
  if (audio_unit_64kb > 0 &&
      config.audio_routing != Strategy::AudioRouting::kSeparatePool) {
    return base::unexpected(
        "DecoderBuffer.PoolConfig audio_allocation_unit requires separate "
        "audio pool routing.");
  }
  config.audio_allocation_unit =
      static_cast<size_t>(audio_unit_64kb) * 64 * 1024;

  return config;
}

// static
base::expected<void, std::string> DecoderBufferAllocator::SetSetting(
    const std::string& name,
    int value) {
  if (name == "DecoderBuffer.EnableConfigurableDecommitStrategyV3") {
    if (value <= 0) {
      // Explicitly allow non-positive values as placebo.
      return base::ok();
    }

    // The value is a 32-bit integer encoding four parts:
    // flags (8 bits), block_size (in MB), retain_blocks (count), and
    // conservative_decommit_blocks (count). For example,
    // 0x01040402 sets enable_decommit_on_suspend to true, 4 MB block size,
    // 4 retain blocks, and 2 conservative decommit blocks respectively.
    // Periodic background decommit of idle blocks is always enabled for V3.
    // Passing multiple parameters encoded within a single integer is not
    // ideal, but it simplifies experiment setup in the current framework.
    //
    // - flags (8 bits):
    //   - enable_decommit_on_suspend (bit 24): When set (bit 24 is non-zero),
    //     decommits idle blocks immediately while the app is suspended.
    //   - allocate_with_page_alignment (bit 25): When set (bit 25 is
    //     non-zero), forces new OS block allocations to be page-aligned and
    //     rounded up to page sizes. Default is true.
    //   - aggressive_decommit_on_suspend (bit 26): When set (bit 26 is
    //     non-zero), aggressively decommits all idle blocks (ignoring retain
    //     window) while suspended (implies enable_decommit_on_suspend).
    //   - memset_on_reclaim (bit 27): When set (bit 27 is non-zero),
    //     memsets reclaimed blocks to 0.
    //   - mark_as_cold_on_reclaim (bit 28): When set (bit 28 is non-zero),
    //     uses MADV_COLD on reclaimed blocks.
    // - block_size (8 bits): Specifies both the initial pool capacity and the
    //   fallback allocation increment.
    // - retain_blocks (8 bits): Specifies the first `retain_blocks` blocks of
    //   the pool are kept fully committed.
    // - conservative_decommit_blocks (8 bits): Specifies the next
    //   `conservative_decommit_blocks` blocks are conservatively decommitted
    //   (e.g. using MADV_FREE).
    // Any remaining memory beyond these two windows is aggressively decommitted
    // (e.g. MADV_DONTNEED).
    // For example, if 128 MB is allocated for the memory pool, and
    // retain_blocks is set to 4 with conservative_decommit_blocks set to 2
    // (with 4 MB block size):
    //   - The first 16 MB (4 blocks) will be retained during an idle flush.
    //   - The next 8 MB (2 blocks) will be conservatively decommitted (the OS
    //     may reclaim it if under memory pressure, but it is not freed
    //     immediately).
    //   - The remaining 104 MB (26 blocks) will be aggressively decommitted
    //   (returned
    //     to the OS immediately, with virtual memory address range retained).
    //
    // Note: A value of 0 or less will not enable this feature (handled as a
    // placebo).
    uint32_t unsigned_value = static_cast<uint32_t>(value);
    uint32_t flags = unsigned_value >> 24;

    size_t block_size_mb = (unsigned_value >> 16) & 0xFF;

    Strategy::ExperimentConfig strategy_config;
    strategy_config.initial_capacity = block_size_mb * 1024 * 1024;
    strategy_config.allocation_increment = block_size_mb * 1024 * 1024;
    strategy_config.enable_decommit_on_idle = true;
    strategy_config.retain_blocks = (unsigned_value >> 8) & 0xFF;
    strategy_config.conservative_decommit_blocks = unsigned_value & 0xFF;
    strategy_config.aggressive_decommit_on_suspend = (flags & 0x04) != 0;
    strategy_config.allocate_with_page_alignment = (flags & 0x02) != 0;
    strategy_config.memset_on_reclaim = (flags & 0x08) != 0;
    strategy_config.mark_as_cold_on_reclaim = (flags & 0x10) != 0;

    bool enable_decommit_on_suspend = (flags & 0x01) != 0;

    EnableConfigurableDecommitStrategy(strategy_config,
                                       enable_decommit_on_suspend);
    return base::ok();
  }

  if (name == "DecoderBuffer.PoolConfig") {
    auto parsed = DecodePoolConfig(value);
    if (!parsed.has_value()) {
      return base::unexpected(parsed.error());
    }
    if (!parsed->has_value()) {
      return base::ok();
    }
    auto* allocator = Get();
    if (!allocator) {
      return base::unexpected("DecoderBufferAllocator is not initialized.");
    }
    allocator->SetPoolConfig(**parsed);
    return base::ok();
  }

  return base::unexpected(name + " isn't a supported setting.");
}

// static
void DecoderBufferAllocator::OnPeriodicDecommitTask(
    scoped_refptr<PeriodicDecommitState> state) {
  state->RunIfValid([](DecoderBufferAllocator* allocator) {
    base::AutoLock scoped_lock(allocator->mutex_);
    if (allocator->strategy_) {
      allocator->strategy_->TryToDecommitOneBlock();
    }
    allocator->SchedulePeriodicDecommitTask_Locked();
  });
}

// static
void DecoderBufferAllocator::EnableConfigurableDecommitStrategy(
    Strategy::ExperimentConfig strategy_config,
    bool enable_decommit_on_suspend) {
  auto* allocator = Get();
  CHECK(allocator);
  // Checking MADV_COLD support directly here simplifies experimental setup
  // without adding extra platform abstraction layers.
#if !defined(MADV_COLD)
  if (strategy_config.mark_as_cold_on_reclaim) {
    LOG(INFO) << "mark_as_cold_on_reclaim is set, but MADV_COLD is not "
                 "defined. Resetting mark_as_cold_on_reclaim to false.";
    strategy_config.mark_as_cold_on_reclaim = false;
  }
#endif  // !defined(MADV_COLD)
  if (strategy_config.aggressive_decommit_on_suspend) {
    enable_decommit_on_suspend = true;
  }
  if (enable_decommit_on_suspend) {
    // This optimization is enable only, and isn't expected to be disabled.
    allocator->decommit_on_suspend_enabled_.store(true,
                                                  std::memory_order_release);
  }
  // TODO(b/520141273): `enable_decommit_on_idle` is always true here; clean it
  // up across the call hierarchy after the experiment concludes.
  if (strategy_config.enable_decommit_on_idle) {
    // This feature is enable only, and isn't expected to be disabled.
    allocator->EnablePeriodicDecommitLoop();
  }
  {
    base::AutoLock scoped_lock(allocator->mutex_);
    allocator->decommit_strategy_config_ = strategy_config;
    allocator->is_strategy_switch_pending_ = true;
    allocator->recreate_strategy_on_drain_ = false;

    if (allocator->strategy_ && allocator->strategy_->GetAllocated() > 0) {
      LOG(INFO) << "Strategy switch pending. Waiting for memory to drain.";
      return;
    }
    allocator->strategy_.reset();
  }
}

std::unique_ptr<DecoderBufferAllocator::Strategy>
DecoderBufferAllocator::CreateConfiguredStrategy_Locked() {
  mutex_.AssertAcquired();

  if (!decommit_strategy_config_.has_value() &&
      !base::FeatureList::IsEnabled(
          media::kCobaltDecoderBufferDecommitOnMemoryPressure) &&
      !pool_config_.has_value() &&
      reuse_strategy_factory_for_testing_.is_null()) {
    LOG(INFO) << "Allocated " << initial_capacity_
              << " bytes for decoder buffer pool.";
    return std::make_unique<DefaultReuseAllocatorStrategy>(initial_capacity_,
                                                           allocation_unit_);
  }

  Strategy::ExperimentConfig video_config;
  const char* base_mode = "default";
  if (decommit_strategy_config_.has_value()) {
    video_config = *decommit_strategy_config_;
    base_mode = "configurable_decommit";
  } else if (base::FeatureList::IsEnabled(
                 media::kCobaltDecoderBufferDecommitOnMemoryPressure)) {
    // Same allocator as the default strategy, but tracking idle blocks so they
    // can be returned to the OS. Keeps the platform's pool sizing.
    video_config.initial_capacity = initial_capacity_;
    video_config.allocation_increment = allocation_unit_;
    // Idle blocks beyond the retain window are released immediately (no
    // conservative window), so RSS drops as soon as pressure is signaled.
    video_config.retain_blocks = static_cast<size_t>(
        std::max(0, kCobaltDecoderBufferDecommitRetainBlocks.Get()));
    video_config.allocate_with_page_alignment = true;
    // Idle blocks are released only from OnMemoryPressure().
    video_config.enable_decommit_only_on_memory_pressure = true;
    is_decommit_on_pressure_strategy_ = true;
    base_mode = "decommit_on_memory_pressure";
  } else {
    video_config.initial_capacity = initial_capacity_;
    video_config.allocation_increment = allocation_unit_;
  }

  if (pool_config_.has_value()) {
    video_config.small_allocation_threshold =
        pool_config_->disable_small_allocation_threshold
            ? 0
            : Strategy::kDefaultSmallAllocationThreshold;
  }

  const bool use_partitioned =
      pool_config_.has_value() && NeedsPartitionedStrategy(*pool_config_);
  const bool decommit_on_suspend =
      decommit_on_suspend_enabled_.load(std::memory_order_acquire);

  if (!use_partitioned) {
    LOG(INFO) << "DecoderBufferAllocator strategy=" << base_mode
              << ", initial_capacity=" << video_config.initial_capacity
              << ", allocation_increment=" << video_config.allocation_increment
              << ", small_allocation_threshold="
              << video_config.small_allocation_threshold
              << FormatDecommitLogFields(video_config, decommit_on_suspend);
    return CreateReuseStrategy(video_config,
                               reuse_strategy_factory_for_testing_);
  }

  auto video_strategy =
      CreateReuseStrategy(video_config, reuse_strategy_factory_for_testing_);
  PartitionedDecoderBufferAllocatorStrategy::StrategyFactory
      audio_strategy_factory;
  size_t resolved_audio_unit = 0;

  if (pool_config_->audio_routing == Strategy::AudioRouting::kSeparatePool) {
    Strategy::ExperimentConfig audio_config = video_config;
    // Allocate the audio pool and its bookkeeping lazily on the first audio
    // buffer so Home/idle RSS does not increase before playback starts.
    audio_config.initial_capacity = 0;
    if (pool_config_->audio_allocation_unit > 0) {
      resolved_audio_unit = pool_config_->audio_allocation_unit;
    } else if (allocation_unit_ > 0) {
      resolved_audio_unit =
          std::min(Strategy::PoolConfig::kDefaultAudioAllocationUnit,
                   static_cast<size_t>(allocation_unit_));
    }
    audio_config.allocation_increment = resolved_audio_unit;
    // Cap audio retain/conservative windows so decommit retention is not
    // doubled across pools.
    audio_config.retain_blocks =
        std::min<size_t>(video_config.retain_blocks, 1u);
    audio_config.conservative_decommit_blocks =
        std::min<size_t>(video_config.conservative_decommit_blocks, 1u);
    audio_strategy_factory =
        base::BindOnce(&CreateReuseStrategy, audio_config,
                       reuse_strategy_factory_for_testing_);
  }

  LOG(INFO) << "DecoderBufferAllocator strategy=partitioned(" << base_mode
            << "), audio_routing="
            << AudioRoutingToString(pool_config_->audio_routing)
            << ", video_initial_capacity=" << video_config.initial_capacity
            << ", video_allocation_increment="
            << video_config.allocation_increment
            << ", audio_allocation_increment=" << resolved_audio_unit
            << ", small_allocation_threshold="
            << video_config.small_allocation_threshold
            << ", min_pool_size=" << pool_config_->min_pool_allocation_size
            << ", max_pool_size=" << pool_config_->max_pool_allocation_size
            << FormatDecommitLogFields(video_config, decommit_on_suspend);

  return std::make_unique<PartitionedDecoderBufferAllocatorStrategy>(
      *pool_config_, std::move(video_strategy),
      std::move(audio_strategy_factory));
}

void DecoderBufferAllocator::EnsureStrategyIsCreated() {
  mutex_.AssertAcquired();
  if (strategy_) {
    return;
  }
  CHECK(!base::FeatureList::IsEnabled(
      media::kCobaltDisableDecoderBufferAllocator));

  is_strategy_switch_pending_ = false;
  recreate_strategy_on_drain_ = false;
  is_decommit_on_pressure_strategy_ = false;

  if (!experimental_strategy_create_cb_.is_null()) {
    strategy_ = experimental_strategy_create_cb_.Run(initial_capacity_,
                                                     allocation_unit_);
    if (strategy_) {
      if (is_suspended_) {
        strategy_->SetSuspended(true);
      }
      LOG(INFO) << "Allocated " << initial_capacity_
                << " bytes for decoder buffer pool.";
      return;
    }
    LOG(WARNING) << "Failed to create the requested DecoderBufferAllocator "
                    "strategy. Falling back to default.";
  }

  strategy_ = CreateConfiguredStrategy_Locked();
  if (is_suspended_ && !is_decommit_on_pressure_strategy_) {
    strategy_->SetSuspended(true);
  }
}

void DecoderBufferAllocator::EnablePeriodicDecommitLoop() {
  base::AutoLock scoped_lock(mutex_);
  if (periodic_decommit_state_) {
    return;
  }
  periodic_decommit_state_ = base::MakeRefCounted<PeriodicDecommitState>(this);
  SchedulePeriodicDecommitTask_Locked();
}

void DecoderBufferAllocator::StopPeriodicDecommitLoop() {
  scoped_refptr<PeriodicDecommitState> state_to_detach;
  {
    base::AutoLock scoped_lock(mutex_);
    state_to_detach = std::move(periodic_decommit_state_);
  }
  if (state_to_detach) {
    state_to_detach->Detach();
  }
}

void DecoderBufferAllocator::SchedulePeriodicDecommitTask_Locked() {
  mutex_.AssertAcquired();

  if (!periodic_decommit_state_) {
    return;
  }

  base::ThreadPool::PostDelayedTask(
      FROM_HERE,
      {base::TaskPriority::BEST_EFFORT,
       base::TaskShutdownBehavior::SKIP_ON_SHUTDOWN},
      base::BindOnce(&DecoderBufferAllocator::OnPeriodicDecommitTask,
                     periodic_decommit_state_),
      kDefaultPeriodicDecommitInterval);
}

#if !BUILDFLAG(COBALT_IS_RELEASE_BUILD)
void DecoderBufferAllocator::TryFlushAllocationLog_Locked() {
  const int kMaxOperationsPerLog = 80;

  mutex_.AssertAcquired();

  // The allocation operations may generate a few hundred log lines per second
  // and lead to missing entries on some platforms.  Grouping them helps avoid
  // missing entries, and the log index will be verified in the processing
  // script.
  if ((allocation_operation_index_ + pending_allocation_operations_count_) %
              kMaxOperationsPerLog ==
          0 ||
      strategy_->GetAllocated() == 0) {
    SB_LOG(INFO) << " Media Allocation Log: " << allocation_operation_index_
                 << pending_allocation_operations_.str();

    allocation_operation_index_ += pending_allocation_operations_count_;
    pending_allocation_operations_count_ = 0;
    // Reset the pending log
    pending_allocation_operations_.str("");
    pending_allocation_operations_.clear();
  }
}
#endif  // !BUILDFLAG(COBALT_IS_RELEASE_BUILD)

}  // namespace media
