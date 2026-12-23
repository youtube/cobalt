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

#ifndef MEDIA_FILTERS_COBALT_SOURCE_BUFFER_STREAM_H_
#define MEDIA_FILTERS_COBALT_SOURCE_BUFFER_STREAM_H_

#include <stddef.h>
#include <stdint.h>

#include <optional>
#include <utility>

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/time/time.h"
#include "base/tracing_buildflags.h"
#include "media/base/media_export.h"
#include "media/base/timestamp_constants.h"
#include "media/base/video_decoder_config.h"
#include "media/filters/source_buffer_stream.h"

namespace media {

// Video-only SourceBufferStream subclass that isolates Cobalt's adaptive MSE
// eviction policy (CobaltMseEviction) and Perfetto video buffer tracing from
// upstream SourceBufferStream. Proactive eviction applies only to video
// SourceBuffers that opt in via MIME type; all other streams keep stock
// eviction behavior.
//
// Expected lifetime and ownership: Created lazily and owned by
// ChunkDemuxerStream for video tracks when kCobaltMseEviction is enabled, and
// destroyed with that ChunkDemuxerStream. The |media_log| passed to the
// constructor is non-owning and must outlive this stream.
//
// Threading model: Not thread-safe, and not Thread/TaskRunner-affine. Matching
// SourceBufferStream, it may be used from any Thread/TaskRunner with external
// synchronization (ChunkDemuxerStream::lock_ in production), and destroyed once
// concurrent accesses have stopped.
class MEDIA_EXPORT CobaltSourceBufferStream : public SourceBufferStream {
 public:
  struct PoolMemoryStats {
    uint64_t allocated = 0;
    uint64_t capacity = 0;
  };
  using PoolMemoryStatsCB = base::RepeatingCallback<PoolMemoryStats()>;

  CobaltSourceBufferStream(const VideoDecoderConfig& video_config,
                           MediaLog* media_log);

  CobaltSourceBufferStream(const CobaltSourceBufferStream&) = delete;
  CobaltSourceBufferStream& operator=(const CobaltSourceBufferStream&) = delete;

  ~CobaltSourceBufferStream() override;

  // SourceBufferStream overrides.
  bool GarbageCollectIfNeeded(base::TimeDelta media_time,
                              size_t newDataSize) override;
  void Seek(base::TimeDelta timestamp) override;
  bool UpdateVideoConfig(const VideoDecoderConfig& config,
                         bool allow_codec_change) override;

  void SetPoolMemoryStatsCallbackForTesting(PoolMemoryStatsCB cb) {
    pool_memory_stats_cb_for_testing_ = std::move(cb);
  }

  bool HasAheadPreloadRangeForTesting() const {
    return ahead_preload_range_ != nullptr;
  }

 private:
  struct EvictionConfig {
    bool has_proactive_policy = false;
    size_t back_budget_bytes = 0;                 // 0 = disabled.
    base::TimeDelta back_horizon = kNoTimestamp;  // kNoTimestamp = unset.
    base::TimeDelta reach_horizon;                // <= 0 = unset.
  };

  // SourceBufferStream range/append lifecycle hooks.
  void OnRangeCreatedByAppend(SourceBufferRange* range) override;
  void OnRangeMerged(SourceBufferRange* merged_from,
                     SourceBufferRange* merged_into) override;
  void OnRangeWillBeRemoved(SourceBufferRange* range) override;
  void OnSelectedRangeChanged(SourceBufferRange* range) override;
  void OnAppendCompleted(const BufferQueue& buffers) override;

  // Resolves the CobaltMseEviction feature flag and parameters. Returns an
  // inactive config unless the SourceBuffer opted in (see
  // |proactive_eviction_allowed_|).
  EvictionConfig GetEvictionConfig() const;

  // Updates |proactive_eviction_allowed_| from the MIME type of |config|.
  void UpdateProactiveEvictionAllowed(const VideoDecoderConfig& config);

  // Returns true if |range| is currently owned by |ranges_|.
  bool IsRangeInList(const SourceBufferRange* range) const;

  // Returns the end timestamp of |track_buffer_|, or kNoTimestamp when empty.
  base::TimeDelta TrackBufferEnd() const;

  // Selects the largest quantized back-horizon rung in {31 s, 21 s, 11 s}
  // whose estimated byte cost fits within |back_budget_bytes| using the
  // stream's live bitrate across |ranges_| (defaulting to 31 s while total
  // buffered duration is under 2 s).
  base::TimeDelta ComputeQuantizedBackHorizon(size_t back_budget_bytes) const;

