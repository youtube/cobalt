// Copyright 2014 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "gpu/ipc/service/gpu_channel_manager.h"

#include <limits.h>
#include <stddef.h>
#include <stdint.h>

#include "base/strings/stringprintf.h"
#include "base/test/test_trace_processor.h"
#include "base/test/trace_event_analyzer.h"
#include "base/test/trace_test_utils.h"
#include "base/unguessable_token.h"
#include "build/build_config.h"
#include "gpu/command_buffer/common/capabilities.h"
#include "gpu/command_buffer/common/context_result.h"
#include "gpu/command_buffer/service/memory_tracking.h"
#include "gpu/ipc/common/command_buffer_id.h"
#include "gpu/ipc/common/gpu_channel.mojom.h"
#include "gpu/ipc/service/gpu_channel.h"
#include "gpu/ipc/service/gpu_channel_test_common.h"
#include "testing/gmock/include/gmock/gmock.h"
#include "third_party/perfetto/include/perfetto/tracing/tracing.h"

#if BUILDFLAG(IS_COBALT)
#include "base/test/bind.h"
#include "base/test/scoped_feature_list.h"
#include "gpu/config/gpu_finch_features.h"
#include "ui/gl/gl_surface.h"
#if BUILDFLAG(IS_ANDROID) || BUILDFLAG(IS_STARBOARD)
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/base64.h"
#include "base/functional/callback.h"
#include "base/functional/callback_helpers.h"
#include "base/memory/raw_ptr.h"
#include "cc/paint/transfer_cache_entry.h"
#include "gpu/command_buffer/service/service_transfer_cache.h"
#include "third_party/skia/include/core/SkData.h"
#endif  // BUILDFLAG(IS_ANDROID) || BUILDFLAG(IS_STARBOARD)
#endif  // BUILDFLAG(IS_COBALT)

namespace gpu {

#if BUILDFLAG(IS_COBALT) && (BUILDFLAG(IS_ANDROID) || BUILDFLAG(IS_STARBOARD))
namespace {

// Forwarding GrShaderCache::Client that records disk-flush callbacks in an
// external event log so unit tests can assert ordering relative to
// SharedContextState::PurgeMemory(). Used strictly on the test main thread and
// outlived by |forward_to_| and |events_|.
class RecordingGrShaderCacheClient final
    : public raster::GrShaderCache::Client {
 public:
  RecordingGrShaderCacheClient(raster::GrShaderCache::Client* forward_to,
                               std::vector<std::string>* events)
      : forward_to_(forward_to), events_(events) {}

  void StoreShader(const std::string& key, const std::string& shader) override {
    events_->push_back("store:" + shader);
    forward_to_->StoreShader(key, shader);
  }

  void TouchShaderOnDisk(const std::string& key) override {
    events_->push_back("touch");
    forward_to_->TouchShaderOnDisk(key);
  }

 private:
  raw_ptr<raster::GrShaderCache::Client> forward_to_;
  raw_ptr<std::vector<std::string>> events_;
};

// Minimal ServiceTransferCacheEntry that runs a callback on destruction during
// SharedContextState::PurgeMemory(CRITICAL) so tests can observe purge timing
// on the test main thread.
class RecordingTransferCacheEntry final
    : public cc::ServiceTransferCacheEntryBase<
          cc::TransferCacheEntryType::kRawMemory> {
 public:
  explicit RecordingTransferCacheEntry(base::OnceClosure on_destroy)
      : on_destroy_(std::move(on_destroy)) {}

  ~RecordingTransferCacheEntry() final {
    if (on_destroy_) {
      std::move(on_destroy_).Run();
    }
  }

  size_t CachedSize() const final { return 64u; }

  bool Deserialize(GrDirectContext*,
                   skgpu::graphite::Recorder*,
                   base::span<const uint8_t>) final {
    return true;
  }

 private:
  base::OnceClosure on_destroy_;
};

}  // namespace
#endif  // BUILDFLAG(IS_COBALT) &&
        // (BUILDFLAG(IS_ANDROID) || BUILDFLAG(IS_STARBOARD))

class GpuChannelManagerTest : public GpuChannelTestCommon {
 public:
  static constexpr uint64_t kUInt64_T_Max =
      std::numeric_limits<uint64_t>::max();

