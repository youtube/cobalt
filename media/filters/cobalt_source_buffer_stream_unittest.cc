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

#include <stddef.h>
#include <stdint.h>

#include <array>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include "base/containers/span.h"
#include "base/functional/bind.h"
#include "base/memory/raw_ptr.h"
#include "base/numerics/safe_conversions.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_split.h"
#include "base/strings/string_util.h"
#include "base/test/scoped_feature_list.h"
#include "base/time/time.h"
#include "media/base/audio_decoder_config.h"
#include "media/base/decoder_buffer.h"
#include "media/base/media_switches.h"
#include "media/base/media_track.h"
#include "media/base/media_util.h"
#include "media/base/mock_media_log.h"
#include "media/base/stream_parser_buffer.h"
#include "media/base/test_helpers.h"
#include "media/base/timestamp_constants.h"
#include "media/base/video_decoder_config.h"
#include "media/filters/chunk_demuxer.h"
#include "media/filters/source_buffer_stream.h"
#include "testing/gmock/include/gmock/gmock.h"
#include "testing/gtest/include/gtest/gtest.h"

using ::testing::StrictMock;

namespace media {

namespace {

using BufferQueue = StreamParser::BufferQueue;

constexpr int kDefaultFramesPerSecond = 30;
constexpr int kDefaultKeyframesPerSecond = 6;
constexpr int kSampleRate = 3000;
constexpr std::array<const uint8_t, 1> kDataA = {0x11};

std::string RangesToTimestampString(const Ranges<base::TimeDelta>& r) {
  std::stringstream ss;
  ss << "{ ";
  for (size_t i = 0; i < r.size(); ++i) {
    ss << "[" << r.start(i).InMilliseconds() << "," << r.end(i).InMilliseconds()
       << ") ";
  }
  ss << "}";
  return ss.str();
}

}  // namespace

// Runs on a video CobaltSourceBufferStream whose MIME type allows
// CobaltMseEviction's proactive policies.
class CobaltMseEvictionTest : public testing::Test {
 public:
  CobaltMseEvictionTest(const CobaltMseEvictionTest&) = delete;
  CobaltMseEvictionTest& operator=(const CobaltMseEvictionTest&) = delete;

 protected:
  CobaltMseEvictionTest() {
    video_config_ = TestVideoConfig::Normal();
    video_config_.set_mime_type(
        "video/webm; codecs=\"vp8\"; enableproactiveeviction=true");
    SetStreamInfo(kDefaultFramesPerSecond, kDefaultKeyframesPerSecond);
    ResetStream(video_config_);
  }

  void ResetStream(const VideoDecoderConfig& config) {
    cobalt_stream_ = nullptr;
    auto cobalt_stream =
        std::make_unique<CobaltSourceBufferStream>(config, &media_log_);
    cobalt_stream_ = cobalt_stream.get();
    // Default to {0, 0} pool stats so tests never depend on global MediaClient.
    cobalt_stream_->SetPoolMemoryStatsCallbackForTesting(base::BindRepeating(
        []() { return CobaltSourceBufferStream::PoolMemoryStats{0, 0}; }));
    stream_ = std::move(cobalt_stream);
    stream_type_ = DemuxerStream::VIDEO;
  }

  void ResetStream(const AudioDecoderConfig& config) {
    cobalt_stream_ = nullptr;
    stream_ = std::make_unique<SourceBufferStream>(config, &media_log_);
    stream_type_ = DemuxerStream::AUDIO;
  }

  void SetStreamInfo(int frames_per_second, int keyframes_per_second) {
    frames_per_second_ = frames_per_second;
    keyframes_per_second_ = keyframes_per_second;
    frame_duration_ = base::Seconds(1) / frames_per_second;
  }

  void SetAudioStream() {
    video_config_ = TestVideoConfig::Invalid();
    audio_config_.Initialize(AudioCodec::kVorbis, kSampleFormatPlanarF32,
                             CHANNEL_LAYOUT_STEREO, kSampleRate,
                             EmptyExtraData(), EncryptionScheme::kUnencrypted,
                             base::TimeDelta(), 0);
    ResetStream(audio_config_);
    SetStreamInfo(500, 500);
  }

  BufferQueue CreateBuffers(int starting_position,
                            int number_of_buffers,
                            base::span<const uint8_t> data,
                            DemuxerStream::Type stream_type) const {
    const int keyframe_interval = frames_per_second_ / keyframes_per_second_;
    BufferQueue queue;
    for (int i = 0; i < number_of_buffers; ++i) {
      const int position = starting_position + i;
      const bool is_keyframe = position % keyframe_interval == 0;
      scoped_refptr<StreamParserBuffer> buffer =
          StreamParserBuffer::CopyFrom(data, is_keyframe, stream_type, 0);
      const base::TimeDelta timestamp = frame_duration_ * position;
      buffer->SetDecodeTimestamp(
          DecodeTimestamp::FromPresentationTime(timestamp));

      base::TimeDelta presentation_timestamp;
      if (is_keyframe) {
        presentation_timestamp = timestamp;
      } else if ((position - 1) % keyframe_interval == 0) {
        presentation_timestamp =
            timestamp + frame_duration_ * (keyframe_interval - 2);
      } else {
        presentation_timestamp = timestamp - frame_duration_;
      }
      buffer->set_timestamp(presentation_timestamp);
      buffer->set_duration(frame_duration_);
      queue.push_back(buffer);
    }
    return queue;
  }

  void NewCodedFrameGroupAppend(int starting_position,
                                int number_of_buffers,
                                base::span<const uint8_t> data) {
    AppendBuffers(starting_position, number_of_buffers, true, data);
  }

  void AppendBuffers(int starting_position,
                     int number_of_buffers,
                     base::span<const uint8_t> data) {
    AppendBuffers(starting_position, number_of_buffers, false, data);
  }

  void NewCodedFrameGroupAppend(const std::string& buffers_to_append) {
    AppendBuffers(buffers_to_append, true);
  }

  void AppendBuffers(const std::string& buffers_to_append) {
    AppendBuffers(buffers_to_append, false);
  }

  void Seek(int position) { stream_->Seek(position * frame_duration_); }

  void SeekToTimestampMs(int64_t timestamp_ms) {
    stream_->Seek(base::Milliseconds(timestamp_ms));
  }

  bool GarbageCollect(base::TimeDelta media_time, int new_data_size) {
    return stream_->GarbageCollectIfNeeded(media_time, new_data_size);
  }

  void Remove(base::TimeDelta start,
              base::TimeDelta end,
              base::TimeDelta duration) {
    stream_->Remove(start, end, duration);
  }

  void CheckExpectedRangesByTimestamp(const std::string& expected) {
    EXPECT_EQ(expected, RangesToTimestampString(stream_->GetBufferedTime()));
  }

  void CheckExpectedBuffers(int starting_position,
                            int ending_position,
                            base::span<const uint8_t> expected_data) {
    int current_position = starting_position;
    for (; current_position <= ending_position; ++current_position) {
      scoped_refptr<StreamParserBuffer> buffer;
      const SourceBufferStreamStatus status = stream_->GetNextBuffer(&buffer);
      EXPECT_NE(status, SourceBufferStreamStatus::kConfigChange);
      if (status != SourceBufferStreamStatus::kSuccess) {
        break;
      }
      EXPECT_EQ(expected_data, base::span(*buffer));
      EXPECT_EQ(
          base::ClampFloor(buffer->GetDecodeTimestamp() / frame_duration_),
          current_position);
    }
    EXPECT_EQ(ending_position + 1, current_position);
  }

  void CheckExpectedBuffers(const std::string& expected) {
    std::vector<std::string> tokens = base::SplitString(
        expected, " ", base::TRIM_WHITESPACE, base::SPLIT_WANT_ALL);
    std::stringstream ss;
    for (size_t i = 0; i < tokens.size(); ++i) {
      scoped_refptr<StreamParserBuffer> buffer;
      const SourceBufferStreamStatus status = stream_->GetNextBuffer(&buffer);
      if (i > 0) {
        ss << " ";
      }
      EXPECT_EQ(SourceBufferStreamStatus::kSuccess, status);
      if (status != SourceBufferStreamStatus::kSuccess) {
        break;
      }
      ss << buffer->timestamp().InMilliseconds();
      if (tokens[i].find('D') != std::string::npos) {
        ss << "D" << buffer->duration().InMilliseconds();
      }
      if (buffer->is_key_frame()) {
        ss << "K";
      }
    }
    EXPECT_EQ(expected, ss.str());
  }

  void SetPoolMemoryStatsForTesting(uint64_t allocated, uint64_t capacity) {
    ASSERT_NE(cobalt_stream_, nullptr);
    pool_memory_stats_query_count_ = 0;
    cobalt_stream_->SetPoolMemoryStatsCallbackForTesting(base::BindRepeating(
        [](int* count, uint64_t alloc, uint64_t cap) {
          ++(*count);
          return CobaltSourceBufferStream::PoolMemoryStats{alloc, cap};
        },
        base::Unretained(&pool_memory_stats_query_count_), allocated,
        capacity));
  }

  void SetImmediateFreePoolMemoryStatsForTesting(uint64_t capacity) {
    ASSERT_NE(cobalt_stream_, nullptr);
    pool_memory_stats_query_count_ = 0;
    cobalt_stream_->SetPoolMemoryStatsCallbackForTesting(base::BindRepeating(
        [](int* count, SourceBufferStream* stream, uint64_t cap) {
          ++(*count);
          return CobaltSourceBufferStream::PoolMemoryStats{
              static_cast<uint64_t>(stream->GetMemoryUsage()), cap};
        },
        base::Unretained(&pool_memory_stats_query_count_),
        base::Unretained(stream_.get()), capacity));
  }

  int pool_memory_stats_query_count_ = 0;

  StrictMock<MockMediaLog> media_log_;
  std::unique_ptr<SourceBufferStream> stream_;
  raw_ptr<CobaltSourceBufferStream> cobalt_stream_ = nullptr;
  DemuxerStream::Type stream_type_ = DemuxerStream::VIDEO;

  VideoDecoderConfig video_config_;
  AudioDecoderConfig audio_config_;

 private:
  void AppendBuffers(int starting_position,
                     int number_of_buffers,
                     bool begin_coded_frame_group,
                     base::span<const uint8_t> data) {
    if (begin_coded_frame_group) {
      stream_->OnStartOfCodedFrameGroup(starting_position * frame_duration_);
    }
    BufferQueue queue =
        CreateBuffers(starting_position, number_of_buffers, data, stream_type_);
    if (!queue.empty()) {
      stream_->Append(queue);
    }
  }

  BufferQueue StringToBufferQueue(const std::string& buffers_to_append) const {
    std::vector<std::string> tokens = base::SplitString(
        buffers_to_append, " ", base::TRIM_WHITESPACE, base::SPLIT_WANT_ALL);
    CHECK_GT(tokens.size(), 0u);

    BufferQueue buffers;
    for (std::string token : tokens) {
      bool is_keyframe = false;
      if (base::EndsWith(token, "K", base::CompareCase::SENSITIVE)) {
        is_keyframe = true;
        token.pop_back();
      }
      int duration_ms = -1;
      const size_t duration_pos = token.find('D');
      if (duration_pos != std::string::npos) {
        CHECK(base::StringToInt(token.substr(duration_pos + 1), &duration_ms));
        token = token.substr(0, duration_pos);
      }
      int pts_ms = 0;
      CHECK(base::StringToInt(token, &pts_ms));

      scoped_refptr<StreamParserBuffer> buffer =
          StreamParserBuffer::CopyFrom(kDataA, is_keyframe, stream_type_, 0);
      buffer->set_timestamp(base::Milliseconds(pts_ms));
      if (duration_ms >= 0) {
        buffer->set_duration(base::Milliseconds(duration_ms));
      }
      buffers.push_back(buffer);
    }
    return buffers;
  }

