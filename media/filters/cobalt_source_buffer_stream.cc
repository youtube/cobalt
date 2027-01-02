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

#include "media/filters/cobalt_source_buffer_stream.h"

#include <algorithm>
#include <limits>
#include <string_view>
#include <utility>

#include "base/check.h"
#include "base/check_op.h"
#include "base/feature_list.h"
#include "base/numerics/clamped_math.h"
#include "base/numerics/safe_conversions.h"
#include "base/strings/string_split.h"
#include "base/trace_event/trace_event.h"
#include "base/tracing_buildflags.h"
#include "media/base/media_client.h"
#include "media/base/media_switches.h"

#if BUILDFLAG(ENABLE_BASE_TRACING)
#include <atomic>
#endif  // BUILDFLAG(ENABLE_BASE_TRACING)

namespace media {

namespace {

// Small-video retention floor: skip proactive horizon/reachability eviction
// while the video stream holds at most 12 MiB.
constexpr size_t kCobaltSmallVideoFloorBytes = 12 * 1024 * 1024;

// Multiple of the stream's largest appended buffer reserved as fragmentation
// headroom inside committed pool capacity for ride-the-slack eviction, so
// large keyframes fit into free holes without forcing a new slab when
// evictable back buffer remains (scales across 1080p / 4K / 8K; capped at 1/8
// of pool capacity).
constexpr uint64_t kSlackHeadroomMaxBufferMultiplier = 8;

// Safety ceilings for protecting a single newly-appended disjoint ahead-preload
// range (e.g. TVHTML5 pseudo-gapless Shorts/DIBS +100 s preload) from
// reachability eviction. Large or long stale ranges never qualify.
constexpr size_t kCobaltAheadPreloadMaxBytes = 8 * 1024 * 1024;
constexpr base::TimeDelta kCobaltAheadPreloadMaxDuration = base::Seconds(15);

// MIME type parameter of a video SourceBuffer that allows CobaltMseEviction's
// proactive policies on it.
constexpr std::string_view kProactiveEvictionMimeParam =
    "enableproactiveeviction=true";

#if BUILDFLAG(ENABLE_BASE_TRACING)
// Matches SourceBufferStream's seek-to-start fudge room when reporting
// forward/back buffer counters at stream start.
constexpr base::TimeDelta kSeekToStartFudgeRoom = base::Milliseconds(1000);

constexpr char kVideoBufferedBytesTrack[] = "CobaltMse.VideoBufferedBytes";
constexpr char kVideoRangeCountTrack[] = "CobaltMse.VideoRangeCount";
constexpr char kVideoBackBufferMsTrack[] = "CobaltMse.VideoBackBufferMs";
constexpr char kVideoForwardBufferMsTrack[] = "CobaltMse.VideoForwardBufferMs";
constexpr char kVideoEvictedBytesTrack[] = "CobaltMse.VideoEvictedBytes";

uint64_t NextVideoTraceStreamId() {
  static std::atomic<uint64_t> next_id{1};
  return next_id.fetch_add(1, std::memory_order_relaxed);
}
#endif  // BUILDFLAG(ENABLE_BASE_TRACING)

bool IsRangeListSorted(const SourceBufferStream::RangeList& ranges) {
  base::TimeDelta prev = kNoTimestamp;
  for (const auto& range_ptr : ranges) {
    if (prev != kNoTimestamp && prev >= range_ptr->GetStartTimestamp()) {
      return false;
    }
    prev = range_ptr->GetBufferedEndTimestamp();
  }
  return true;
}

bool IsWithinAheadPreloadCap(const SourceBufferRange& range) {
  const base::TimeDelta start = range.GetStartTimestamp();
  const base::TimeDelta end = range.GetBufferedEndTimestamp();
  return range.GetMemoryUsage() <= kCobaltAheadPreloadMaxBytes &&
         start != kNoTimestamp && end != kNoTimestamp && end >= start &&
         (end - start) <= kCobaltAheadPreloadMaxDuration;
}

size_t MiBToBytesClamped(int mb) {
  if (mb <= 0) {
    return 0;
  }
  constexpr size_t kBytesPerMiB = 1024 * 1024;
  return base::ClampMul(static_cast<size_t>(mb), kBytesPerMiB);
}

}  // namespace

CobaltSourceBufferStream::CobaltSourceBufferStream(
    const VideoDecoderConfig& video_config,
    MediaLog* media_log)
    : SourceBufferStream(video_config, media_log)
#if BUILDFLAG(ENABLE_BASE_TRACING)
      ,
      trace_stream_id_(NextVideoTraceStreamId())
#endif  // BUILDFLAG(ENABLE_BASE_TRACING)
{
  DCHECK_EQ(GetType(), SourceBufferStreamType::kVideo);
  UpdateProactiveEvictionAllowed(video_config);
}

CobaltSourceBufferStream::~CobaltSourceBufferStream() {
#if BUILDFLAG(ENABLE_BASE_TRACING)
  bool trace_events_enabled = false;
  TRACE_EVENT_CATEGORY_GROUP_ENABLED("media", &trace_events_enabled);
  if (trace_events_enabled) {
    TRACE_COUNTER(
        "media",
        perfetto::CounterTrack(kVideoBufferedBytesTrack, trace_stream_id_),
        int64_t{0});
    TRACE_COUNTER(
        "media",
        perfetto::CounterTrack(kVideoRangeCountTrack, trace_stream_id_),
        int64_t{0});
    TRACE_COUNTER(
        "media",
        perfetto::CounterTrack(kVideoBackBufferMsTrack, trace_stream_id_),
        int64_t{0});
    TRACE_COUNTER(
        "media",
        perfetto::CounterTrack(kVideoForwardBufferMsTrack, trace_stream_id_),
        int64_t{0});
  }
#endif  // BUILDFLAG(ENABLE_BASE_TRACING)
}

bool CobaltSourceBufferStream::GarbageCollectIfNeeded(
    base::TimeDelta media_time,
    size_t newDataSize) {
  DCHECK(media_time != kNoTimestamp);
  size_t ranges_size = GetMemoryUsage();
  last_media_time_ = media_time;

  struct ScopedGcTrace {
    const raw_ptr<CobaltSourceBufferStream> stream;
    const base::TimeDelta media_time;
    size_t bytes_freed = 0;
    bool succeeded = false;

    ScopedGcTrace(CobaltSourceBufferStream* s,
                  base::TimeDelta mt,
                  [[maybe_unused]] size_t new_data_bytes,
                  [[maybe_unused]] size_t bytes_before)
        : stream(s), media_time(mt) {
      TRACE_EVENT_BEGIN(
          "media", "SourceBufferStream::GarbageCollectIfNeeded", "stream_type",
          "video", "media_time_ms", mt.InMilliseconds(), "new_data_bytes",
          base::saturated_cast<int64_t>(new_data_bytes), "bytes_before",
          base::saturated_cast<int64_t>(bytes_before));
    }
    ~ScopedGcTrace() {
      TRACE_EVENT_END("media", "bytes_freed",
                      base::saturated_cast<int64_t>(bytes_freed), "succeeded",
                      succeeded);
      stream->RecordVideoTraceCounters(media_time, bytes_freed);
    }
  };
  ScopedGcTrace gc_trace(this, media_time, newDataSize, ranges_size);

  // Let base handle sanity/overflow checks (including MEDIA_LOG reporting).
  if ((newDataSize > memory_limit_) ||
      (ranges_size > std::numeric_limits<size_t>::max() - newDataSize)) {
    return SourceBufferStream::GarbageCollectIfNeeded(media_time, newDataSize);
  }

  const EvictionConfig cobalt_config = GetEvictionConfig();
  size_t proactive_bytes_freed = 0;
  if (cobalt_config.has_proactive_policy && !end_of_stream_ &&
      !ranges_.empty() &&
      ranges_size + newDataSize > kCobaltSmallVideoFloorBytes) {
    proactive_bytes_freed = RunProactiveEviction(cobalt_config, media_time,
                                                 newDataSize, ranges_size);
    if (proactive_bytes_freed > 0) {
      gc_trace.bytes_freed = proactive_bytes_freed;
      if (ranges_.empty()) {
        // Avoid entering base GC when ranges_ is now empty (the seek-pending
        // path in base GC assumes non-empty ranges_).
        gc_trace.succeeded = true;
        return true;
      }
    }
  }

  const size_t ranges_size_before_stock = GetMemoryUsage();
  const bool succeeded =
      SourceBufferStream::GarbageCollectIfNeeded(media_time, newDataSize);
  const size_t ranges_size_after_stock = GetMemoryUsage();
  const size_t stock_bytes_freed =
      base::ClampSub(ranges_size_before_stock, ranges_size_after_stock);
  gc_trace.bytes_freed = proactive_bytes_freed + stock_bytes_freed;
  gc_trace.succeeded = succeeded;
  return succeeded;
}

void CobaltSourceBufferStream::Seek(base::TimeDelta timestamp) {
  last_media_time_ = timestamp;
  appended_since_last_seek_ = false;
  if (ahead_preload_range_) {
    // Belt-and-braces liveness check since Cobalt disables BackupRefPtr.
    if (!IsRangeInList(ahead_preload_range_)) {
      ahead_preload_range_ = nullptr;
    } else {
      const base::TimeDelta preload_start =
          ahead_preload_range_->GetStartTimestamp();
      if (preload_start == kNoTimestamp || timestamp >= preload_start) {
        ahead_preload_range_ = nullptr;
      }
    }
  }
  struct ScopedSeekTrace {
    const raw_ptr<CobaltSourceBufferStream> stream;
    const base::TimeDelta timestamp;
    ~ScopedSeekTrace() {
      stream->RecordVideoTraceCounters(timestamp, std::nullopt);
    }
  } seek_trace{this, timestamp};

  SourceBufferStream::Seek(timestamp);
}

bool CobaltSourceBufferStream::UpdateVideoConfig(
    const VideoDecoderConfig& config,
    bool allow_codec_change) {
  if (!SourceBufferStream::UpdateVideoConfig(config, allow_codec_change)) {
    return false;
  }
  UpdateProactiveEvictionAllowed(config);
  return true;
}

void CobaltSourceBufferStream::OnRangeCreatedByAppend(
    SourceBufferRange* range) {
  newly_created_range_ = range;
}

void CobaltSourceBufferStream::OnRangeMerged(SourceBufferRange* merged_from,
                                             SourceBufferRange* merged_into) {
  if (merged_from == newly_created_range_) {
    newly_created_range_ = nullptr;
  }
  if (merged_from == ahead_preload_range_) {
    ahead_preload_range_ =
        merged_into == selected_range_ ? nullptr : merged_into;
  }
}

void CobaltSourceBufferStream::OnRangeWillBeRemoved(SourceBufferRange* range) {
  if (range == newly_created_range_) {
    newly_created_range_ = nullptr;
  }
  if (range == ahead_preload_range_) {
    ahead_preload_range_ = nullptr;
  }
}

void CobaltSourceBufferStream::OnSelectedRangeChanged(
    SourceBufferRange* range) {
  if (range && range == newly_created_range_) {
    newly_created_range_ = nullptr;
  }
  if (range && range == ahead_preload_range_) {
    ahead_preload_range_ = nullptr;
  }
}

void CobaltSourceBufferStream::OnAppendCompleted(const BufferQueue& buffers) {
  SourceBufferRange* const created_range =
      std::exchange(newly_created_range_, nullptr);
  appended_since_last_seek_ = true;

  const EvictionConfig cobalt_config = GetEvictionConfig();
  if (created_range && cobalt_config.reach_horizon > base::TimeDelta() &&
      range_for_next_append_ != ranges_.end() &&
      created_range == range_for_next_append_->get()) {
    DCHECK_NE(created_range, selected_range_);
    base::TimeDelta anchor = kNoTimestamp;
    if (seek_pending_ && seek_buffer_timestamp_ != kNoTimestamp) {
      anchor = seek_buffer_timestamp_;
    } else if (selected_range_) {
      if (last_media_time_ != kNoTimestamp && !last_media_time_.is_max()) {
        anchor = last_media_time_;
      }
      if (highest_output_buffer_timestamp_ != kNoTimestamp &&
          (anchor == kNoTimestamp ||
           highest_output_buffer_timestamp_ > anchor)) {
        anchor = highest_output_buffer_timestamp_;
      }
      if (anchor == kNoTimestamp) {
        anchor = selected_range_->GetStartTimestamp();
      }
      anchor = std::clamp(anchor, selected_range_->GetStartTimestamp(),
                          selected_range_->GetBufferedEndTimestamp());
    } else {
      anchor = TrackBufferEnd();
    }
    if (anchor != kNoTimestamp && !anchor.is_max()) {
      if (anchor < base::TimeDelta()) {
        anchor = base::TimeDelta();
      }
      const base::TimeDelta appended_start = created_range->GetStartTimestamp();
      if (appended_start != kNoTimestamp &&
          (!selected_range_ ||
           appended_start > selected_range_->GetBufferedEndTimestamp()) &&
          appended_start > anchor &&
          (appended_start - anchor) > cobalt_config.reach_horizon) {
        ahead_preload_range_ =
            IsWithinAheadPreloadCap(*created_range) ? created_range : nullptr;
      }
    }
  }
  if (cobalt_config.back_horizon != kNoTimestamp ||
      cobalt_config.back_budget_bytes > 0) {
    for (const auto& buffer : buffers) {
      max_appended_buffer_bytes_ =
          std::max(max_appended_buffer_bytes_, buffer->GetMemoryUsage());
    }
  }
  RecordVideoTraceCounters(last_media_time_, std::nullopt);
}

void CobaltSourceBufferStream::UpdateProactiveEvictionAllowed(
    const VideoDecoderConfig& config) {
  proactive_eviction_allowed_ = false;
  for (std::string_view param :
       base::SplitStringPiece(config.mime_type(), ";", base::TRIM_WHITESPACE,
                              base::SPLIT_WANT_NONEMPTY)) {
    if (param == kProactiveEvictionMimeParam) {
      proactive_eviction_allowed_ = true;
      return;
    }
  }
}

bool CobaltSourceBufferStream::IsRangeInList(
    const SourceBufferRange* range) const {
  for (const auto& entry : ranges_) {
    if (entry.get() == range) {
      return true;
    }
  }
  return false;
}

base::TimeDelta CobaltSourceBufferStream::TrackBufferEnd() const {
  if (track_buffer_.empty()) {
    return kNoTimestamp;
  }
  const auto& last_tb = track_buffer_.back();
  base::TimeDelta tb_end = last_tb->timestamp();
  if (last_tb->duration() != kNoTimestamp &&
      last_tb->duration() > base::TimeDelta() &&
      !last_tb->duration().is_max()) {
    tb_end += last_tb->duration();
  }
  return tb_end;
}

CobaltSourceBufferStream::EvictionConfig
CobaltSourceBufferStream::GetEvictionConfig() const {
  EvictionConfig config;
  if (!proactive_eviction_allowed_ ||
      !base::FeatureList::IsEnabled(kCobaltMseEviction)) {
    return config;
  }

  config.back_budget_bytes =
      MiBToBytesClamped(kCobaltMseEvictionBackBudgetMb.Get());
  const int back_ms = kCobaltMseEvictionBackMs.Get();
  if (back_ms >= 0) {
    config.back_horizon = base::Milliseconds(back_ms);
  }
  const int reach_ms = kCobaltMseEvictionReachMs.Get();
  if (reach_ms > 0) {
    config.reach_horizon = base::Milliseconds(reach_ms);
  }
  config.has_proactive_policy = config.back_horizon != kNoTimestamp ||
                                config.back_budget_bytes > 0 ||
                                config.reach_horizon > base::TimeDelta();
  return config;
}

base::TimeDelta CobaltSourceBufferStream::ComputeQuantizedBackHorizon(
    size_t back_budget_bytes) const {
  constexpr base::TimeDelta kMinBitrateSampleDuration = base::Seconds(2);
  constexpr base::TimeDelta kRung31s = base::Seconds(31);
  constexpr base::TimeDelta kRung21s = base::Seconds(21);
  constexpr base::TimeDelta kRung11s = base::Seconds(11);

  size_t total_bytes = 0;
  base::TimeDelta total_duration;
  for (const auto& range : ranges_) {
    const base::TimeDelta start = range->GetStartTimestamp();
    const base::TimeDelta end = range->GetBufferedEndTimestamp();
    if (start == kNoTimestamp || end == kNoTimestamp || end <= start) {
      continue;
    }
    const base::TimeDelta range_duration = end - start;
    if (range_duration.is_max()) {
      continue;
    }
    if (range_duration <= base::TimeDelta::Max() - total_duration) {
      total_duration += range_duration;
    } else {
      total_duration = base::TimeDelta::Max();
    }
    total_bytes = base::ClampAdd(total_bytes, range->GetMemoryUsage());
  }

  if (total_duration < kMinBitrateSampleDuration || total_duration.is_max()) {
    return kRung31s;
  }

  const double total_duration_s = total_duration.InSecondsF();
  const double budget_bytes = static_cast<double>(back_budget_bytes);
  const double bytes = static_cast<double>(total_bytes);
  if (bytes * kRung31s.InSecondsF() <= budget_bytes * total_duration_s) {
    return kRung31s;
  }
  if (bytes * kRung21s.InSecondsF() <= budget_bytes * total_duration_s) {
    return kRung21s;
  }
  return kRung11s;
}

CobaltSourceBufferStream::PoolMemoryStats
CobaltSourceBufferStream::GetPoolMemoryStats() const {
  if (pool_memory_stats_cb_for_testing_) {
    return pool_memory_stats_cb_for_testing_.Run();
  }
  return {MediaClient::GetMediaSourceTotalAllocatedMemory(),
          MediaClient::GetMediaSourceCurrentMemoryCapacity()};
}

size_t CobaltSourceBufferStream::ApplyPoolSlackLimit(
    size_t bytes_to_free,
    size_t new_data_size,
    size_t bytes_freed_so_far,
    std::optional<uint64_t> pool_allocated_before_reach) const {
  const PoolMemoryStats pool = GetPoolMemoryStats();
  if (pool.capacity == 0) {
    return bytes_to_free;
  }

  // Only subtract the portion of |bytes_freed_so_far| not yet reflected in
  // |pool.allocated| (handles both deferred pending_frees_ and immediate-free /
  // per-block-release allocators without double-counting).
  uint64_t still_pending_freed = 0;
  if (bytes_freed_so_far > 0) {
    const uint64_t already_dropped =
        pool_allocated_before_reach.has_value()
            ? static_cast<uint64_t>(
                  base::ClampSub(*pool_allocated_before_reach, pool.allocated))
            : 0;
    still_pending_freed = base::ClampSub(
        static_cast<uint64_t>(bytes_freed_so_far), already_dropped);
  }
  const uint64_t effective_allocated =
      base::ClampSub(pool.allocated, still_pending_freed);
  const uint64_t scaled_headroom =
      base::ClampMul(static_cast<uint64_t>(max_appended_buffer_bytes_),
                     kSlackHeadroomMaxBufferMultiplier);
  const uint64_t headroom =
      std::min<uint64_t>(scaled_headroom, pool.capacity / 8);
  const uint64_t usable_capacity = pool.capacity - headroom;
  const uint64_t needed_bytes = static_cast<uint64_t>(new_data_size);

  if (effective_allocated <= usable_capacity &&
      needed_bytes <= usable_capacity - effective_allocated) {
    return 0;
  }

  const uint64_t pool_overflow =
      effective_allocated <= usable_capacity
          ? needed_bytes - (usable_capacity - effective_allocated)
          : static_cast<uint64_t>(base::ClampAdd(
                effective_allocated - usable_capacity, needed_bytes));
  return std::min(bytes_to_free, base::saturated_cast<size_t>(pool_overflow));
}

size_t CobaltSourceBufferStream::TrimAheadRangeTail(
    RangeList::iterator itr,
    base::TimeDelta start,
    base::TimeDelta reach_cutoff,
    size_t max_trim_bytes) {
  SourceBufferRange* range = itr->get();
  DCHECK(!range->HasNextBufferPosition());

  size_t bytes_trimmed = 0;
  bool trimmed = false;
  while (range->GetMemoryUsage() > 0 && bytes_trimmed < max_trim_bytes) {
    const base::TimeDelta last_gop_start =
        range->KeyframeBeforeTimestamp(range->GetEndTimestamp());
    if (last_gop_start == kNoTimestamp || last_gop_start < reach_cutoff ||
        (start == reach_cutoff && last_gop_start == start)) {
      break;
    }
    BufferQueue deleted_buffers;
    const size_t gop_bytes = range->DeleteGOPFromBack(&deleted_buffers);
    if (gop_bytes == 0) {
      break;
    }
    bytes_trimmed += gop_bytes;
    trimmed = true;
  }
  if (trimmed && itr == range_for_next_append_) {
    range_for_next_append_ = ranges_.end();
    ResetLastAppendedState();
  }
  return bytes_trimmed;
}

size_t CobaltSourceBufferStream::EvictUnreachableRanges(
    base::TimeDelta media_time,
    base::TimeDelta reach_horizon,
    base::TimeDelta back_horizon,
    size_t max_tail_trim_bytes) {
  DCHECK(!ranges_.empty());
  DCHECK_GT(reach_horizon, base::TimeDelta());

  base::TimeDelta anchor =
      seek_pending_ && seek_buffer_timestamp_ != kNoTimestamp
          ? seek_buffer_timestamp_
          : media_time;
  if (anchor.is_max()) {
    return 0;
  }
  if (!seek_pending_ && selected_range_ &&
      anchor > selected_range_->GetBufferedEndTimestamp()) {
    anchor = selected_range_->GetBufferedEndTimestamp();
  }
  if (anchor < base::TimeDelta()) {
    anchor = base::TimeDelta();
  }

  base::TimeDelta ahead_anchor = anchor;
  const base::TimeDelta tb_end = TrackBufferEnd();
  if (tb_end != kNoTimestamp && tb_end > ahead_anchor) {
    ahead_anchor = tb_end;
  }
  const base::TimeDelta behind_keep = std::max(reach_horizon, back_horizon);
  const bool has_reach_cutoff =
      reach_horizon <= base::TimeDelta::Max() - ahead_anchor;
  const base::TimeDelta reach_cutoff =
      has_reach_cutoff ? ahead_anchor + reach_horizon : base::TimeDelta::Max();

  size_t bytes_freed = 0;
  auto itr = ranges_.begin();
  while (itr != ranges_.end()) {
    SourceBufferRange* range = itr->get();

    // Never drop or trim the active selected range.
    if (range == selected_range_) {
      ++itr;
      continue;
    }

    const base::TimeDelta start = range->GetStartTimestamp();
    const base::TimeDelta end = range->GetBufferedEndTimestamp();
    const bool too_far_ahead =
        start > ahead_anchor && (start - ahead_anchor) > reach_horizon;
    const bool too_far_behind = end < anchor && (anchor - end) > behind_keep;

    // Protect a single small newly-appended ahead-preload range (e.g. TVHTML5
    // pseudo-gapless Shorts/DIBS +100 s preload) across loop seeks and appends
    // back onto the active range, unless it falls behind playhead or outgrows
    // the safety cap.
    if (range == ahead_preload_range_) {
      if (start > ahead_anchor && IsWithinAheadPreloadCap(*range)) {
        ++itr;
        continue;
      }
      ahead_preload_range_ = nullptr;
    }

    // Protect a range actively receiving appends since the last Seek() (both
    // prebuffering before Seek() and multi-append GOPs filling a pending seek).
    if (appended_since_last_seek_ && itr == range_for_next_append_) {
      ++itr;
      continue;
    }

    if (too_far_ahead || too_far_behind) {
      bytes_freed += range->GetMemoryUsage();
      DeleteAndRemoveRange(&itr);
      continue;
    }

    // Bound the crest after a short backward jump: when an ahead-range starts
    // within |reach_horizon| (so it is kept for gap-fill continuity) but its
    // far end extends beyond |ahead_anchor + reach_horizon|, trim whole GOPs
    // starting at or beyond |reach_cutoff| from its back before the gap fill
    // allocates on top of it. Active append ranges are already skipped above.
    if (has_reach_cutoff && start > ahead_anchor && end > reach_cutoff &&
        bytes_freed < max_tail_trim_bytes) {
      bytes_freed += TrimAheadRangeTail(itr, start, reach_cutoff,
                                        max_tail_trim_bytes - bytes_freed);
      if (range->GetMemoryUsage() == 0) {
        DeleteAndRemoveRange(&itr);
        continue;
      }
    }

    ++itr;
  }

  DCHECK(IsRangeListSorted(ranges_));
  DCHECK(OnlySelectedRangeIsSeeked());
  return bytes_freed;
}

size_t CobaltSourceBufferStream::RunProactiveEviction(
    const EvictionConfig& config,
    base::TimeDelta media_time,
    size_t new_data_size,
    size_t ranges_size) {
  DCHECK(!end_of_stream_);
  DCHECK(!ranges_.empty());
  DCHECK_GT(ranges_size + new_data_size, kCobaltSmallVideoFloorBytes);

  base::TimeDelta effective_back_horizon = config.back_horizon;
  if (effective_back_horizon == kNoTimestamp && config.back_budget_bytes > 0) {
    effective_back_horizon =
        ComputeQuantizedBackHorizon(config.back_budget_bytes);
  }

  const base::TimeDelta back_horizon_for_reach =
      effective_back_horizon != kNoTimestamp ? effective_back_horizon
                                             : base::TimeDelta();

  size_t bytes_freed = 0;
  std::optional<uint64_t> pool_allocated_before_reach;

  // 1. Reachability: drop disjoint ranges the playhead cannot reach within
  //    |reach_horizon| (including stale ranges left ahead by a backward seek).
  //    Fast-path single protected ranges so steady playback does no scan.
  if (config.reach_horizon > base::TimeDelta() &&
      (ranges_.size() > 1 || (ranges_.front().get() != selected_range_ &&
                              !(appended_since_last_seek_ &&
                                range_for_next_append_ == ranges_.begin())))) {
    if (effective_back_horizon != kNoTimestamp) {
      pool_allocated_before_reach = GetPoolMemoryStats().allocated;
    }
    const size_t max_tail_trim_bytes =
        ranges_size + new_data_size - kCobaltSmallVideoFloorBytes;
    bytes_freed +=
        EvictUnreachableRanges(media_time, config.reach_horizon,
                               back_horizon_for_reach, max_tail_trim_bytes);
    DCHECK_LE(bytes_freed, ranges_size);
    ranges_size -= bytes_freed;
  }

  // 2. Back horizon: evict whole GOPs ending before |playhead - back_horizon|,
  //    respecting the 12 MiB small-video retention floor and pool-slack gating.
  if (effective_back_horizon == kNoTimestamp || ranges_.empty() ||
      ranges_size + new_data_size <= kCobaltSmallVideoFloorBytes) {
    return bytes_freed;
  }

  base::TimeDelta back_evict_time =
      seek_pending_ && seek_buffer_timestamp_ != kNoTimestamp
          ? seek_buffer_timestamp_
          : media_time;
  if (!seek_pending_ && selected_range_ &&
      back_evict_time > selected_range_->GetBufferedEndTimestamp()) {
    back_evict_time = selected_range_->GetBufferedEndTimestamp();
  }
  if (!track_buffer_.empty() &&
      back_evict_time > track_buffer_.front()->timestamp()) {
    back_evict_time = track_buffer_.front()->timestamp();
  }
  if (appended_since_last_seek_ && range_for_next_append_ != ranges_.end() &&
      highest_buffered_end_time_in_append_sequence_ != kNoTimestamp &&
      highest_buffered_end_time_in_append_sequence_ ==
          (*range_for_next_append_)->GetBufferedEndTimestamp() &&
      back_evict_time > highest_buffered_end_time_in_append_sequence_ &&
      (*range_for_next_append_)->GetStartTimestamp() < back_evict_time) {
    back_evict_time = (*range_for_next_append_)->GetStartTimestamp();
  }

  // Fast-path: check whether the front range has an evictable GOP before
  // querying pool stats (two allocator mutex locks) or entering FreeBuffers.
  if (back_evict_time.is_max() || back_evict_time <= effective_back_horizon) {
    return bytes_freed;
  }
  const base::TimeDelta horizon_cutoff =
      back_evict_time - effective_back_horizon;
  SourceBufferRange* front_range = ranges_.front().get();
  if (!front_range->FirstGOPEarlierThanMediaTime(horizon_cutoff) ||
      front_range->FirstGOPContainsNextBufferPosition()) {
    return bytes_freed;
  }

  const size_t floor_limited_bytes =
      ranges_size + new_data_size - kCobaltSmallVideoFloorBytes;
  const size_t bytes_to_free =
      ApplyPoolSlackLimit(floor_limited_bytes, new_data_size, bytes_freed,
                          pool_allocated_before_reach);
  if (bytes_to_free > 0) {
    bytes_freed += FreeBuffers(bytes_to_free, horizon_cutoff,
                               /*reverse_direction=*/false);
  }
  return bytes_freed;
}

void CobaltSourceBufferStream::RecordVideoTraceCounters(
    [[maybe_unused]] base::TimeDelta media_time,
    [[maybe_unused]] std::optional<size_t> bytes_evicted) const {
#if BUILDFLAG(ENABLE_BASE_TRACING)
  bool trace_events_enabled = false;
  TRACE_EVENT_CATEGORY_GROUP_ENABLED("media", &trace_events_enabled);
  if (!trace_events_enabled) {
    return;
  }

  const int64_t buffered_bytes =
      base::saturated_cast<int64_t>(GetMemoryUsage());
  const int64_t range_count = base::saturated_cast<int64_t>(ranges_.size());

  TRACE_COUNTER(
      "media",
      perfetto::CounterTrack(kVideoBufferedBytesTrack, trace_stream_id_),
      buffered_bytes);
  TRACE_COUNTER("media",
                perfetto::CounterTrack(kVideoRangeCountTrack, trace_stream_id_),
                range_count);

  if (media_time != kNoTimestamp) {
    base::TimeDelta effective_media_time = media_time;
    if (selected_range_ && !seek_pending_ &&
        effective_media_time > selected_range_->GetBufferedEndTimestamp()) {
      effective_media_time = selected_range_->GetBufferedEndTimestamp();
    }
    int64_t back_ms = 0;
    int64_t forward_ms = 0;
    for (const auto& range : ranges_) {
      const base::TimeDelta start = range->GetStartTimestamp();
      const base::TimeDelta end = range->GetBufferedEndTimestamp();
      if (start <= effective_media_time && effective_media_time <= end) {
        back_ms = (effective_media_time - start).InMilliseconds();
        forward_ms = (end - effective_media_time).InMilliseconds();
        break;
      }
      if (range.get() == selected_range_ && effective_media_time < start &&
          start - effective_media_time <= kSeekToStartFudgeRoom) {
        back_ms = 0;
        forward_ms =
            std::max<int64_t>(0, (end - effective_media_time).InMilliseconds());
        break;
      }
    }
    TRACE_COUNTER(
        "media",
        perfetto::CounterTrack(kVideoBackBufferMsTrack, trace_stream_id_),
        back_ms);
    TRACE_COUNTER(
        "media",
        perfetto::CounterTrack(kVideoForwardBufferMsTrack, trace_stream_id_),
        forward_ms);
  }

  if (bytes_evicted.has_value()) {
    TRACE_COUNTER(
        "media",
        perfetto::CounterTrack(kVideoEvictedBytesTrack, trace_stream_id_),
        base::saturated_cast<int64_t>(*bytes_evicted));
  }

  TRACE_COUNTER("media", "CobaltMse.PoolAllocatedBytes",
                base::saturated_cast<int64_t>(
                    MediaClient::GetMediaSourceTotalAllocatedMemory()));
  TRACE_COUNTER("media", "CobaltMse.PoolCapacityBytes",
                base::saturated_cast<int64_t>(
                    MediaClient::GetMediaSourceCurrentMemoryCapacity()));
#endif  // BUILDFLAG(ENABLE_BASE_TRACING)
}

}  // namespace media