  GpuChannelManagerTest()
      : GpuChannelTestCommon(true /* use_stub_bindings */) {}
  ~GpuChannelManagerTest() override = default;

  GpuChannelManager::GpuPeakMemoryMonitor* gpu_peak_memory_monitor() {
    return &channel_manager()->peak_memory_monitor_;
  }

  // Returns the peak memory usage from the channel_manager(). This will stop
  // tracking for |sequence_number|.
  uint64_t GetManagersPeakMemoryUsage(uint32_t sequence_num) {
    // Set default as max so that invalid cases can properly test 0u returns.
    uint64_t peak_memory = kUInt64_T_Max;
    auto allocation =
        channel_manager()->GetPeakMemoryUsage(sequence_num, &peak_memory);
    return peak_memory;
  }

  // Returns the peak memory usage currently stores in the GpuPeakMemoryMonitor.
  // Does not shut down tracking for |sequence_num|.
  uint64_t GetMonitorsPeakMemoryUsage(uint32_t sequence_num) {
    // Set default as max so that invalid cases can properly test 0u returns.
    uint64_t peak_memory = kUInt64_T_Max;
    auto allocation =
        channel_manager()->peak_memory_monitor_.GetPeakMemoryUsage(
            sequence_num, &peak_memory);
    return peak_memory;
  }

  // Helpers to call MemoryTracker::Observer methods of
  // GpuChannelManager::GpuPeakMemoryMonitor.
  void OnMemoryAllocatedChange(CommandBufferId id,
                               uint64_t old_size,
                               uint64_t new_size) {
    static_cast<MemoryTracker::Observer*>(gpu_peak_memory_monitor())
        ->OnMemoryAllocatedChange(id, old_size, new_size,
                                  GpuPeakMemoryAllocationSource::UNKNOWN);
  }

#if BUILDFLAG(IS_COBALT) && (BUILDFLAG(IS_ANDROID) || BUILDFLAG(IS_STARBOARD))
  raster::GrShaderCache* EmplaceGrShaderCache(
      size_t cache_limit,
      raster::GrShaderCache::Client* client = nullptr) {
    channel_manager()->gr_shader_cache_.emplace(
        cache_limit, client ? client : channel_manager());
    return channel_manager()->gr_shader_cache();
  }

  void ResetSharedContextAndShaderCache() {
    if (channel_manager()->shared_context_state_) {
      channel_manager()->shared_context_state_->MakeCurrent(nullptr);
      channel_manager()->shared_context_state_.reset();
    }
    channel_manager()->gr_shader_cache_.reset();
  }

  void HandleMemoryPressure(
      base::MemoryPressureListener::MemoryPressureLevel level) {
    channel_manager()->HandleMemoryPressure(level);
  }
#endif  // BUILDFLAG(IS_COBALT) &&
        // (BUILDFLAG(IS_ANDROID) || BUILDFLAG(IS_STARBOARD))

#if BUILDFLAG(IS_ANDROID) || BUILDFLAG(IS_COBALT)
  void TestApplicationBackgrounded(ContextType type,
                                   bool should_destroy_channel) {
    ASSERT_TRUE(channel_manager());

    int32_t kClientId = 1;
    GpuChannel* channel = CreateChannel(kClientId, true);
    EXPECT_TRUE(channel);

    int32_t kRouteId =
        static_cast<int32_t>(GpuChannelReservedRoutes::kMaxValue) + 1;
    auto init_params = mojom::CreateCommandBufferParams::New();
    init_params->share_group_id = MSG_ROUTING_NONE;
    init_params->stream_id = 0;
    init_params->stream_priority = SchedulingPriority::kNormal;
    init_params->attribs = ContextCreationAttribs();
    init_params->attribs.context_type = type;
    init_params->active_url = GURL();

    ContextResult result = ContextResult::kFatalFailure;
    Capabilities capabilities;
    GLCapabilities gl_capabilities;
    CreateCommandBuffer(*channel, std::move(init_params), kRouteId,
                        GetSharedMemoryRegion(), &result, &capabilities,
                        &gl_capabilities);
    EXPECT_EQ(result, ContextResult::kSuccess);

    auto raster_decoder_state =
        channel_manager()->GetSharedContextState(&result);
    EXPECT_EQ(result, ContextResult::kSuccess);
    ASSERT_TRUE(raster_decoder_state);

    CommandBufferStub* stub = channel->LookupCommandBuffer(kRouteId);
    EXPECT_TRUE(stub);

    channel_manager()->OnBackgroundCleanup();

    channel = channel_manager()->LookupChannel(kClientId);
    if (should_destroy_channel) {
      EXPECT_FALSE(channel);
    } else {
      EXPECT_TRUE(channel);
    }

#if BUILDFLAG(IS_COBALT)
    // With kCobaltKeepWebGLContextsOnBackground, Cobalt keeps all GL state,
    // including the shared raster state, while a stateful (WebGL) context is
    // alive. Otherwise it releases everything.
    if (should_destroy_channel) {
      ASSERT_NE(channel_manager()->GetSharedContextState(&result).get(),
                raster_decoder_state.get());
    } else {
      ASSERT_EQ(channel_manager()->GetSharedContextState(&result).get(),
                raster_decoder_state.get());
    }
#else
    // We should always clear the shared raster state on background cleanup.
    ASSERT_NE(channel_manager()->GetSharedContextState(&result).get(),
              raster_decoder_state.get());
#endif
  }
#endif