  void AppendBuffers(const std::string& buffers_to_append,
                     bool begin_coded_frame_group) {
    BufferQueue buffers = StringToBufferQueue(buffers_to_append);
    if (begin_coded_frame_group) {
      stream_->OnStartOfCodedFrameGroup(buffers.front()->timestamp());
    }
    stream_->Append(buffers);
  }

  int frames_per_second_ = kDefaultFramesPerSecond;
  int keyframes_per_second_ = kDefaultKeyframesPerSecond;
  base::TimeDelta frame_duration_;
};

TEST_F(CobaltMseEvictionTest, CobaltMseEvictionDefaultOffAndParamKeys) {
  EXPECT_FALSE(base::FeatureList::IsEnabled(kCobaltMseEviction));
  EXPECT_FALSE(base::FeatureList::IsEnabled(kCobaltMediaPoolBlockRelease));
  EXPECT_EQ(20, kCobaltMseEvictionBackBudgetMb.Get());
  EXPECT_EQ(-1, kCobaltMseEvictionBackMs.Get());
  EXPECT_EQ(30000, kCobaltMseEvictionReachMs.Get());

  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitWithFeaturesAndParameters(
      {{kCobaltMseEviction,
        {{"CobaltMseEviction_back_budget_mb", "15"},
         {"CobaltMseEviction_back_ms", "1000"},
         {"CobaltMseEviction_reach_ms", "20000"}}},
       {kCobaltMediaPoolBlockRelease, {}}},
      {});

  EXPECT_TRUE(base::FeatureList::IsEnabled(kCobaltMseEviction));
  EXPECT_TRUE(base::FeatureList::IsEnabled(kCobaltMediaPoolBlockRelease));
  EXPECT_EQ(15, kCobaltMseEvictionBackBudgetMb.Get());
  EXPECT_EQ(1000, kCobaltMseEvictionBackMs.Get());
  EXPECT_EQ(20000, kCobaltMseEvictionReachMs.Get());
}

// Local testing overrides the params through --enable-features, which splits
// each entry at its only ':'.
TEST_F(CobaltMseEvictionTest, CobaltMseEvictionParamsParseFromCommandLine) {
  base::test::ScopedFeatureList scoped_feature_list;
  // FeatureParamWithCache is disabled so that Get() does not return a value
  // cached by an earlier test in this process.
  scoped_feature_list.InitFromCommandLine(
      "CobaltMseEviction:CobaltMseEviction_back_budget_mb/12/"
      "CobaltMseEviction_back_ms/15000/"
      "CobaltMseEviction_reach_ms/45000",
      "FeatureParamWithCache");

  EXPECT_TRUE(base::FeatureList::IsEnabled(kCobaltMseEviction));
  EXPECT_EQ(12, kCobaltMseEvictionBackBudgetMb.Get());
  EXPECT_EQ(15000, kCobaltMseEvictionBackMs.Get());
  EXPECT_EQ(45000, kCobaltMseEvictionReachMs.Get());
}

TEST_F(CobaltMseEvictionTest, CobaltMseEvictionOffMatchesStock) {
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndDisableFeature(kCobaltMseEviction);

  SetStreamInfo(10, 1);  // 100ms frames, 1s GOPs.
  const std::vector<uint8_t> payload(256 * 1024, 0x11);
  // 80 buffers = 8s [0, 8000ms), ~20 MiB (> 12 MiB floor).
  stream_->set_memory_limit(200 * 1024 * 1024);
  NewCodedFrameGroupAppend(0, 80, payload);
  Seek(0);
  CheckExpectedBuffers(0, 60, payload);

  // Under limit: stock does not evict.
  EXPECT_TRUE(GarbageCollect(base::Seconds(6), 0));
  CheckExpectedRangesByTimestamp("{ [0,8000) }");

  // Over limit: stock evicts from front up to media_time to make room.
  const size_t total_bytes = stream_->GetMemoryUsage();
  const size_t gop_bytes = total_bytes / 8;
  stream_->set_memory_limit(total_bytes);
  EXPECT_TRUE(
      GarbageCollect(base::Seconds(6), static_cast<int>(gop_bytes * 2)));
  CheckExpectedRangesByTimestamp("{ [2000,8000) }");
}

TEST_F(CobaltMseEvictionTest, CobaltMseEvictionRequiresMimeTypeParam) {
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndEnableFeatureWithParameters(
      kCobaltMseEviction, {{"CobaltMseEviction_back_ms", "11000"},
                           {"CobaltMseEviction_reach_ms", "0"}});

  SetStreamInfo(10, 1);  // 100ms frames, 1s GOPs.
  const std::vector<uint8_t> payload(128 * 1024, 0x21);
  const auto play_to_15s = [&](std::string_view mime_type) {
    video_config_.set_mime_type(mime_type);
    ResetStream(video_config_);
    stream_->set_memory_limit(200 * 1024 * 1024);
    // 250 buffers = 25s [0, 25000ms), ~31.25 MiB (> 12 MiB floor).
    NewCodedFrameGroupAppend(0, 250, payload);
    Seek(0);
    CheckExpectedBuffers(0, 190, payload);
    EXPECT_TRUE(GarbageCollect(base::Seconds(15), 0));
  };

  // Without the parameter stock eviction applies: nothing is evicted under the
  // memory limit.
  play_to_15s("video/webm; codecs=\"vp8\"");
  CheckExpectedRangesByTimestamp("{ [0,25000) }");
  play_to_15s("video/webm; codecs=\"vp8\"; enableproactiveeviction=false");
  CheckExpectedRangesByTimestamp("{ [0,25000) }");
  play_to_15s("video/webm; codecs=\"vp8, enableproactiveeviction=true\"");
  CheckExpectedRangesByTimestamp("{ [0,25000) }");

  // With it, GOPs ending before the 11s back horizon are evicted.
  play_to_15s("video/webm; codecs=\"vp8\"; enableproactiveeviction=true");
  CheckExpectedRangesByTimestamp("{ [4000,25000) }");
  play_to_15s("video/webm; codecs=\"vp8\";enableproactiveeviction=true; a=b");
  CheckExpectedRangesByTimestamp("{ [4000,25000) }");
}

TEST_F(CobaltMseEvictionTest, CobaltMseEvictionFollowsLatestMimeType) {
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndEnableFeatureWithParameters(
      kCobaltMseEviction, {{"CobaltMseEviction_back_ms", "11000"},
                           {"CobaltMseEviction_reach_ms", "0"}});

  SetStreamInfo(10, 1);  // 100ms frames, 1s GOPs.
  stream_->set_memory_limit(200 * 1024 * 1024);
  const std::vector<uint8_t> payload(128 * 1024, 0x21);
  // 250 buffers = 25s [0, 25000ms), ~31.25 MiB (> 12 MiB floor).
  NewCodedFrameGroupAppend(0, 250, payload);
  Seek(0);
  CheckExpectedBuffers(0, 190, payload);

  // An init segment that follows changeType() to a MIME type without the
  // parameter stops proactive eviction.
  VideoDecoderConfig config = video_config_;
  config.set_mime_type("video/webm; codecs=\"vp8\"");
  EXPECT_TRUE(stream_->UpdateVideoConfig(config, false));
  EXPECT_TRUE(GarbageCollect(base::Seconds(15), 0));
  CheckExpectedRangesByTimestamp("{ [0,25000) }");

  // One that follows changeType() back resumes it.
  EXPECT_TRUE(stream_->UpdateVideoConfig(video_config_, false));
  EXPECT_TRUE(GarbageCollect(base::Seconds(15), 0));
  CheckExpectedRangesByTimestamp("{ [4000,25000) }");
}

TEST_F(CobaltMseEvictionTest,
       CobaltMseEvictionAllLeversExplicitlyDisabledMatchesStock) {
  // Mirrors player-only arms: CobaltMseEviction enabled with fwd_ms while
  // every Cobalt eviction lever is explicitly disabled must match stock.
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndEnableFeatureWithParameters(
      kCobaltMseEviction, {{"CobaltMseEviction_fwd_ms", "25000"},
                           {"CobaltMseEviction_back_ms", "-1"},
                           {"CobaltMseEviction_back_budget_mb", "0"},
                           {"CobaltMseEviction_reach_ms", "0"}});

  SetStreamInfo(10, 1);  // 100ms frames, 1s GOPs.
  const std::vector<uint8_t> payload(256 * 1024, 0x12);
  stream_->set_memory_limit(200 * 1024 * 1024);
  NewCodedFrameGroupAppend(0, 80, payload);  // ~20 MiB (> 12 MiB floor).
  Seek(0);
  CheckExpectedBuffers(0, 60, payload);

  // Under limit: no proactive eviction.
  EXPECT_TRUE(GarbageCollect(base::Seconds(6), 0));
  CheckExpectedRangesByTimestamp("{ [0,8000) }");

  // Over limit: exact stock cap-driven eviction.
  const size_t total_bytes = stream_->GetMemoryUsage();
  const size_t gop_bytes = total_bytes / 8;
  stream_->set_memory_limit(total_bytes);
  EXPECT_TRUE(
      GarbageCollect(base::Seconds(6), static_cast<int>(gop_bytes * 2)));
  CheckExpectedRangesByTimestamp("{ [2000,8000) }");
}

TEST_F(CobaltMseEvictionTest,
       CobaltMseEvictionBareEnableActivatesRecommendedDefaults) {
  // Enabling CobaltMseEviction with zero param overrides activates:
  // back_budget_mb=20 ({31s,21s,11s}), reach_ms=30000, hardcoded 12 MiB
  // small-video floor, and hardcoded pool-slack gating.
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitWithFeatures({kCobaltMseEviction},
                                       {kMemoryPressureBasedSourceBufferGC});

  SetStreamInfo(10, 1);  // 100ms frames, 1s GOPs.
  stream_->set_memory_limit(200 * 1024 * 1024);

  // 1. Small-video floor (12 MiB) protects ~6 MiB clip.
  const std::vector<uint8_t> small_payload(25 * 1024, 0x13);  // ~250 KiB/s
  NewCodedFrameGroupAppend(0, 250, small_payload);            // 25s, ~6.25 MiB
  Seek(0);
  CheckExpectedBuffers(0, 200, small_payload);
  SetPoolMemoryStatsForTesting(stream_->GetMemoryUsage(),
                               stream_->GetMemoryUsage());
  EXPECT_TRUE(GarbageCollect(base::Seconds(20), 1024 * 1024));
  CheckExpectedRangesByTimestamp("{ [0,25000) }");

  // 2. High-bitrate 4K-like stream (~2.5 MiB/s -> 11s rung under 20 MiB
  // budget): pool-slack gating suppresses eviction when the pool has ample
  // committed headroom, evicts to 11s back horizon when pool overflows, and
  // reach_ms=30000 drops distant ranges.
  ResetStream(video_config_);
  SetStreamInfo(10, 1);  // 100ms frames, 1s GOPs.
  stream_->set_memory_limit(200 * 1024 * 1024);
  const std::vector<uint8_t> payload_4k(256 * 1024, 0x14);  // ~2.5 MiB/s
  NewCodedFrameGroupAppend(0, 250, payload_4k);             // [0, 25s), ~62.5M
  NewCodedFrameGroupAppend(800, 30, payload_4k);            // [80s, 83s)
  Seek(0);
  CheckExpectedBuffers(0, 180, payload_4k);

  const size_t full_bytes = stream_->GetMemoryUsage();
  // Ample committed pool slack: reach_ms=30000 drops [80s, 83s), while
  // pool-slack gating suppresses back-horizon eviction on [0, 25s).
  SetPoolMemoryStatsForTesting(full_bytes, full_bytes * 2);
  EXPECT_TRUE(GarbageCollect(base::Seconds(18), 256 * 1024));
  CheckExpectedRangesByTimestamp("{ [0,25000) }");

  // Pool at capacity: slack overflows and 11s rung evicts [0, 7s) at t=18s.
  const size_t live_bytes = stream_->GetMemoryUsage();
  const size_t gop_bytes = live_bytes / 25;
  SetPoolMemoryStatsForTesting(live_bytes, live_bytes);
  EXPECT_TRUE(
      GarbageCollect(base::Seconds(18), static_cast<int>(gop_bytes * 7)));
  CheckExpectedRangesByTimestamp("{ [7000,25000) }");
}

TEST_F(CobaltMseEvictionTest,
       CobaltMseEvictionBackHorizonLinearPlaybackAndReadAheadAnchor) {
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndEnableFeatureWithParameters(
      kCobaltMseEviction, {{"CobaltMseEviction_back_ms", "11000"},
                           {"CobaltMseEviction_reach_ms", "0"}});

  SetStreamInfo(10, 1);  // 100ms frames, 1s GOPs.
  stream_->set_memory_limit(200 * 1024 * 1024);
  const std::vector<uint8_t> payload(128 * 1024, 0x21);
  // 250 buffers = 25s [0, 25000ms), ~31.25 MiB (10s remaining = ~12.5 MiB >
  // 12 MiB floor).
  NewCodedFrameGroupAppend(0, 250, payload);
  Seek(0);
  // Decoder reads 4s ahead of rendered playhead (up to 19s while playhead=15s).
  CheckExpectedBuffers(0, 190, payload);

  // At media_time = 10s (<= 11s horizon): nothing evicted.
  EXPECT_TRUE(GarbageCollect(base::Seconds(10), 0));
  CheckExpectedRangesByTimestamp("{ [0,25000) }");

  // At media_time = 15s (cutoff = 4s): GOPs ending <= 4s evict even though
  // decoder already read to 19s; [4s, 19s) is anchored to rendered media_time
  // and must stay untouched.
  EXPECT_TRUE(GarbageCollect(base::Seconds(15), 0));
  CheckExpectedRangesByTimestamp("{ [4000,25000) }");

  // Mid-GOP cutoff (media_time = 15.5s -> cutoff = 4.5s): whole GOP [4s, 5s)
  // straddles 4.5s and must remain intact.
  EXPECT_TRUE(GarbageCollect(base::Milliseconds(15500), 0));
  CheckExpectedRangesByTimestamp("{ [4000,25000) }");

  // Verify back_ms = 0 evicts everything strictly ending <= media_time.
  scoped_feature_list.Reset();
  scoped_feature_list.InitAndEnableFeatureWithParameters(
      kCobaltMseEviction, {{"CobaltMseEviction_back_ms", "0"},
                           {"CobaltMseEviction_reach_ms", "0"}});
  EXPECT_TRUE(GarbageCollect(base::Seconds(15), 0));
  CheckExpectedRangesByTimestamp("{ [15000,25000) }");
}

TEST_F(CobaltMseEvictionTest, CobaltMseEvictionBackHorizonSmallVideoFloor) {
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndEnableFeatureWithParameters(
      kCobaltMseEviction, {{"CobaltMseEviction_back_ms", "1000"},
                           {"CobaltMseEviction_reach_ms", "0"}});

  SetStreamInfo(10, 1);  // 100ms frames, 1s GOPs.
  stream_->set_memory_limit(200 * 1024 * 1024);

  // Small clip (~5 MiB < 12 MiB floor): nothing evicted behind playhead.
  const std::vector<uint8_t> small_payload(25 * 1024, 0x22);
  NewCodedFrameGroupAppend(0, 200, small_payload);
  Seek(0);
  CheckExpectedBuffers(0, 180, small_payload);
  EXPECT_TRUE(GarbageCollect(base::Seconds(18), 0));
  CheckExpectedRangesByTimestamp("{ [0,20000) }");

  // Larger clip (~20 MiB > 12 MiB floor, 10 GOPs of ~2 MiB each): evicts behind
  // 1s horizon only until remaining usage drops to the 12 MiB floor (~6 GOPs).
  ResetStream(video_config_);
  stream_->set_memory_limit(200 * 1024 * 1024);
  const std::vector<uint8_t> large_payload(200 * 1024, 0x23);
  NewCodedFrameGroupAppend(0, 100, large_payload);  // 10s [0, 10000ms), ~20 MiB
  Seek(0);
  CheckExpectedBuffers(0, 90, large_payload);

  EXPECT_TRUE(GarbageCollect(base::Seconds(9), 0));
  // With 1s horizon cutoff=8s, without floor [0, 8000) would evict leaving 2s
  // (~4 MiB). With 12 MiB floor, eviction stops once ~8 MiB (~4 GOPs) is freed,
  // preserving ~12 MiB.
  EXPECT_GT(stream_->GetMemoryUsage(), 8u * 1024 * 1024);
  EXPECT_LE(stream_->GetMemoryUsage(), 12u * 1024 * 1024);
}

TEST_F(CobaltMseEvictionTest, CobaltMseEvictionBackHorizonForwardSeek) {
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndEnableFeatureWithParameters(
      kCobaltMseEviction, {{"CobaltMseEviction_back_ms", "11000"},
                           {"CobaltMseEviction_reach_ms", "0"}});

  SetStreamInfo(10, 1);  // 100ms frames, 1s GOPs.
  stream_->set_memory_limit(200 * 1024 * 1024);
  const std::vector<uint8_t> payload(128 * 1024, 0x31);

  // Buffer and play [0s, 20s), then forward-seek to disjoint [25s, 30s).
  // Remaining 10s = ~12.5 MiB > 12 MiB floor.
  NewCodedFrameGroupAppend(0, 200, payload);
  Seek(0);
  CheckExpectedBuffers(0, 199, payload);
  NewCodedFrameGroupAppend(250, 50, payload);
  Seek(250);
  CheckExpectedBuffers(250, 260, payload);

  // At media_time = 26s, cutoff = 15s: [0s, 15s) evicts, [15s, 20s) stays.
  EXPECT_TRUE(GarbageCollect(base::Seconds(26), 0));
  CheckExpectedRangesByTimestamp("{ [15000,20000) [25000,30000) }");

  // Forward-seek into an already-buffered range [50s, 70s) after appending at
  // an earlier range [15s, 20s): stale range_for_next_append_ must not block
  // back-horizon eviction.
  NewCodedFrameGroupAppend(500, 200, payload);
  NewCodedFrameGroupAppend(150, 20, payload);  // moves range_for_next_append_
  Seek(650);
  CheckExpectedBuffers(650, 660, payload);
  EXPECT_TRUE(GarbageCollect(base::Seconds(66), 0));
  // Cutoff = 55s: earlier ranges [15s, 20s) (except last appended GOP if saved)
  // and [25s, 30s) and [50s, 55s) are evicted.
  auto buffered = stream_->GetBufferedTime();
  EXPECT_EQ(base::Seconds(55), buffered.start(buffered.size() - 1));
  EXPECT_EQ(base::Seconds(70), buffered.end(buffered.size() - 1));
}

TEST_F(CobaltMseEvictionTest,
       CobaltMseEvictionRewind10sWith1sHorizonKeepsForwardBuffer) {
  for (const char* reach_ms : {"0", "30000"}) {
    SCOPED_TRACE(std::string("reach_ms=") + reach_ms);
    base::test::ScopedFeatureList scoped_feature_list;
    scoped_feature_list.InitAndEnableFeatureWithParameters(
        kCobaltMseEviction, {{"CobaltMseEviction_back_ms", "1000"},
                             {"CobaltMseEviction_reach_ms", reach_ms}});

    ResetStream(video_config_);
    SetStreamInfo(10, 1);  // 100ms frames, 1s GOPs.
    stream_->set_memory_limit(200 * 1024 * 1024);
    // 160 remaining frames = ~12.5 MiB > 12 MiB floor.
    const std::vector<uint8_t> payload(80 * 1024, 0x41);

    // Play [30s, 60s) to 45s; 1s back horizon trims [30s, 44s).
    NewCodedFrameGroupAppend(300, 300, payload);
    Seek(300);
    CheckExpectedBuffers(300, 450, payload);
    EXPECT_TRUE(GarbageCollect(base::Seconds(45), 0));
    CheckExpectedRangesByTimestamp("{ [44000,60000) }");

    // 10s rewind to 35s (not buffered): first GC runs while seek is pending,
    // then player appends [35s, 40s) and resumes playback at 36s.
    Seek(350);
    EXPECT_TRUE(stream_->IsSeekPending());
    EXPECT_TRUE(GarbageCollect(base::Seconds(35), 80 * 1024));
    // Old forward buffer [44s, 60s) sits only 9s ahead and must survive!
    CheckExpectedRangesByTimestamp("{ [44000,60000) }");

    NewCodedFrameGroupAppend(350, 50, payload);
    EXPECT_FALSE(stream_->IsSeekPending());
    CheckExpectedBuffers(350, 365, payload);

    // Next append at media_time = 36.5s (cutoff = 35.5s): old forward buffer
    // [44s, 60s) sitting just ahead must still survive.
    EXPECT_TRUE(GarbageCollect(base::Milliseconds(36500), 80 * 1024));
    CheckExpectedRangesByTimestamp("{ [35000,40000) [44000,60000) }");
  }
}

TEST_F(CobaltMseEvictionTest, CobaltMseEvictionReachabilityBackwardSeek) {
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndEnableFeatureWithParameters(
      kCobaltMseEviction, {{"CobaltMseEviction_back_budget_mb", "0"},
                           {"CobaltMseEviction_reach_ms", "30000"}});

  SetStreamInfo(10, 1);  // 100ms frames, 1s GOPs.
  stream_->set_memory_limit(200 * 1024 * 1024);
  const std::vector<uint8_t> payload(64 * 1024, 0x51);

  // Buffer three disjoint ranges: [10s, 15s), [25s, 35s), [60s, 90s).
  NewCodedFrameGroupAppend(100, 50, payload);
  NewCodedFrameGroupAppend(250, 100, payload);
  NewCodedFrameGroupAppend(600, 300, payload);
  Seek(600);
  CheckExpectedBuffers(600, 620, payload);

  // Backward seek to 10s (already buffered):
  // - [25s, 35s) starts 15s ahead (<= 30s) -> kept.
  // - [60s, 90s) starts 50s ahead (> 30s) -> dropped.
  Seek(100);
  EXPECT_FALSE(stream_->IsSeekPending());
  EXPECT_TRUE(GarbageCollect(base::Seconds(10), 64 * 1024));
  CheckExpectedRangesByTimestamp("{ [10000,15000) [25000,35000) }");

  // Prebuffering-before-seek guard: while playing at 10s, appending a new
  // prebuffer range at [100s, 105s) (~12.5 MiB total > 12 MiB floor) before
  // calling Seek(100s) must be protected on the next GC because it is
  // range_for_next_append_.
  NewCodedFrameGroupAppend(1000, 50, payload);
  EXPECT_TRUE(GarbageCollect(base::Seconds(11), 64 * 1024));
  CheckExpectedRangesByTimestamp(
      "{ [10000,15000) [25000,35000) [100000,105000) }");
}

TEST_F(CobaltMseEvictionTest, CobaltMseEvictionReachabilityRespectsFloor) {
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndEnableFeatureWithParameters(
      kCobaltMseEviction, {{"CobaltMseEviction_back_budget_mb", "0"},
                           {"CobaltMseEviction_reach_ms", "30000"}});

  SetStreamInfo(10, 1);  // 100ms frames, 1s GOPs.
  stream_->set_memory_limit(200 * 1024 * 1024);
  const std::vector<uint8_t> payload(50 * 1024, 0x52);  // ~500 KiB/s

  // Two 5 MiB disjoint Shorts > 30s apart (total ~10 MiB < 12 MiB floor):
  // neither may be dropped by reachability.
  NewCodedFrameGroupAppend(0, 100, payload);    // [0, 10s), ~5 MiB
  NewCodedFrameGroupAppend(600, 100, payload);  // [60s, 70s), ~5 MiB
  Seek(0);
  CheckExpectedBuffers(0, 50, payload);

  EXPECT_TRUE(GarbageCollect(base::Seconds(5), 64 * 1024));
  CheckExpectedRangesByTimestamp("{ [0,10000) [60000,70000) }");

  // Adding a third 5 MiB range pushes total to ~15 MiB > 12 MiB floor; after
  // visiting it (so it is a stale range, not an unvisited ahead-preload) and
  // seeking back to 5s, both unreachable ranges drop.
  NewCodedFrameGroupAppend(1200, 100, payload);  // [120s, 130s), ~5 MiB
  Seek(1200);
  Seek(50);
  EXPECT_TRUE(GarbageCollect(base::Seconds(5), 64 * 1024));
  CheckExpectedRangesByTimestamp("{ [0,10000) }");
}

TEST_F(CobaltMseEvictionTest,
       CobaltMseEvictionReachabilityTrimsAheadRangeTailOnShortBackwardSeek) {
  {
    base::test::ScopedFeatureList scoped_feature_list;
    scoped_feature_list.InitAndEnableFeatureWithParameters(
        kCobaltMseEviction, {{"CobaltMseEviction_back_budget_mb", "0"},
                             {"CobaltMseEviction_reach_ms", "30000"}});

    SetStreamInfo(10, 1);  // 100ms frames, 1s GOPs.
    stream_->set_memory_limit(200 * 1024 * 1024);
    // 160 remaining frames = ~12.5 MiB > 12 MiB floor.
    const std::vector<uint8_t> payload(80 * 1024, 0x53);

    // Play [95s, 130s) to 110s, then short backward seek (-25s) to 84.5s.
    // [95s, 130s) starts 10.5s <= 30s ahead (kept for gap-fill), while GOPs
    // starting >= 114.5s (i.e. [115s, 130s)) trim from the back immediately
    // before the gap fill allocates; [114s, 115s) straddles 114.5s and stays.
    NewCodedFrameGroupAppend(950, 350, payload);
    Seek(950);
    CheckExpectedBuffers(950, 1100, payload);

    SeekToTimestampMs(84500);
    EXPECT_TRUE(stream_->IsSeekPending());
    EXPECT_TRUE(GarbageCollect(base::Milliseconds(84500), 80 * 1024));
    CheckExpectedRangesByTimestamp("{ [95000,115000) }");

    // Gap fill [84s, 95s) merges cleanly with the trimmed ahead-range and plays
    // across the join without discontinuity.
    NewCodedFrameGroupAppend(840, 110, payload);
    EXPECT_FALSE(stream_->IsSeekPending());
    CheckExpectedRangesByTimestamp("{ [84000,115000) }");
    CheckExpectedBuffers(840, 960, payload);

    // Selected range is never tail-trimmed even when it extends > reach_ms
    // ahead of playhead (e.g. after a buffered rewind).
    NewCodedFrameGroupAppend(1150, 100, payload);  // [84s, 125s)
    Seek(840);
    EXPECT_FALSE(stream_->IsSeekPending());
    EXPECT_TRUE(GarbageCollect(base::Seconds(84), 80 * 1024));
    CheckExpectedRangesByTimestamp("{ [84000,125000) }");

    // Non-pending buffered seek with a disjoint ahead-range (and stale
    // non-keyframe continuation after tail-trim): ahead-range tail trims while
    // selected_range_ stays intact, and an orphan non-keyframe continuation
    // targeting the trimmed tail is skipped without corrupting ranges.
    ResetStream(video_config_);
    SetStreamInfo(10, 1);
    stream_->set_memory_limit(200 * 1024 * 1024);
    NewCodedFrameGroupAppend(0, 50, payload);     // [0, 5s)
    NewCodedFrameGroupAppend(200, 300, payload);  // [20s, 50s)
    Seek(0);
    CheckExpectedBuffers(0, 10, payload);
    EXPECT_FALSE(stream_->IsSeekPending());
    EXPECT_TRUE(GarbageCollect(base::Seconds(1), 80 * 1024));
    // reach_cutoff = 31s -> [31s, 50s) trimmed, leaving [20s, 31s).
    CheckExpectedRangesByTimestamp("{ [0,5000) [20000,31000) }");
    // Orphan non-keyframe continuation after stale append state was reset.
    AppendBuffers("50000D100 50100D100");
    CheckExpectedRangesByTimestamp("{ [0,5000) [20000,31000) }");

    // Active prebuffering range (range_for_next_append_ after Seek) is never
    // tail-trimmed either.
    ResetStream(video_config_);
    SetStreamInfo(10, 1);
    stream_->set_memory_limit(200 * 1024 * 1024);
    NewCodedFrameGroupAppend(0, 50, payload);  // [0, 5s)
    Seek(0);
    CheckExpectedBuffers(0, 10, payload);
    NewCodedFrameGroupAppend(100, 350, payload);  // [10s, 45s) prebuffer
    EXPECT_TRUE(GarbageCollect(base::Seconds(1), 80 * 1024));
    CheckExpectedRangesByTimestamp("{ [0,5000) [10000,45000) }");
  }

  // Tail-trimming stops once remaining usage drops to the 12 MiB floor.
  {
    base::test::ScopedFeatureList scoped_feature_list;
    scoped_feature_list.InitAndEnableFeatureWithParameters(
        kCobaltMseEviction, {{"CobaltMseEviction_back_budget_mb", "0"},
                             {"CobaltMseEviction_reach_ms", "30000"}});

    ResetStream(video_config_);
    SetStreamInfo(10, 1);  // 100ms frames, 1s GOPs.
    stream_->set_memory_limit(200 * 1024 * 1024);
    const std::vector<uint8_t> payload(64 * 1024, 0x54);
    // 25 GOPs [95s, 120s) ≈ 15.6 MiB (> 12 MiB floor). Seeking to 80s puts
    // reach_cutoff=110s (10 GOPs ≈ 6.25 MiB beyond cutoff); floor stops trim
    // near 12 MiB instead of dropping all the way to ~9.4 MiB.
    NewCodedFrameGroupAppend(950, 250, payload);
    Seek(800);
    EXPECT_TRUE(GarbageCollect(base::Seconds(80), 0));
    EXPECT_GT(stream_->GetMemoryUsage(), 10u * 1024 * 1024);
    EXPECT_LE(stream_->GetMemoryUsage(), 12u * 1024 * 1024);
  }
}

TEST_F(CobaltMseEvictionTest, CobaltMseEvictionPendingSeek) {
  // 1. Back horizon during pending seeks uses seek_buffer_timestamp_ as anchor:
  //    forward pending seek evicts old behind-target data down to the 12 MiB
  //    floor before the new append allocates; backward pending seek never uses
  //    a stale media_time to drop ranges ahead of the seek target.
  {
    base::test::ScopedFeatureList scoped_feature_list;
    scoped_feature_list.InitAndEnableFeatureWithParameters(
        kCobaltMseEviction, {{"CobaltMseEviction_back_ms", "1000"},
                             {"CobaltMseEviction_reach_ms", "0"}});

    SetStreamInfo(10, 1);
    stream_->set_memory_limit(200 * 1024 * 1024);
    const std::vector<uint8_t> payload(128 * 1024, 0x61);
    NewCodedFrameGroupAppend(0, 200, payload);  // [0, 20s), ~25 MiB
    Seek(0);
    CheckExpectedBuffers(0, 100, payload);

    // Forward pending seek to unbuffered 50s: evicts behind-target GOPs ahead
    // of the new append, stopping once remaining usage reaches the 12 MiB
    // floor ([0, 11s) evicted, [11s, 20s) ≈ 11.25 MiB kept).
    Seek(500);
    EXPECT_TRUE(stream_->IsSeekPending());
    EXPECT_TRUE(GarbageCollect(base::Seconds(50), 128 * 1024));
    CheckExpectedRangesByTimestamp("{ [11000,20000) }");

    // Once [50s, 60s) (~12.5 MiB > 12 MiB floor) is appended, seek completes
    // and the remaining stale [11s, 20s) evicts completely on the next GC.
    NewCodedFrameGroupAppend(500, 100, payload);
    EXPECT_FALSE(stream_->IsSeekPending());
    EXPECT_TRUE(GarbageCollect(base::Seconds(50), 128 * 1024));
    CheckExpectedRangesByTimestamp("{ [50000,60000) }");

    // Backward pending seek to 10s with [50s, 60s) (~12.5 MiB > 12 MiB floor)
    // buffered and stale media_time = 52s: anchored to seek target 10s, so
    // [50s, 60s) stays.
    Seek(100);
    EXPECT_TRUE(stream_->IsSeekPending());
    EXPECT_TRUE(GarbageCollect(base::Seconds(52), 128 * 1024));
    CheckExpectedRangesByTimestamp("{ [50000,60000) }");
  }

  // 2. Reachability during a pending backward seek drops unreachable ranges
  //    BEFORE the new segment allocates, while keeping ranges within reach.
  {
    base::test::ScopedFeatureList scoped_feature_list;
    scoped_feature_list.InitAndEnableFeatureWithParameters(
        kCobaltMseEviction, {{"CobaltMseEviction_back_budget_mb", "0"},
                             {"CobaltMseEviction_reach_ms", "30000"}});

    ResetStream(video_config_);
    SetStreamInfo(10, 1);
    stream_->set_memory_limit(200 * 1024 * 1024);
    // [20s, 25s) + [35s, 45s) = 150 frames ≈ 14.1 MiB > 12 MiB floor.
    const std::vector<uint8_t> payload(96 * 1024, 0x62);
    NewCodedFrameGroupAppend(350, 100, payload);  // [35s, 45s)
    NewCodedFrameGroupAppend(900, 200, payload);  // [90s, 110s)
    Seek(900);
    CheckExpectedBuffers(900, 920, payload);

    // Pending backward seek to unbuffered 20s: [35s, 45s) is 15s ahead (kept),
    // [90s, 110s) is 70s ahead (dropped immediately before append allocates).
    Seek(200);
    EXPECT_TRUE(stream_->IsSeekPending());
    EXPECT_TRUE(GarbageCollect(base::Seconds(20), 96 * 1024));
    CheckExpectedRangesByTimestamp("{ [35000,45000) }");

    // Append at 20s completes the pending seek cleanly.
    NewCodedFrameGroupAppend(200, 50, payload);
    EXPECT_FALSE(stream_->IsSeekPending());
    CheckExpectedRangesByTimestamp("{ [20000,25000) [35000,45000) }");

    // Pending forward seek to unbuffered 100s drops distant ranges behind.
    Seek(1000);
    EXPECT_TRUE(stream_->IsSeekPending());
    EXPECT_TRUE(GarbageCollect(base::Seconds(100), 96 * 1024));
    CheckExpectedRangesByTimestamp("{ }");
  }
}

TEST_F(CobaltMseEvictionTest,
       CobaltMseEvictionPendingSeekMultiAppendGopProtected) {
  // Multi-append GOP spanning > max(reach_ms, back_ms) during a pending seek:
  // the partial GOP in range_for_next_append_ must survive intermediate GCs so
  // the remaining non-keyframe chunks can complete the seek.
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndEnableFeatureWithParameters(
      kCobaltMseEviction, {{"CobaltMseEviction_back_ms", "1000"},
                           {"CobaltMseEviction_reach_ms", "3000"}});

  stream_->set_memory_limit(200 * 1024 * 1024);
  SeekToTimestampMs(4000);  // 4s into a 5s GOP starting at 0s.
  EXPECT_TRUE(stream_->IsSeekPending());

  // First append delivers the keyframe chunk [0, 500ms); seek is still pending.
  NewCodedFrameGroupAppend("0D500K");
  EXPECT_TRUE(stream_->IsSeekPending());

  // Next chunk's GC (exceeding the 12 MiB floor so proactive eviction runs)
  // sees end=500ms, anchor=4000ms (3500ms behind > max(3s, 1s)), but must
  // protect range_for_next_append_ because it was appended since Seek.
  EXPECT_TRUE(GarbageCollect(base::Milliseconds(4000), 13 * 1024 * 1024));
  CheckExpectedRangesByTimestamp("{ [0,500) }");

  // Remaining non-keyframes of the GOP append cleanly and complete the seek.
  AppendBuffers(
      "500D500 1000D500 1500D500 2000D500 2500D500 "
      "3000D500 3500D500 4000D500 4500D500");
  EXPECT_FALSE(stream_->IsSeekPending());
  CheckExpectedRangesByTimestamp("{ [0,5000) }");
  CheckExpectedBuffers(
      "0D500K 500D500 1000D500 1500D500 2000D500 2500D500 "
      "3000D500 3500D500 4000D500 4500D500");
}

TEST_F(CobaltMseEvictionTest,
       CobaltMseEvictionRewindGapFillMergeDoesNotStallHorizon) {
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndEnableFeatureWithParameters(
      kCobaltMseEviction, {{"CobaltMseEviction_back_ms", "1000"},
                           {"CobaltMseEviction_reach_ms", "0"}});

  SetStreamInfo(10, 1);  // 100ms frames, 1s GOPs.
  stream_->set_memory_limit(200 * 1024 * 1024);
  const std::vector<uint8_t> payload(64 * 1024, 0x63);

  // Buffer [95s, 125s), rewind to 90s, fill [90s, 95s) which merges into
  // [90s, 125s) (~21.9 MiB > 12 MiB floor) while leaving
  // highest_buffered_end_time_in_append_sequence_=95s.
  NewCodedFrameGroupAppend(950, 300, payload);
  Seek(900);
  NewCodedFrameGroupAppend(900, 50, payload);
  CheckExpectedRangesByTimestamp("{ [90000,125000) }");

  // Advance playhead past 95s to 100s; horizon must evict [90s, 99s) without
  // being stalled by the stale append-sequence end time (FreeBuffers preserves
  // only the single last-appended GOP [94s, 95s) until the next append moves
  // last_appended_buffer_timestamp_).
  CheckExpectedBuffers(900, 1000, payload);
  EXPECT_TRUE(GarbageCollect(base::Seconds(100), 64 * 1024));
  CheckExpectedRangesByTimestamp("{ [94000,95000) [99000,125000) }");

  // Once the next forward append [125s, 130s) arrives, [94s, 95s) evicts too.
  NewCodedFrameGroupAppend(1250, 50, payload);
  EXPECT_TRUE(GarbageCollect(base::Seconds(100), 64 * 1024));
  CheckExpectedRangesByTimestamp("{ [99000,130000) }");
}

TEST_F(CobaltMseEvictionTest, CobaltMseEvictionReachabilityAndSlackSinglePass) {
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndEnableFeatureWithParameters(
      kCobaltMseEviction, {{"CobaltMseEviction_back_ms", "1000"},
                           {"CobaltMseEviction_reach_ms", "30000"}});

  SetStreamInfo(10, 1);  // 100ms frames, 1s GOPs.
  stream_->set_memory_limit(200 * 1024 * 1024);
  // 8 remaining GOPs = ~12.5 MiB > 12 MiB floor.
  const std::vector<uint8_t> payload(160 * 1024, 0x72);

  // 10 GOPs at [0, 10s) plus 5 unreachable GOPs at [80s, 85s).
  NewCodedFrameGroupAppend(0, 100, payload);
  NewCodedFrameGroupAppend(800, 50, payload);
  Seek(0);
  CheckExpectedBuffers(0, 90, payload);

  const size_t total_bytes = stream_->GetMemoryUsage();
  const size_t gop_bytes = total_bytes / 15;

  // 1. Deferred-free allocator (pool.allocated stays at total_bytes until next
  //    Allocate()): dropping [80s, 85s) frees 5 GOPs into pending_frees_, which
  //    covers the 3-GOP append so back horizon must not double-evict [0, 10s).
  SetPoolMemoryStatsForTesting(total_bytes, total_bytes);
  EXPECT_TRUE(
      GarbageCollect(base::Seconds(9), static_cast<int>(gop_bytes * 3)));
  CheckExpectedRangesByTimestamp("{ [0,10000) }");

  // 2. Immediate-free allocator (e.g. per-block release where pool.allocated
  //    drops synchronously during reachability): slack must NOT double-count
  //    the already-reflected 5-GOP drop.
  //    capacity = 14 GOPs, 8*max_buffer ≈ 0.8 GOP -> usable ≈ 13.2 GOPs; after
  //    reach drops 5 GOPs, pool.allocated is 10 GOPs -> usable slack ≈ 3.2
  //    GOPs; a 5-GOP append overflows by ~1.8 GOPs and evicts 2 GOPs ([0, 2s)).
  ResetStream(video_config_);
  SetStreamInfo(10, 1);
  stream_->set_memory_limit(200 * 1024 * 1024);
  NewCodedFrameGroupAppend(0, 100, payload);
  NewCodedFrameGroupAppend(800, 50, payload);
  Seek(0);
  CheckExpectedBuffers(0, 90, payload);
  SetImmediateFreePoolMemoryStatsForTesting(gop_bytes * 14);
  EXPECT_TRUE(
      GarbageCollect(base::Seconds(9), static_cast<int>(gop_bytes * 5)));
  CheckExpectedRangesByTimestamp("{ [2000,10000) }");
}

TEST_F(CobaltMseEvictionTest, CobaltMseEvictionTrackBufferAndClamping) {
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndEnableFeatureWithParameters(
      kCobaltMseEviction, {{"CobaltMseEviction_back_ms", "2000"},
                           {"CobaltMseEviction_reach_ms", "30000"}});

  SetStreamInfo(10, 1);  // 100ms frames, 1s GOPs.
  stream_->set_memory_limit(200 * 1024 * 1024);
  // 12 GOPs remaining after Part 1 = ~15 MiB > 12 MiB floor.
  const std::vector<uint8_t> payload(128 * 1024, 0x73);

  // 1. Non-empty track buffer (overlap append over active GOP):
  NewCodedFrameGroupAppend(0, 200, payload);    // [0, 20s)
  NewCodedFrameGroupAppend(900, 100, payload);  // [90s, 100s) unreachable
  Seek(100);
  CheckExpectedBuffers(100, 105, payload);  // mid-GOP [10s, 11s)
  // Overlap [10s, 15s) puts remaining frames of [10s, 11s) into track_buffer_.
  NewCodedFrameGroupAppend(100, 50, payload);

  EXPECT_TRUE(GarbageCollect(base::Milliseconds(10500), 128 * 1024));
  // [90s, 100s) dropped by reachability, [0, 8s) evicted by 2s back horizon,
  // and [8s, 20s) stays so track_buffer_ transitions seamlessly.
  CheckExpectedRangesByTimestamp("{ [8000,20000) }");
  CheckExpectedBuffers(106, 120, payload);

  // 2. media_time past selected_range_ end (audio clock ahead) clamps to
  //    selected_range_->GetBufferedEndTimestamp() (20s), so cutoff = 18s
  //    (FreeBuffers preserves the last-appended GOP [14s, 15s), while clamping
  //    keeps [18s, 20s) intact instead of evicting [18s, 19s)). Pass 10 MiB
  //    newDataSize so the 12 MiB floor budget (~13 MiB) covers all 9 evicted
  //    GOPs (~11.25 MiB) and would also have evicted [18s, 19s) without clamp.
  CheckExpectedBuffers(121, 199, payload);
  EXPECT_TRUE(GarbageCollect(base::Seconds(22), 10 * 1024 * 1024));
  CheckExpectedRangesByTimestamp("{ [14000,15000) [18000,20000) }");
}

TEST_F(CobaltMseEvictionTest, CobaltMseEvictionOnMemoryPressure) {
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitWithFeaturesAndParameters(
      {{kCobaltMseEviction,
        {{"CobaltMseEviction_back_ms", "2000"},
         {"CobaltMseEviction_reach_ms", "0"}}},
       {kMemoryPressureBasedSourceBufferGC, {}}},
      {});

  SetStreamInfo(10, 1);  // 100ms frames, 1s GOPs.
  stream_->set_memory_limit(200 * 1024 * 1024);
  const std::vector<uint8_t> payload(128 * 1024, 0x82);
  // 160 buffers = 16s [0, 16000ms), ~20 MiB (> 12 MiB floor so Cobalt
  // proactive eviction actually runs on memory-pressure GC).
  NewCodedFrameGroupAppend(0, 160, payload);
  Seek(0);
  CheckExpectedBuffers(0, 140, payload);

  // MODERATE instant GC runs Cobalt proactive eviction (2s back horizon from
  // 14s, freeing 7 GOPs until remaining memory drops under the 12 MiB floor ->
  // [7s, 16s)) while stock kMemoryPressureBasedSourceBufferGC (100 MiB
  // effective limit) does not evict further.
  stream_->OnMemoryPressure(
      base::Seconds(14),
      base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_MODERATE, true);
  CheckExpectedRangesByTimestamp("{ [7000,16000) }");

  // Under EOS, proactive eviction is skipped and stock CRITICAL memory
  // pressure (effective_memory_limit = 0) evicts up to media_time=14s cleanly
  // without hitting DCHECK(!end_of_stream_).
  stream_->MarkEndOfStream();
  stream_->OnMemoryPressure(
      base::Seconds(14),
      base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_CRITICAL, true);
  CheckExpectedRangesByTimestamp("{ [14000,16000) }");
}

TEST_F(CobaltMseEvictionTest,
       CobaltMseEvictionNewDataOverMemoryLimitDelegatesToBase) {
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndEnableFeatureWithParameters(
      kCobaltMseEviction, {{"CobaltMseEviction_back_ms", "1000"},
                           {"CobaltMseEviction_reach_ms", "0"}});

  SetStreamInfo(10, 1);  // 100ms frames, 1s GOPs.
  const std::vector<uint8_t> payload(128 * 1024, 0x83);
  stream_->set_memory_limit(20 * 1024 * 1024);
  NewCodedFrameGroupAppend(0, 140, payload);  // ~17.5 MiB (> 12 MiB floor).
  Seek(0);
  CheckExpectedBuffers(0, 120, payload);

  // newDataSize exceeding memory_limit_ must fail via base GC (logging
  // MEDIA_LOG) without proactively evicting buffered data first.
  EXPECT_MEDIA_LOG(testing::HasSubstr("exceeds memory_limit_="));
  EXPECT_FALSE(GarbageCollect(base::Seconds(12), 25 * 1024 * 1024));
  CheckExpectedRangesByTimestamp("{ [0,14000) }");
}

TEST_F(CobaltMseEvictionTest, CobaltMseEvictionSlackRidesCommittedPool) {
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndEnableFeatureWithParameters(
      kCobaltMseEviction, {{"CobaltMseEviction_back_ms", "1000"},
                           {"CobaltMseEviction_reach_ms", "0"}});

  SetStreamInfo(10, 1);  // 100ms frames, 1s GOPs.
  stream_->set_memory_limit(200 * 1024 * 1024);
  // 10 GOPs = ~15.6 MiB > 12 MiB floor (~1.56 MiB/GOP).
  const std::vector<uint8_t> payload(160 * 1024, 0x71);
  NewCodedFrameGroupAppend(0, 100, payload);
  Seek(0);
  CheckExpectedBuffers(0, 90, payload);

  const size_t total_bytes = stream_->GetMemoryUsage();
  const size_t gop_bytes = total_bytes / 10;

  // 1. Ample slack above scaled headroom (160 KiB frames -> ~0.8 GOP headroom;
  //    3 GOPs raw free -> ~2.2 GOPs usable; append is 2 GOPs): rides slack,
  //    zero eviction.
  SetPoolMemoryStatsForTesting(total_bytes, total_bytes + gop_bytes * 3);
  EXPECT_TRUE(
      GarbageCollect(base::Seconds(9), static_cast<int>(gop_bytes * 2)));
  CheckExpectedRangesByTimestamp("{ [0,10000) }");

  // 2. Append exceeds usable slack by < 1 GOP (1 GOP raw free -> ~0.2 GOP
  //    usable; append is 1 GOP -> ~0.8 GOP overflow): evicts only 1 GOP behind
  //    horizon, keeping [1s, 8s) in committed slack for free.
  SetPoolMemoryStatsForTesting(total_bytes, total_bytes + gop_bytes);
  EXPECT_TRUE(GarbageCollect(base::Seconds(9), static_cast<int>(gop_bytes)));
  CheckExpectedRangesByTimestamp("{ [1000,10000) }");

  // 3. Content-scaled fragmentation headroom (8 * max_appended_buffer_bytes_):
  //    With 160 KiB frames (~1.25 MiB headroom), 98 MiB / 100 MiB leaves
  //    ~768 KiB usable slack so a 256 KiB append fits with zero eviction.
  SetPoolMemoryStatsForTesting(98u * 1024 * 1024, 100u * 1024 * 1024);
  EXPECT_TRUE(GarbageCollect(base::Seconds(9), 256 * 1024));
  CheckExpectedRangesByTimestamp("{ [1000,10000) }");

  //    Appending a 512 KiB-frame GOP scales headroom to ~4 MiB (~96 MiB usable
  //    on a 100 MiB pool): the same 98 MiB + 256 KiB append now exceeds usable
  //    capacity by ~2.25 MiB, evicting 2 GOPs (~1.56 MiB each) proactively.
  const std::vector<uint8_t> large_payload(512 * 1024, 0x76);
  NewCodedFrameGroupAppend(100, 10, large_payload);  // [10s, 11s)
  EXPECT_TRUE(GarbageCollect(base::Seconds(9), 256 * 1024));
  CheckExpectedRangesByTimestamp("{ [3000,11000) }");

  // 4. Uninitialized pool (capacity == 0): falls back to normal back horizon.
  //    Pass 10 MiB newDataSize so floor budget covers all 5 GOPs [3s, 8s).
  SetPoolMemoryStatsForTesting(0, 0);
  EXPECT_TRUE(GarbageCollect(base::Seconds(9), 10 * 1024 * 1024));
  CheckExpectedRangesByTimestamp("{ [8000,11000) }");
}

TEST_F(CobaltMseEvictionTest,
       CobaltMseEvictionSlackSkipsPoolQueryWhenNoGopEvictable) {
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndEnableFeatureWithParameters(
      kCobaltMseEviction, {{"CobaltMseEviction_back_ms", "5000"},
                           {"CobaltMseEviction_reach_ms", "0"}});

  SetStreamInfo(10, 1);  // 100ms frames, 1s GOPs.
  stream_->set_memory_limit(200 * 1024 * 1024);
  // 10 GOPs = ~19.5 MiB; 7 GOPs remaining after eviction = ~13.7 MiB > 12 MiB
  // floor so follow-up calls still enter RunProactiveEviction.
  const std::vector<uint8_t> payload(200 * 1024, 0x74);
  NewCodedFrameGroupAppend(0, 100, payload);
  Seek(0);
  CheckExpectedBuffers(0, 55, payload);

  const size_t total_bytes = stream_->GetMemoryUsage();
  const size_t gop_bytes = total_bytes / 10;
  SetPoolMemoryStatsForTesting(total_bytes, total_bytes);

  // Within horizon (media_time=4s <= 5s): no pool query.
  EXPECT_TRUE(GarbageCollect(base::Seconds(4), 200 * 1024));
  EXPECT_EQ(0, pool_memory_stats_query_count_);

  // Mid-GOP cutoff (5.5s - 5s = 0.5s straddles [0, 1s)): no pool query.
  EXPECT_TRUE(GarbageCollect(base::Milliseconds(5500), 200 * 1024));
  EXPECT_EQ(0, pool_memory_stats_query_count_);

  // Front GOP contains next read position (even if media_time is ahead): no
  // pool query.
  Seek(0);
  EXPECT_TRUE(GarbageCollect(base::Seconds(8), 200 * 1024));
  EXPECT_EQ(0, pool_memory_stats_query_count_);

  // Once playhead and read position pass the horizon (cutoff=3s), pool is
  // queried once and GOPs [0, 3s) evict; immediate re-call at the same cutoff
  // finds no evictable GOP and skips querying the pool again.
  CheckExpectedBuffers(0, 80, payload);
  EXPECT_TRUE(
      GarbageCollect(base::Seconds(8), static_cast<int>(gop_bytes * 3)));
  EXPECT_EQ(1, pool_memory_stats_query_count_);
  CheckExpectedRangesByTimestamp("{ [3000,10000) }");

  EXPECT_TRUE(GarbageCollect(base::Seconds(8), 200 * 1024));
  EXPECT_EQ(1, pool_memory_stats_query_count_);

  // Multi-range stream (e.g. post-backward-seek): when front range has no GOP
  // earlier than horizon_cutoff, pool query is still skipped.
  NewCodedFrameGroupAppend(500, 100, payload);  // [50s, 60s)
  Seek(30);
  CheckExpectedBuffers(30, 45, payload);
  EXPECT_TRUE(GarbageCollect(base::Seconds(5), 200 * 1024));
  EXPECT_EQ(1, pool_memory_stats_query_count_);
  CheckExpectedRangesByTimestamp("{ [3000,10000) [50000,60000) }");
}

TEST_F(CobaltMseEvictionTest, CobaltMseEvictionConfigFollowsFeatureState) {
  SetStreamInfo(10, 1);  // 100ms frames, 1s GOPs.
  stream_->set_memory_limit(200 * 1024 * 1024);
  const std::vector<uint8_t> payload(64 * 1024, 0x75);
  NewCodedFrameGroupAppend(0, 100, payload);  // [0, 10000ms), ~6.25 MiB
  Seek(0);
  CheckExpectedBuffers(0, 80, payload);

  // 1. Feature disabled: stock behavior (no proactive eviction).
  EXPECT_TRUE(GarbageCollect(base::Seconds(8), 0));
  CheckExpectedRangesByTimestamp("{ [0,10000) }");

  // 2. Feature enabled without param overrides (~6.25 MiB is below the 12 MiB
  //    floor so nothing evicts).
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndEnableFeature(kCobaltMseEviction);
  EXPECT_TRUE(GarbageCollect(base::Seconds(8), 0));
  EXPECT_TRUE(GarbageCollect(base::Seconds(8), 0));
  CheckExpectedRangesByTimestamp("{ [0,10000) }");

  // 3. Re-enabling with parameters takes effect on the same stream, which
  //    must observe back_ms=5000.
  scoped_feature_list.Reset();
  scoped_feature_list.InitAndEnableFeatureWithParameters(
      kCobaltMseEviction, {{"CobaltMseEviction_back_ms", "5000"},
                           {"CobaltMseEviction_reach_ms", "0"}});
  EXPECT_TRUE(GarbageCollect(base::Seconds(8), 12 * 1024 * 1024));
  CheckExpectedRangesByTimestamp("{ [3000,10000) }");

  // 4. Tightening parameters to back_ms=2000 on the same stream takes effect.
  scoped_feature_list.Reset();
  scoped_feature_list.InitAndEnableFeatureWithParameters(
      kCobaltMseEviction, {{"CobaltMseEviction_back_ms", "2000"},
                           {"CobaltMseEviction_reach_ms", "0"}});
  EXPECT_TRUE(GarbageCollect(base::Seconds(8), 12 * 1024 * 1024));
  CheckExpectedRangesByTimestamp("{ [6000,10000) }");

  // 5. Disabling the feature again immediately restores stock behavior.
  scoped_feature_list.Reset();
  CheckExpectedBuffers(81, 90, payload);
  EXPECT_TRUE(GarbageCollect(base::Seconds(9), 12 * 1024 * 1024));
  CheckExpectedRangesByTimestamp("{ [6000,10000) }");
}

TEST_F(CobaltMseEvictionTest, CobaltMseEvictionAudioStreamUntouched) {
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndEnableFeatureWithParameters(
      kCobaltMseEviction, {{"CobaltMseEviction_back_ms", "1000"},
                           {"CobaltMseEviction_reach_ms", "1000"}});

  SetAudioStream();
  SetStreamInfo(10, 10);  // 100ms audio frames, all keyframes.
  stream_->set_memory_limit(30 * 1024 * 1024);
  const std::vector<uint8_t> payload(64 * 1024, 0x91);

  // Two disjoint audio ranges totaling ~3.1 MiB (> 1s apart).
  NewCodedFrameGroupAppend(0, 30, payload);    // [0, 3000ms)
  NewCodedFrameGroupAppend(200, 20, payload);  // [20000, 22000ms)
  Seek(0);
  CheckExpectedBuffers(0, 25, payload);

  // Neither back_ms nor reach_ms affects audio, even above the 12 MiB floor.
  EXPECT_TRUE(GarbageCollect(base::Milliseconds(2500), 13 * 1024 * 1024));
  CheckExpectedRangesByTimestamp("{ [0,3000) [20000,22000) }");
}

TEST_F(CobaltMseEvictionTest, CobaltMseEvictionQuantizedBackBudgetRungs) {
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndEnableFeatureWithParameters(
      kCobaltMseEviction, {{"CobaltMseEviction_back_ms", "-1"},
                           {"CobaltMseEviction_back_budget_mb", "20"},
                           {"CobaltMseEviction_reach_ms", "0"}});

  // 1. Low bitrate (~500 KiB/s, 31 * 500 KiB = 15.1 MiB <= 20 MiB) -> 31s rung.
  SetStreamInfo(10, 1);  // 100ms frames, 1s GOPs.
  stream_->set_memory_limit(200 * 1024 * 1024);
  const std::vector<uint8_t> low_payload(50 * 1024, 0xA1);
  NewCodedFrameGroupAppend(0, 400, low_payload);  // [0, 40s)
  Seek(0);
  CheckExpectedBuffers(0, 350, low_payload);
  EXPECT_TRUE(GarbageCollect(base::Seconds(35), 0));
  CheckExpectedRangesByTimestamp("{ [4000,40000) }");  // 35s - 31s = 4s

  // 2. Mid bitrate (~800 KiB/s, 31*800 KiB > 20 MiB, 21*800 KiB <= 20 MiB)
  //    -> 21s rung.
  ResetStream(video_config_);
  SetStreamInfo(10, 1);
  stream_->set_memory_limit(200 * 1024 * 1024);
  const std::vector<uint8_t> mid_payload(80 * 1024, 0xA2);
  NewCodedFrameGroupAppend(0, 350, mid_payload);  // [0, 35s)
  Seek(0);
  CheckExpectedBuffers(0, 300, mid_payload);
  EXPECT_TRUE(GarbageCollect(base::Seconds(30), 0));
  CheckExpectedRangesByTimestamp("{ [9000,35000) }");  // 30s - 21s = 9s

  // 3. High bitrate (~2.5 MiB/s, 21*2.5 MiB > 20 MiB) -> 11s minimum rung.
  ResetStream(video_config_);
  SetStreamInfo(10, 1);
  stream_->set_memory_limit(200 * 1024 * 1024);
  const std::vector<uint8_t> high_payload(256 * 1024, 0xA3);
  NewCodedFrameGroupAppend(0, 250, high_payload);  // [0, 25s)
  Seek(0);
  CheckExpectedBuffers(0, 200, high_payload);
  EXPECT_TRUE(GarbageCollect(base::Seconds(20), 0));
  CheckExpectedRangesByTimestamp("{ [9000,25000) }");  // 20s - 11s = 9s

  // 4. Startup guard (< 2s total buffered duration): even at very high bitrate
  //    (~5 MiB/s), defaults to 31s rung instead of dropping to 11s; once total
  //    buffered duration reaches 2s, transitions immediately to the 11s rung.
  //    Use 500ms GOPs (SetStreamInfo(10, 2)) so 15 frames form 3 complete GOPs
  //    [0, 1500) (< 2s) and an 11s rung would evict GOPs 0 and 1. Pass 10 MiB
  //    newDataSize so ranges_size + newDataSize exceeds the 12 MiB floor.
  ResetStream(video_config_);
  SetStreamInfo(10, 2);  // 100ms frames, 500ms GOPs.
  stream_->set_memory_limit(200 * 1024 * 1024);
  const std::vector<uint8_t> huge_payload(512 * 1024, 0xA4);
  NewCodedFrameGroupAppend(0, 15, huge_payload);  // [0, 1.5s), 3 GOPs (< 2s)
  Seek(200);  // Pending forward seek to 20s: 20s < 31s keeps all 3 GOPs;
              // an 11s rung would have cutoff=9s and evict [0, 1000).
  EXPECT_TRUE(stream_->IsSeekPending());
  EXPECT_TRUE(GarbageCollect(base::Seconds(20), 10 * 1024 * 1024));
  CheckExpectedRangesByTimestamp("{ [0,1500) }");

  // Appending one more 500ms GOP brings total buffered duration to 2.0s (>= 2s)
  // at ~5 MiB/s -> switches to 11s rung and evicts [0, 1500) (preserving only
  // the last appended GOP [1500, 2000)). Re-issue Seek(200) so [0, 2000) is
  // not protected by the post-seek multi-append GOP guard.
  AppendBuffers(15, 5, huge_payload);  // [0, 2.0s)
  Seek(200);
  EXPECT_TRUE(GarbageCollect(base::Seconds(20), 10 * 1024 * 1024));
  CheckExpectedRangesByTimestamp("{ [1500,2000) }");

  // 5. Explicit back_ms >= 0 takes precedence over back_budget_mb.
  scoped_feature_list.Reset();
  scoped_feature_list.InitAndEnableFeatureWithParameters(
      kCobaltMseEviction, {{"CobaltMseEviction_back_ms", "5000"},
                           {"CobaltMseEviction_back_budget_mb", "20"},
                           {"CobaltMseEviction_reach_ms", "0"}});
  ResetStream(video_config_);
  SetStreamInfo(10, 1);
  stream_->set_memory_limit(200 * 1024 * 1024);
  NewCodedFrameGroupAppend(0, 200, low_payload);  // Low bitrate (would be 31s)
  Seek(0);
  CheckExpectedBuffers(0, 150, low_payload);
  EXPECT_TRUE(GarbageCollect(base::Seconds(15), 8 * 1024 * 1024));
  CheckExpectedRangesByTimestamp("{ [10000,20000) }");  // Explicit 5s wins.

  // 6. back_budget_mb <= 0 with back_ms < 0 disables adaptive back-horizon.
  scoped_feature_list.Reset();
  scoped_feature_list.InitAndEnableFeatureWithParameters(
      kCobaltMseEviction, {{"CobaltMseEviction_back_ms", "-1"},
                           {"CobaltMseEviction_back_budget_mb", "0"},
                           {"CobaltMseEviction_reach_ms", "0"}});
  ResetStream(video_config_);
  SetStreamInfo(10, 1);
  stream_->set_memory_limit(200 * 1024 * 1024);
  NewCodedFrameGroupAppend(0, 250, high_payload);
  Seek(0);
  CheckExpectedBuffers(0, 200, high_payload);
  EXPECT_TRUE(GarbageCollect(base::Seconds(20), 0));
  CheckExpectedRangesByTimestamp("{ [0,25000) }");

  // 7. Multi-range bitrate summation uses sum of buffered range durations
  //    (not end-to-end span across gaps): two 15s ranges [0, 15s) + [25s, 40s)
  //    at ~800 KiB/s sum to 30s -> 21s rung (40s span would yield ~600 KiB/s ->
  //    31s rung).
  scoped_feature_list.Reset();
  scoped_feature_list.InitAndEnableFeatureWithParameters(
      kCobaltMseEviction, {{"CobaltMseEviction_back_ms", "-1"},
                           {"CobaltMseEviction_back_budget_mb", "20"},
                           {"CobaltMseEviction_reach_ms", "0"}});
  ResetStream(video_config_);
  SetStreamInfo(10, 1);
  stream_->set_memory_limit(200 * 1024 * 1024);
  NewCodedFrameGroupAppend(0, 150, mid_payload);    // [0, 15s)
  NewCodedFrameGroupAppend(250, 150, mid_payload);  // [25s, 40s)
  Seek(250);
  CheckExpectedBuffers(250, 350, mid_payload);
  EXPECT_TRUE(GarbageCollect(base::Seconds(35), 0));
  CheckExpectedRangesByTimestamp("{ [14000,15000) [25000,40000) }");

  // 8. Dynamic ABR bitrate upshift transitions cleanly from 31s down to 11s.
  ResetStream(video_config_);
  SetStreamInfo(10, 1);
  stream_->set_memory_limit(200 * 1024 * 1024);
  NewCodedFrameGroupAppend(0, 400, low_payload);  // [0, 40s) at ~500 KiB/s
  Seek(0);
  CheckExpectedBuffers(0, 350, low_payload);
  EXPECT_TRUE(GarbageCollect(base::Seconds(35), 0));
  CheckExpectedRangesByTimestamp("{ [4000,40000) }");  // 31s rung.

  const std::vector<uint8_t> upshift_payload(400 * 1024, 0xA5);  // ~4 MiB/s
  AppendBuffers(400, 150, upshift_payload);  // [40s, 55s), lifts avg > 1.5MiB/s
  EXPECT_TRUE(GarbageCollect(base::Seconds(35), 0));
  CheckExpectedRangesByTimestamp("{ [24000,55000) }");  // Shifted to 11s rung.
}

TEST_F(CobaltMseEvictionTest,
       CobaltMseEvictionAheadPreloadProtectedAcrossShortsLoopAndEarlyAppend) {
  // Bare-enable defaults: back_budget_mb=20, reach_ms=30000, hardcoded 12 MiB
  // small-video floor, and hardcoded pool-slack gating.
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitWithFeatures({kCobaltMseEviction},
                                       {kMemoryPressureBasedSourceBufferGC});

  SetStreamInfo(10, 1);  // 100ms frames, 1s GOPs.
  stream_->set_memory_limit(200 * 1024 * 1024);
  const std::vector<uint8_t> payload(50 * 1024,
                                     0xD1);  // ~500 KiB/s -> 31s rung

  // Short #1 [0, 30s) (~15 MiB > 12 MiB floor) playing at 15s.
  NewCodedFrameGroupAppend(0, 300, payload);
  Seek(0);
  CheckExpectedBuffers(0, 150, payload);

  // Pseudo-gapless Shorts/DIBS +100 s ahead preload for Short #2 [130s, 132s)
  // (~1 MiB <= 8 MiB cap, 2s <= 15s cap).
  NewCodedFrameGroupAppend(1300, 20, payload);
  CheckExpectedRangesByTimestamp("{ [0,30000) [130000,132000) }");

  // Appending back onto Short #1 (ShortsLoopBufferLaunch / EarlyAppend) moves
  // range_for_next_append_ off the preload; preload must still survive GC.
  NewCodedFrameGroupAppend(300, 50, payload);  // [0, 35s)
  EXPECT_TRUE(GarbageCollect(base::Seconds(15), 50 * 1024));
  CheckExpectedRangesByTimestamp("{ [0,35000) [130000,132000) }");

  // loopToStart calls Seek(0), clearing appended_since_last_seek_; preload must
  // still survive GC and subsequent appends onto Short #1.
  Seek(0);
  EXPECT_FALSE(stream_->IsSeekPending());
  EXPECT_TRUE(GarbageCollect(base::Seconds(0), 50 * 1024));
  CheckExpectedRangesByTimestamp("{ [0,35000) [130000,132000) }");

  // Multi-append continuation onto the preload ([132s, 134s), total 4s / ~2
  // MiB) followed by appending back onto Short #1 preserves the full preload
  // range.
  NewCodedFrameGroupAppend(1320, 20, payload);
  NewCodedFrameGroupAppend(350, 10, payload);  // [0, 36s)
  EXPECT_TRUE(GarbageCollect(base::Seconds(5), 50 * 1024));
  CheckExpectedRangesByTimestamp("{ [0,36000) [130000,134000) }");

  // Swiping to Short #2 (Seek(130s)) selects the preload range (revoking
  // preload status) and evicts dead Short #1 [0, 36s) via too_far_behind.
  Seek(1300);
  EXPECT_FALSE(stream_->IsSeekPending());
  CheckExpectedBuffers(1300, 1310, payload);
  EXPECT_TRUE(GarbageCollect(base::Seconds(131), 50 * 1024));
  CheckExpectedRangesByTimestamp("{ [130000,134000) }");

  // Once transitioned into, [130s, 134s) is no longer treated as preload: a
  // later backward seek back to 0s with > 12 MiB buffered evicts it cleanly.
  Seek(0);
  EXPECT_TRUE(stream_->IsSeekPending());
  NewCodedFrameGroupAppend(0, 260, payload);  // [0, 26s), ~13 MiB
  EXPECT_FALSE(stream_->IsSeekPending());
  EXPECT_TRUE(GarbageCollect(base::Seconds(0), 50 * 1024));
  CheckExpectedRangesByTimestamp("{ [0,26000) }");
}

TEST_F(
    CobaltMseEvictionTest,
    CobaltMseEvictionAheadPreloadRejectsVodBackwardScrubOversizedSuperseded) {
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndEnableFeatureWithParameters(
      kCobaltMseEviction, {{"CobaltMseEviction_back_budget_mb", "0"},
                           {"CobaltMseEviction_reach_ms", "30000"}});

  SetStreamInfo(10, 1);  // 100ms frames, 1s GOPs.
  stream_->set_memory_limit(200 * 1024 * 1024);
  const std::vector<uint8_t> payload(64 * 1024, 0xD2);

  // 1. VOD backward scrub: even a small (<= 8 MiB, <= 15s) stale ahead range
  //    left behind by seeking backward from 42s to 5s is NOT an ahead-preload
  //    and must be evicted cleanly once usage exceeds the 12 MiB floor.
  NewCodedFrameGroupAppend(400, 50, payload);  // [40s, 45s), ~3.1 MiB, 5s
  Seek(400);
  CheckExpectedBuffers(400, 420, payload);
  Seek(50);
  NewCodedFrameGroupAppend(50, 50, payload);  // [5s, 10s), completes Seek(5s)
  EXPECT_TRUE(GarbageCollect(base::Seconds(5), 10 * 1024 * 1024));
  CheckExpectedRangesByTimestamp("{ [5000,10000) }");

  // 2. Oversized ahead range (> 8 MiB) does not qualify for preload protection.
  ResetStream(video_config_);
  SetStreamInfo(10, 1);
  stream_->set_memory_limit(200 * 1024 * 1024);
  const std::vector<uint8_t> large_payload(256 * 1024, 0xD3);
  NewCodedFrameGroupAppend(0, 300, payload);  // [0, 30s)
  Seek(0);
  CheckExpectedBuffers(0, 150, payload);
  NewCodedFrameGroupAppend(1300, 40, large_payload);  // [130s, 134s), 10 MiB
  NewCodedFrameGroupAppend(300, 10, payload);         // moves append to [0,31s)
  EXPECT_TRUE(GarbageCollect(base::Seconds(15), 64 * 1024));
  CheckExpectedRangesByTimestamp("{ [0,31000) }");

  // 3. Over-duration ahead range (> 15s, even <= 8 MiB) is evicted, both when
  //    appended in one shot and when grown past 15s across multiple appends.
  const std::vector<uint8_t> tiny_payload(10 * 1024, 0xD4);
  NewCodedFrameGroupAppend(1300, 160, tiny_payload);  // [130s, 146s), ~1.6 MiB
  NewCodedFrameGroupAppend(310, 10, payload);         // [0, 32s)
  EXPECT_TRUE(GarbageCollect(base::Seconds(15), 64 * 1024));
  CheckExpectedRangesByTimestamp("{ [0,32000) }");

  NewCodedFrameGroupAppend(1300, 20, tiny_payload);   // [130s, 132s) valid
  NewCodedFrameGroupAppend(1320, 140, tiny_payload);  // grows to 16s > 15s
  NewCodedFrameGroupAppend(320, 10, payload);         // [0, 33s)
  EXPECT_TRUE(GarbageCollect(base::Seconds(15), 64 * 1024));
  CheckExpectedRangesByTimestamp("{ [0,33000) }");

  // 4. Superseded older preload is evicted while only the latest preload stays.
  NewCodedFrameGroupAppend(1300, 20, tiny_payload);  // older preload [130,132s)
  NewCodedFrameGroupAppend(2600, 20, tiny_payload);  // newer preload [260,262s)
  NewCodedFrameGroupAppend(330, 10, payload);        // [0, 34s)
  EXPECT_TRUE(GarbageCollect(base::Seconds(15), 64 * 1024));
  CheckExpectedRangesByTimestamp("{ [0,34000) [260000,262000) }");

  // 5. Seeking past the preload revokes protection so skipped preload drops.
  Seek(3000);  // pending seek to 300s (> 260s preload start)
  EXPECT_TRUE(stream_->IsSeekPending());
  EXPECT_TRUE(GarbageCollect(base::Seconds(300), 64 * 1024));
  CheckExpectedRangesByTimestamp("{ }");
}

TEST_F(CobaltMseEvictionTest, CobaltMseEvictionAheadPreloadLifecycleSafety) {
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitWithFeatures({kCobaltMseEviction},
                                       {kMemoryPressureBasedSourceBufferGC});

  SetStreamInfo(10, 1);  // 100ms frames, 1s GOPs.
  stream_->set_memory_limit(200 * 1024 * 1024);
  // 200 frames ≈ 13.7 MiB > 12 MiB floor so proactive reachability runs.
  const std::vector<uint8_t> payload(70 * 1024, 0xD5);
  NewCodedFrameGroupAppend(0, 200, payload);  // [0, 20s)
  Seek(0);
  CheckExpectedBuffers(0, 100, payload);

  // Explicit Remove() deletes preload range without dangling pointer.
  NewCodedFrameGroupAppend(1300, 20, payload);  // preload [130s, 132s)
  EXPECT_TRUE(cobalt_stream_->HasAheadPreloadRangeForTesting());
  stream_->Remove(base::Seconds(130), base::Seconds(135), base::Seconds(200));
  EXPECT_FALSE(cobalt_stream_->HasAheadPreloadRangeForTesting());
  CheckExpectedRangesByTimestamp("{ [0,20000) }");
  EXPECT_TRUE(GarbageCollect(base::Seconds(10), 0));

  // Prepending adjacent range [128s, 130s) merges into [130s, 132s) via
  // MergeWithNextRangeIfNecessary; merged [128s, 132s) stays valid & protected.
  const size_t base_bytes = stream_->GetMemoryUsage();
  NewCodedFrameGroupAppend(1300, 20, payload);  // preload [130s, 132s)
  EXPECT_TRUE(cobalt_stream_->HasAheadPreloadRangeForTesting());
  NewCodedFrameGroupAppend(1280, 20, payload);  // merges to [128s, 132s)
  EXPECT_TRUE(cobalt_stream_->HasAheadPreloadRangeForTesting());
  const size_t preload_bytes = stream_->GetMemoryUsage() - base_bytes;
  NewCodedFrameGroupAppend(200, 10, payload);  // moves append to [0, 21s)
  EXPECT_TRUE(GarbageCollect(base::Seconds(10), 0));
  EXPECT_TRUE(cobalt_stream_->HasAheadPreloadRangeForTesting());
  CheckExpectedRangesByTimestamp("{ [0,21000) [128000,132000) }");

  // Stock hard-cap reverse FreeBuffers pops [128s, 132s) from ranges_.back()
  // cleanly without leaving a dangling preload pointer.
  Seek(0);  // Anchor read position at 0s so front GC frees 0 bytes.
  EXPECT_TRUE(cobalt_stream_->HasAheadPreloadRangeForTesting());
  const size_t total_bytes = stream_->GetMemoryUsage();
  stream_->set_memory_limit(total_bytes);
  EXPECT_TRUE(
      GarbageCollect(base::Seconds(0), static_cast<int>(preload_bytes)));
  EXPECT_FALSE(cobalt_stream_->HasAheadPreloadRangeForTesting());
  CheckExpectedRangesByTimestamp("{ [0,21000) }");
  EXPECT_TRUE(GarbageCollect(base::Seconds(0), 0));

  // Merging selected_range_ forward into ahead_preload_range_ clears the
  // preload pointer before deleting the absorbed range.
  stream_->set_memory_limit(200 * 1024 * 1024);
  NewCodedFrameGroupAppend(310, 20, payload);  // [31s, 33s): 31s > 30s ahead
  EXPECT_TRUE(cobalt_stream_->HasAheadPreloadRangeForTesting());
  NewCodedFrameGroupAppend(210, 100, payload);  // bridges [0,31s) + [31s,33s)
  EXPECT_FALSE(cobalt_stream_->HasAheadPreloadRangeForTesting());
  CheckExpectedRangesByTimestamp("{ [0,33000) }");
  EXPECT_TRUE(GarbageCollect(base::Seconds(0), 0));

  // Seeking into/selecting the preload clears ahead_preload_range_.
  NewCodedFrameGroupAppend(1300, 20, payload);  // preload [130s, 132s)
  EXPECT_TRUE(cobalt_stream_->HasAheadPreloadRangeForTesting());
  Seek(1300);
  EXPECT_FALSE(cobalt_stream_->HasAheadPreloadRangeForTesting());

  // Leave a live preload range at destruction time to verify member teardown
  // order destroys ahead_preload_range_ before ranges_.
  ResetStream(video_config_);
  SetStreamInfo(10, 1);
  stream_->set_memory_limit(200 * 1024 * 1024);
  NewCodedFrameGroupAppend(0, 100, payload);
  Seek(0);
  NewCodedFrameGroupAppend(1300, 20, payload);
  EXPECT_TRUE(cobalt_stream_->HasAheadPreloadRangeForTesting());
  CheckExpectedRangesByTimestamp("{ [0,10000) [130000,132000) }");
}

TEST_F(CobaltMseEvictionTest, ChunkDemuxerStreamBranchesOnCobaltMseEviction) {
  SetStreamInfo(10, 1);  // 100ms frames, 1s GOPs.
  const std::vector<uint8_t> payload(128 * 1024, 0x77);
  const auto run_video_stream = [&]() {
    ChunkDemuxerStream demuxer_stream(DemuxerStream::VIDEO,
                                      MediaTrack::Id("1"));
    EXPECT_TRUE(
        demuxer_stream.UpdateVideoConfig(video_config_, false, &media_log_));
    demuxer_stream.SetStreamMemoryLimit(200 * 1024 * 1024);
    demuxer_stream.OnStartOfCodedFrameGroup(DecodeTimestamp(),
                                            base::TimeDelta());
    EXPECT_TRUE(demuxer_stream.Append(
        CreateBuffers(0, 150, payload, DemuxerStream::VIDEO)));
    demuxer_stream.OnStartOfCodedFrameGroup(
        DecodeTimestamp::FromPresentationTime(base::Seconds(40)),
        base::Seconds(40));
    EXPECT_TRUE(demuxer_stream.Append(
        CreateBuffers(400, 50, payload, DemuxerStream::VIDEO)));
    demuxer_stream.Seek(base::TimeDelta());
    EXPECT_TRUE(demuxer_stream.EvictCodedFrames(base::TimeDelta(), 0));
    return RangesToTimestampString(
        demuxer_stream.GetBufferedRanges(base::Seconds(100)));
  };

  // Feature off -> stock SourceBufferStream (no proactive reach eviction).
  {
    base::test::ScopedFeatureList scoped_feature_list;
    scoped_feature_list.InitAndDisableFeature(kCobaltMseEviction);
    EXPECT_EQ("{ [0,15000) [40000,45000) }", run_video_stream());
  }

  // Feature on -> CobaltSourceBufferStream (evicts unreachable [40s, 45s)).
  {
    base::test::ScopedFeatureList scoped_feature_list;
    scoped_feature_list.InitAndEnableFeatureWithParameters(
        kCobaltMseEviction, {{"CobaltMseEviction_back_ms", "-1"},
                             {"CobaltMseEviction_back_budget_mb", "0"},
                             {"CobaltMseEviction_reach_ms", "10000"}});
    EXPECT_EQ("{ [0,15000) }", run_video_stream());

    // Audio streams always construct stock SourceBufferStream.
    AudioDecoderConfig audio_cfg;
    audio_cfg.Initialize(AudioCodec::kVorbis, kSampleFormatPlanarF32,
                         CHANNEL_LAYOUT_STEREO, kSampleRate, EmptyExtraData(),
                         EncryptionScheme::kUnencrypted, base::TimeDelta(), 0);
    ChunkDemuxerStream audio_stream(DemuxerStream::AUDIO, MediaTrack::Id("2"));
    EXPECT_TRUE(audio_stream.UpdateAudioConfig(audio_cfg, false, &media_log_));
    audio_stream.SetStreamMemoryLimit(200 * 1024 * 1024);
    SetStreamInfo(10, 10);
    audio_stream.OnStartOfCodedFrameGroup(DecodeTimestamp(), base::TimeDelta());
    EXPECT_TRUE(audio_stream.Append(
        CreateBuffers(0, 150, payload, DemuxerStream::AUDIO)));
    audio_stream.OnStartOfCodedFrameGroup(
        DecodeTimestamp::FromPresentationTime(base::Seconds(40)),
        base::Seconds(40));
    EXPECT_TRUE(audio_stream.Append(
        CreateBuffers(400, 50, payload, DemuxerStream::AUDIO)));
    audio_stream.Seek(base::TimeDelta());
    EXPECT_TRUE(audio_stream.EvictCodedFrames(base::TimeDelta(), 0));
    EXPECT_EQ("{ [0,15000) [40000,45000) }",
              RangesToTimestampString(
                  audio_stream.GetBufferedRanges(base::Seconds(100))));
  }
}

}  // namespace media