  // Returns current Starboard media pool allocated/capacity bytes (or the test
  // override when installed).
  PoolMemoryStats GetPoolMemoryStats() const;

  // Caps |bytes_to_free| by the committed pool slack needed to absorb
  // |new_data_size| while preserving fragmentation headroom.
  size_t ApplyPoolSlackLimit(
      size_t bytes_to_free,
      size_t new_data_size,
      size_t bytes_freed_so_far,
      std::optional<uint64_t> pool_allocated_before_reach) const;

  // Trims whole GOPs starting at or beyond |reach_cutoff| from the back of
  // |*itr| up to |max_trim_bytes|. Returns bytes freed.
  size_t TrimAheadRangeTail(RangeList::iterator itr,
                            base::TimeDelta start,
                            base::TimeDelta reach_cutoff,
                            size_t max_trim_bytes);

  // Drops disjoint buffered ranges that the playhead cannot reach within
  // |reach_horizon| ahead (or |max(reach_horizon, back_horizon)| behind), and
  // trims whole GOPs beyond |ahead_anchor + reach_horizon| from the far end of
  // kept ahead-ranges up to |max_tail_trim_bytes|. Preserves
  // |ahead_preload_range_| within its safety cap so pseudo-gapless Shorts/DIBS
  // +100 s preloads survive loops and early appends. Returns bytes freed.
  size_t EvictUnreachableRanges(base::TimeDelta media_time,
                                base::TimeDelta reach_horizon,
                                base::TimeDelta back_horizon,
                                size_t max_tail_trim_bytes);

  // Runs CobaltMseEviction proactive policies (reachability and back horizon,
  // with the 12 MiB retention floor and pool-slack gating). Returns total
  // bytes freed proactively.
  size_t RunProactiveEviction(const EvictionConfig& config,
                              base::TimeDelta media_time,
                              size_t new_data_size,
                              size_t ranges_size);

  // Emits Perfetto "media" counters for this video stream and the Starboard
  // media pool. No-op when the "media" trace category is disabled.
  void RecordVideoTraceCounters(base::TimeDelta media_time,
                                std::optional<size_t> bytes_evicted) const;

#if BUILDFLAG(ENABLE_BASE_TRACING)
  // Unique per-stream ID for Perfetto counter tracks.
  uint64_t trace_stream_id_ = 0;
#endif  // BUILDFLAG(ENABLE_BASE_TRACING)

  // Last playhead timestamp seen by GarbageCollectIfNeeded() or Seek(), used
  // for ahead-preload anchoring and video trace counter emission in
  // OnAppendCompleted().
  base::TimeDelta last_media_time_ = kNoTimestamp;

  // True if the web app allowed CobaltMseEviction's proactive policies on this
  // video SourceBuffer with the "enableproactiveeviction=true" MIME type
  // parameter. Proactive eviction removes data the app did not ask to remove
  // and that fits in the memory limit, so it is only safe when the app can
  // append that data again (it cannot, for example, while several back-to-back
  // playbacks share one SourceBuffer). Without the parameter stock Chromium
  // MSE eviction applies.
  bool proactive_eviction_allowed_ = false;

  // True if Append() completed at least once since the most recent Seek().
  // Distinguishes prebuffering-before-seek from a stale append range left
  // behind by a seek.
  bool appended_since_last_seek_ = false;

  // Largest single video buffer appended to this stream; used to scale
  // ride-the-slack fragmentation headroom to content bitrate/resolution.
  size_t max_appended_buffer_bytes_ = 0;

  // Tracks a newly created range across the body of Append() until
  // OnAppendCompleted() consumes it; cleared if merged into a prior range,
  // selected, or removed. Destroyed before base |ranges_|.
  raw_ptr<SourceBufferRange> newly_created_range_ = nullptr;

  // Single latest disjoint range newly appended beyond |reach_horizon| ahead of
  // active playback (e.g. TVHTML5 pseudo-gapless Shorts/DIBS +100 s preload).
  // Destroyed before base |ranges_|; always cleared when selected, merged into
  // selected, skipped by Seek(), or removed/popped from |ranges_|.
  raw_ptr<SourceBufferRange> ahead_preload_range_ = nullptr;

  PoolMemoryStatsCB pool_memory_stats_cb_for_testing_;
};

}  // namespace media

#endif  // MEDIA_FILTERS_COBALT_SOURCE_BUFFER_STREAM_H_