 private:
  ::base::test::TracingEnvironment tracing_environment_;
};

TEST_F(GpuChannelManagerTest, EstablishChannel) {
  int32_t kClientId = 1;
  uint64_t kClientTracingId = 1;

  ASSERT_TRUE(channel_manager());
  GpuChannel* channel = channel_manager()->EstablishChannel(
      base::UnguessableToken::Create(), kClientId, kClientTracingId, false,
      gfx::GpuExtraInfo(), /*gpu_memory_buffer_factory=*/nullptr);
  EXPECT_TRUE(channel);
  EXPECT_EQ(channel_manager()->LookupChannel(kClientId), channel);
}

#if BUILDFLAG(IS_ANDROID) || BUILDFLAG(IS_COBALT)
TEST_F(GpuChannelManagerTest, OnBackgroundedWithoutWebGL) {
  TestApplicationBackgrounded(CONTEXT_TYPE_OPENGLES2, true);
}

#if BUILDFLAG(IS_COBALT)
TEST_F(GpuChannelManagerTest, OnBackgroundedWithWebGL) {
  // kCobaltKeepWebGLContextsOnBackground is disabled by default.
  TestApplicationBackgrounded(CONTEXT_TYPE_WEBGL2, true);
}

TEST_F(GpuChannelManagerTest, OnBackgroundedWithWebGLKeepContextsEnabled) {
  base::test::ScopedFeatureList feature_list(
      features::kCobaltKeepWebGLContextsOnBackground);
  TestApplicationBackgrounded(CONTEXT_TYPE_WEBGL2, false);
}

TEST_F(GpuChannelManagerTest, OnBackgroundedWithoutWebGLKeepContextsEnabled) {
  base::test::ScopedFeatureList feature_list(
      features::kCobaltKeepWebGLContextsOnBackground);
  TestApplicationBackgrounded(CONTEXT_TYPE_OPENGLES2, true);
}

#if BUILDFLAG(IS_ANDROID) || BUILDFLAG(IS_STARBOARD)
// User journey: On a warm Starboard or Android (--use-starboard-lifecycle)
// launch, GpuChannelManager receives CRITICAL memory pressure while foreground,
// then conceals via OnBackgroundCleanup(). Unread preloaded GrShaderCache
// entries must survive foreground CRITICAL pressure and be evicted immediately
// during conceal cleanup (along with any late-arriving preloads during conceal)
// without altering application_backgrounded_ state.
TEST_F(GpuChannelManagerTest,
       OnBackgroundCleanupEvictsUnreadPreloadedShadersAfterForegroundPurge) {
  base::test::ScopedFeatureList feature_list(
      features::kCobaltGpuShaderDiskCache);
  constexpr size_t kCacheLimit = 1024u;
  raster::GrShaderCache* shader_cache = EmplaceGrShaderCache(kCacheLimit);
  ASSERT_TRUE(shader_cache);

  const std::string encoded_key = base::Base64Encode("startup_shader");
  shader_cache->PopulateCache(encoded_key, "shader_blob");
  EXPECT_FALSE(channel_manager()->application_backgrounded());
  EXPECT_EQ(shader_cache->num_cache_entries(), 1u);

  // Foreground CRITICAL pressure keeps unread preloaded shaders.
  HandleMemoryPressure(
      base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_CRITICAL);
  EXPECT_EQ(shader_cache->num_cache_entries(), 1u);

  // Conceal via OnBackgroundCleanup() flushes and clears unread preloaded
  // shaders to 0 bytes without changing application_backgrounded_.
  channel_manager()->OnBackgroundCleanup();
  EXPECT_FALSE(channel_manager()->application_backgrounded());
  EXPECT_EQ(shader_cache->num_cache_entries(), 0u);

  // Late-arriving unread preloaded entries populated after conceal cleanup are
  // evicted by concealed CRITICAL pressure, and foregrounding restores
  // foreground protection.
  shader_cache->PopulateCache(encoded_key, "shader_blob");
  HandleMemoryPressure(
      base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_CRITICAL);
  EXPECT_EQ(shader_cache->num_cache_entries(), 0u);

  channel_manager()->OnApplicationForegounded();
  shader_cache->PopulateCache(encoded_key, "shader_blob");
  HandleMemoryPressure(
      base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_CRITICAL);
  EXPECT_EQ(shader_cache->num_cache_entries(), 1u);
}

// User journey: On conceal cleanup while a WebGL2 context is kept alive via
// kCobaltKeepWebGLContextsOnBackground, GpuChannelManager must preserve the
// WebGL channel and shared context state while still clearing unread preloaded
// GrShaderCache entries to 0 bytes and evicting late-arriving preloads under
// concealed CRITICAL pressure.
TEST_F(GpuChannelManagerTest,
       OnBackgroundCleanupWithWebGLKeepContextsClearsGrShaderCache) {
  base::test::ScopedFeatureList feature_list;
  feature_list.InitWithFeatures(
      {features::kCobaltGpuShaderDiskCache,
       features::kCobaltKeepWebGLContextsOnBackground},
      {});
  constexpr size_t kCacheLimit = 1024u;
  raster::GrShaderCache* shader_cache = EmplaceGrShaderCache(kCacheLimit);
  ASSERT_TRUE(shader_cache);

  const std::string encoded_key = base::Base64Encode("startup_shader");
  shader_cache->PopulateCache(encoded_key, "shader_blob");
  EXPECT_EQ(shader_cache->num_cache_entries(), 1u);

  TestApplicationBackgrounded(CONTEXT_TYPE_WEBGL2,
                              /*should_destroy_channel=*/false);
  EXPECT_EQ(shader_cache->num_cache_entries(), 0u);
  EXPECT_EQ(shader_cache->curr_size_bytes_for_testing(), 0u);

  shader_cache->PopulateCache(encoded_key, "shader_blob");
  HandleMemoryPressure(
      base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_CRITICAL);
  EXPECT_EQ(shader_cache->num_cache_entries(), 0u);
}

// User journey: When backgrounding while SharedContextState is active,
// GpuChannelManager flushes pre-existing deferred shader writes before
// SharedContextState::PurgeMemory(CRITICAL) so context-loss teardown cannot
// drop them, then flushes anything added during the context purge and clears
// GrShaderCache to 0 bytes afterward.
TEST_F(GpuChannelManagerTest,
       OnApplicationBackgroundedFlushesBeforeAndClearsAfterSharedContextPurge) {
  base::test::ScopedFeatureList feature_list(
      features::kCobaltGpuShaderDiskCache);
  std::vector<std::string> events;
  RecordingGrShaderCacheClient client(channel_manager(), &events);
  scoped_refptr<SharedContextState> shared_context_state;
  base::ScopedClosureRunner cleanup(base::BindLambdaForTesting([&] {
    shared_context_state.reset();
    ResetSharedContextAndShaderCache();
  }));

  raster::GrShaderCache* shader_cache = EmplaceGrShaderCache(1024u, &client);
  ASSERT_TRUE(shader_cache);

  ContextResult result = ContextResult::kFatalFailure;
  shared_context_state = channel_manager()->GetSharedContextState(&result);
  ASSERT_EQ(result, ContextResult::kSuccess);
  ASSERT_TRUE(shared_context_state);
  ASSERT_TRUE(shared_context_state->transfer_cache());

  {
    raster::GrShaderCache::ScopedCacheUse cache_use(shader_cache,
                                                    /*client_id=*/1);
    auto pre_key = SkData::MakeWithCString("pre_purge_key");
    constexpr std::string_view kPrePurge = "pre_purge";
    auto pre_blob = SkData::MakeWithCopy(kPrePurge.data(), kPrePurge.size());
    shader_cache->store(*pre_key, *pre_blob);
  }
  ASSERT_TRUE(events.empty());

  shared_context_state->transfer_cache()->CreateLocalEntry(
      ServiceTransferCache::EntryKey(/*decoder_id=*/1,
                                     cc::TransferCacheEntryType::kRawMemory,
                                     /*entry_id=*/1),
      std::make_unique<RecordingTransferCacheEntry>(
          base::BindLambdaForTesting([&] {
            events.push_back("purge");
            // Cache was flushed before PurgeMemory(CRITICAL), not cleared yet.
            EXPECT_EQ(shader_cache->num_cache_entries(), 1u);
            raster::GrShaderCache::ScopedCacheUse cache_use(shader_cache,
                                                            /*client_id=*/1);
            auto during_key = SkData::MakeWithCString("during_purge_key");
            constexpr std::string_view kDuringPurge = "during_purge";
            auto during_blob =
                SkData::MakeWithCopy(kDuringPurge.data(), kDuringPurge.size());
            shader_cache->store(*during_key, *during_blob);
          })));

  channel_manager()->OnApplicationBackgrounded();
  EXPECT_THAT(events, ::testing::ElementsAre("store:pre_purge", "purge",
                                             "store:during_purge"));
  EXPECT_EQ(shader_cache->num_cache_entries(), 0u);
  EXPECT_EQ(shader_cache->curr_size_bytes_for_testing(), 0u);
}

// User journey: When kCobaltGpuShaderDiskCache is disabled (control arm),
// OnBackgroundCleanup() and OnApplicationBackgrounded() must not run the
// feature-gated cache clear, while foreground CRITICAL memory pressure retains
// default eviction of unread preloaded entries.
TEST_F(GpuChannelManagerTest,
       FeatureDisabledPreservesPreExistingPurgeAndConcealBehavior) {
  base::test::ScopedFeatureList feature_list;
  feature_list.InitAndDisableFeature(features::kCobaltGpuShaderDiskCache);
  constexpr size_t kCacheLimit = 1024u;
  raster::GrShaderCache* shader_cache = EmplaceGrShaderCache(kCacheLimit);
  ASSERT_TRUE(shader_cache);

  const std::string encoded_key = base::Base64Encode("startup_shader");
  shader_cache->PopulateCache(encoded_key, "shader_blob");
  EXPECT_EQ(shader_cache->num_cache_entries(), 1u);

  channel_manager()->OnBackgroundCleanup();
  EXPECT_EQ(shader_cache->num_cache_entries(), 1u);

  channel_manager()->OnApplicationBackgrounded();
  EXPECT_EQ(shader_cache->num_cache_entries(), 1u);

  channel_manager()->OnApplicationForegounded();
  HandleMemoryPressure(
      base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_CRITICAL);
  EXPECT_EQ(shader_cache->num_cache_entries(), 0u);
}

// User journey: On Android, hiding the app invokes OnApplicationBackgrounded()
// and resuming invokes OnApplicationForegounded(). Unread preloaded shaders
// must be evicted on backgrounding and on subsequent background CRITICAL
// pressure, and protected again once foregrounded.
TEST_F(
    GpuChannelManagerTest,
    OnApplicationBackgroundedEvictsUnreadPreloadedShadersAndRestoresOnResume) {
  base::test::ScopedFeatureList feature_list(
      features::kCobaltGpuShaderDiskCache);
  constexpr size_t kCacheLimit = 1024u;
  raster::GrShaderCache* shader_cache = EmplaceGrShaderCache(kCacheLimit);
  ASSERT_TRUE(shader_cache);

  const std::string encoded_key = base::Base64Encode("startup_shader");
  shader_cache->PopulateCache(encoded_key, "shader_blob");
  EXPECT_EQ(shader_cache->num_cache_entries(), 1u);

  // Backgrounding evicts unread preloaded shaders immediately even if no
  // subsequent CRITICAL signal arrives.
  channel_manager()->OnApplicationBackgrounded();
  EXPECT_TRUE(channel_manager()->application_backgrounded());
  EXPECT_EQ(shader_cache->num_cache_entries(), 0u);

  // Any unread entries populated while backgrounded are also evicted on
  // CRITICAL pressure.
  shader_cache->PopulateCache(encoded_key, "shader_blob");
  HandleMemoryPressure(
      base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_CRITICAL);
  EXPECT_EQ(shader_cache->num_cache_entries(), 0u);

  // Foregrounding restores foreground protection for unread preloaded entries.
  channel_manager()->OnApplicationForegounded();
  EXPECT_FALSE(channel_manager()->application_backgrounded());
  shader_cache->PopulateCache(encoded_key, "shader_blob");
  HandleMemoryPressure(
      base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_CRITICAL);
  EXPECT_EQ(shader_cache->num_cache_entries(), 1u);
}
#endif  // BUILDFLAG(IS_ANDROID) || BUILDFLAG(IS_STARBOARD)
#else
TEST_F(GpuChannelManagerTest, OnBackgroundedWithWebGL) {
  TestApplicationBackgrounded(CONTEXT_TYPE_WEBGL2, false);
}
#endif  // BUILDFLAG(IS_COBALT)

#endif

// Tests that peak memory usage is only reported for valid sequence numbers,
// and that polling shuts down the monitoring.
TEST_F(GpuChannelManagerTest, GpuPeakMemoryOnlyReportedForValidSequence) {
#if !BUILDFLAG(ENABLE_COBALT_HERMETIC_HACKS)
  base::test::TestTraceProcessor ttp;
  ttp.StartTrace("gpu");
#endif

  GpuChannelManager* manager = channel_manager();
  const CommandBufferId buffer_id =
      CommandBufferIdFromChannelAndRoute(42, 1337);
  const uint64_t current_memory = 42;
  OnMemoryAllocatedChange(buffer_id, 0u, current_memory);

  const uint32_t sequence_num = 1;
  manager->StartPeakMemoryMonitor(sequence_num);
  EXPECT_EQ(current_memory, GetMonitorsPeakMemoryUsage(sequence_num));

  // With no request to listen to memory it should report 0.
  const uint32_t invalid_sequence_num = 1337;
  EXPECT_EQ(0u, GetMonitorsPeakMemoryUsage(invalid_sequence_num));
  EXPECT_EQ(0u, GetManagersPeakMemoryUsage(invalid_sequence_num));

  // The valid sequence should receive a report.
  EXPECT_EQ(current_memory, GetManagersPeakMemoryUsage(sequence_num));
  // However it should be shut-down and no longer report anything.
  EXPECT_EQ(0u, GetMonitorsPeakMemoryUsage(sequence_num));
  EXPECT_EQ(0u, GetManagersPeakMemoryUsage(sequence_num));

#if !BUILDFLAG(ENABLE_COBALT_HERMETIC_HACKS)
  absl::Status status = ttp.StopAndParseTrace();
  ASSERT_TRUE(status.ok()) << status.message();
  std::string query =
      R"(
      SELECT
        EXTRACT_ARG(arg_set_id, 'debug.start') AS start,
        (
          SELECT COUNT(*)
          FROM args
          WHERE args.arg_set_id = slice.arg_set_id
                AND args.key GLOB 'debug.start_sources*'
        ) > 0 AS has_start_sources,
        EXTRACT_ARG(arg_set_id, 'debug.peak') AS peak,
        (
          SELECT COUNT(*)
          FROM args
          WHERE args.arg_set_id = slice.arg_set_id
                AND args.key GLOB 'debug.end_sources*'
        ) > 0 AS has_end_sources
      FROM slice
      where name = 'PeakMemoryTracking'
      ORDER BY ts ASC
      )";
  auto result = ttp.RunQuery(query);
  ASSERT_TRUE(result.has_value()) << result.error();
  EXPECT_THAT(result.value(),
              ::testing::ElementsAre(
                  std::vector<std::string>{"start", "has_start_sources", "peak",
                                           "has_end_sources"},
                  std::vector<std::string>{
                      base::StringPrintf("%" PRIu64, current_memory), "1",
                      base::StringPrintf("%" PRIu64, current_memory), "1"}));
#endif
}

// Tests that while a channel may exist for longer than a request to monitor,
// that only peaks seen are reported.
TEST_F(GpuChannelManagerTest,
       GpuPeakMemoryOnlyReportsPeaksFromObservationTime) {
  GpuChannelManager* manager = channel_manager();

  const CommandBufferId buffer_id =
      CommandBufferIdFromChannelAndRoute(42, 1337);
  const uint64_t initial_memory = 42;
  OnMemoryAllocatedChange(buffer_id, 0u, initial_memory);
  const uint64_t reduced_memory = 2;
  OnMemoryAllocatedChange(buffer_id, initial_memory, reduced_memory);

  const uint32_t sequence_num = 1;
  manager->StartPeakMemoryMonitor(sequence_num);
  EXPECT_EQ(reduced_memory, GetMonitorsPeakMemoryUsage(sequence_num));

  // While not the peak memory for the lifetime of |buffer_id| this should be
  // the peak seen during the observation of |sequence_num|.
  const uint64_t localized_peak_memory = 24;
  OnMemoryAllocatedChange(buffer_id, reduced_memory, localized_peak_memory);
  EXPECT_EQ(localized_peak_memory, GetManagersPeakMemoryUsage(sequence_num));
}

// Checks that when there are more than one sequence, that each has a separately
// calulcated peak.
TEST_F(GpuChannelManagerTest, GetPeakMemoryUsageCalculatedPerSequence) {
  GpuChannelManager* manager = channel_manager();

  const CommandBufferId buffer_id =
      CommandBufferIdFromChannelAndRoute(42, 1337);
  const uint64_t initial_memory = 42;
  OnMemoryAllocatedChange(buffer_id, 0u, initial_memory);

  // Start the first sequence so it is the only one to see the peak of
  // |initial_memory|.
  const uint32_t sequence_num_1 = 1;
  manager->StartPeakMemoryMonitor(sequence_num_1);

  // Reduce the memory before the second sequence starts.
  const uint64_t reduced_memory = 2;
  OnMemoryAllocatedChange(buffer_id, initial_memory, reduced_memory);

  const uint32_t sequence_num_2 = 2;
  manager->StartPeakMemoryMonitor(sequence_num_2);
  const uint64_t localized_peak_memory = 24;
  OnMemoryAllocatedChange(buffer_id, reduced_memory, localized_peak_memory);

  EXPECT_EQ(initial_memory, GetManagersPeakMemoryUsage(sequence_num_1));
  EXPECT_EQ(localized_peak_memory, GetManagersPeakMemoryUsage(sequence_num_2));
}

#if BUILDFLAG(IS_COBALT)
// Covers the user journey where a GPU startup task (such as GPU memory
// ablation) registers while EGL initialization is deferred during preload and
// runs exactly once when the first Reveal creates the default offscreen
// surface, without re-running on subsequent Conceal/Reveal cycles.
TEST_F(GpuChannelManagerTest, RunsOffscreenSurfaceReadyCallbacksOnce) {
  scoped_refptr<gl::GLSurface> original_surface =
      channel_manager()->default_offscreen_surface();
  ASSERT_NE(original_surface, nullptr);

  channel_manager()->SetDefaultOffscreenSurface(nullptr);
  EXPECT_EQ(channel_manager()->default_offscreen_surface(), nullptr);

  int runs = 0;
  channel_manager()->RunWhenDefaultOffscreenSurfaceReady(
      base::BindLambdaForTesting([&]() { ++runs; }));
  EXPECT_EQ(runs, 0);

  channel_manager()->SetDefaultOffscreenSurface(original_surface);
  EXPECT_EQ(runs, 1);

  channel_manager()->SetDefaultOffscreenSurface(nullptr);
  channel_manager()->SetDefaultOffscreenSurface(original_surface);
  EXPECT_EQ(runs, 1);
}

// Covers the user journey where Cobalt launches directly into a visible state
// (default offscreen surface already initialized), verifying that a task
// registered with RunWhenDefaultOffscreenSurfaceReady executes immediately.
TEST_F(GpuChannelManagerTest,
       RunsOffscreenSurfaceReadyImmediatelyWhenAlreadySet) {
  ASSERT_NE(channel_manager()->default_offscreen_surface(), nullptr);

  int runs = 0;
  channel_manager()->RunWhenDefaultOffscreenSurfaceReady(
      base::BindLambdaForTesting([&]() { ++runs; }));
  EXPECT_EQ(runs, 1);
}
#endif  // BUILDFLAG(IS_COBALT)

}  // namespace gpu
