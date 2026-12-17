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

#include <cstdint>

#include "base/test/metrics/histogram_tester.h"
#include "media/base/audio_decoder_config.h"
#include "media/base/demuxer.h"
#include "media/base/demuxer_memory_limit.h"
#include "media/base/media_util.h"
#include "media/base/starboard/sbmedia_histograms.h"
#include "media/base/starboard/sbmedia_interface.h"
#include "starboard/media.h"
#include "testing/gmock/include/gmock/gmock.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace media {
namespace {

using ::testing::_;
using ::testing::Return;

class MockSbMediaInterface : public SbMediaInterface {
 public:
  MockSbMediaInterface() = default;
  ~MockSbMediaInterface() override = default;

  MOCK_METHOD(SbMediaSupportType,
              CanPlayMimeAndKeySystem,
              (const char* mime, const char* key_system),
              (const, override));
  MOCK_METHOD(bool,
              CanChangeType,
              (const char* current_mime, const char* new_mime),
              (const, override));
  MOCK_METHOD(int, GetAudioOutputCount, (), (const, override));
  MOCK_METHOD(bool,
              GetAudioConfiguration,
              (int output_index, SbMediaAudioConfiguration* out_configuration),
              (const, override));
  MOCK_METHOD(int, GetBufferAllocationUnit, (), (const, override));
  MOCK_METHOD(int, GetAudioBufferBudget, (), (const, override));
  MOCK_METHOD(int64_t,
              GetBufferGarbageCollectionDurationThreshold,
              (),
              (const, override));
  MOCK_METHOD(int, GetInitialBufferCapacity, (), (const, override));
  MOCK_METHOD(bool, IsBufferPoolAllocateOnDemand, (), (const, override));
  MOCK_METHOD(int,
              GetVideoBufferBudget,
              (SbMediaVideoCodec codec,
               int resolution_width,
               int resolution_height,
               int bits_per_pixel),
              (const, override));
};

AudioDecoderConfig MakeTestAudioConfig() {
  return AudioDecoderConfig(AudioCodec::kAAC, SampleFormat::kSampleFormatS16,
                            ChannelLayout::CHANNEL_LAYOUT_STEREO, 48000,
                            EmptyExtraData(), EncryptionScheme::kUnencrypted);
}

class DemuxerMemoryLimitStarboardTest : public ::testing::Test {
 protected:
  void SetUp() override { SetSbMediaInterfaceForTesting(&mock_interface_); }

  void TearDown() override { SetSbMediaInterfaceForTesting(nullptr); }

  MockSbMediaInterface mock_interface_;
};

TEST_F(DemuxerMemoryLimitStarboardTest, AudioBufferBudgetMetricRecordsZero) {
  EXPECT_CALL(mock_interface_, GetAudioBufferBudget()).WillOnce(Return(0));
  const AudioDecoderConfig audio_config = MakeTestAudioConfig();

  base::HistogramTester histogram_tester;
  EXPECT_EQ(GetDemuxerStreamAudioMemoryLimit(&audio_config), 0u);
  histogram_tester.ExpectUniqueSample(kAudioBufferBudgetHistogram,
                                      /*sample=*/0,
                                      /*expected_bucket_count=*/1);
}

TEST_F(DemuxerMemoryLimitStarboardTest,
       AudioBufferBudgetMetricRecordsNegativeAsZero) {
  EXPECT_CALL(mock_interface_, GetAudioBufferBudget()).WillOnce(Return(-1));
  const AudioDecoderConfig audio_config = MakeTestAudioConfig();

  base::HistogramTester histogram_tester;
  EXPECT_EQ(GetDemuxerStreamAudioMemoryLimit(&audio_config),
            static_cast<size_t>(-1));
  histogram_tester.ExpectUniqueSample(kAudioBufferBudgetHistogram,
                                      /*sample=*/0,
                                      /*expected_bucket_count=*/1);
}

TEST_F(DemuxerMemoryLimitStarboardTest,
       AudioBufferBudgetMetricClampsSubMiBToOneMiB) {
  constexpr int kBudgetBytes = 512 * 1024;
  EXPECT_CALL(mock_interface_, GetAudioBufferBudget())
      .WillOnce(Return(kBudgetBytes));
  const AudioDecoderConfig audio_config = MakeTestAudioConfig();

  base::HistogramTester histogram_tester;
  EXPECT_EQ(GetDemuxerStreamAudioMemoryLimit(&audio_config),
            static_cast<size_t>(kBudgetBytes));
  histogram_tester.ExpectUniqueSample(kAudioBufferBudgetHistogram,
                                      /*sample=*/1,
                                      /*expected_bucket_count=*/1);
}

TEST_F(DemuxerMemoryLimitStarboardTest, AudioBufferBudgetMetricRecordsOneMiB) {
  constexpr int kBudgetBytes = 1 * 1024 * 1024;
  EXPECT_CALL(mock_interface_, GetAudioBufferBudget())
      .WillOnce(Return(kBudgetBytes));
  const AudioDecoderConfig audio_config = MakeTestAudioConfig();

  base::HistogramTester histogram_tester;
  EXPECT_EQ(GetDemuxerStreamAudioMemoryLimit(&audio_config),
            static_cast<size_t>(kBudgetBytes));
  histogram_tester.ExpectUniqueSample(kAudioBufferBudgetHistogram,
                                      /*sample=*/1,
                                      /*expected_bucket_count=*/1);
}

TEST_F(DemuxerMemoryLimitStarboardTest, AudioBufferBudgetMetricRecordsFiveMiB) {
  constexpr int kBudgetBytes = 5 * 1024 * 1024;
  EXPECT_CALL(mock_interface_, GetAudioBufferBudget())
      .WillOnce(Return(kBudgetBytes));
  const AudioDecoderConfig audio_config = MakeTestAudioConfig();

  base::HistogramTester histogram_tester;
  EXPECT_EQ(GetDemuxerStreamAudioMemoryLimit(&audio_config),
            static_cast<size_t>(kBudgetBytes));
  histogram_tester.ExpectUniqueSample(kAudioBufferBudgetHistogram,
                                      /*sample=*/5,
                                      /*expected_bucket_count=*/1);
}

TEST_F(DemuxerMemoryLimitStarboardTest,
       AudioBufferBudgetMetricTruncatesNonExactMiB) {
  constexpr int kBudgetBytes = 5 * 1024 * 1024 + 512 * 1024;
  EXPECT_CALL(mock_interface_, GetAudioBufferBudget())
      .WillOnce(Return(kBudgetBytes));
  const AudioDecoderConfig audio_config = MakeTestAudioConfig();

  base::HistogramTester histogram_tester;
  EXPECT_EQ(GetDemuxerStreamAudioMemoryLimit(&audio_config),
            static_cast<size_t>(kBudgetBytes));
  histogram_tester.ExpectUniqueSample(kAudioBufferBudgetHistogram,
                                      /*sample=*/5,
                                      /*expected_bucket_count=*/1);
}

TEST_F(DemuxerMemoryLimitStarboardTest,
       AudioBufferBudgetMetricRecordsLargeBudget) {
  constexpr int kBudgetBytes = 32 * 1024 * 1024;
  EXPECT_CALL(mock_interface_, GetAudioBufferBudget())
      .WillOnce(Return(kBudgetBytes));
  const AudioDecoderConfig audio_config = MakeTestAudioConfig();

  base::HistogramTester histogram_tester;
  EXPECT_EQ(GetDemuxerStreamAudioMemoryLimit(&audio_config),
            static_cast<size_t>(kBudgetBytes));
  histogram_tester.ExpectUniqueSample(kAudioBufferBudgetHistogram,
                                      /*sample=*/32,
                                      /*expected_bucket_count=*/1);
}

TEST_F(DemuxerMemoryLimitStarboardTest,
       AudioBufferBudgetMetricSkipsNullAudioConfig) {
  constexpr int kBudgetBytes = 5 * 1024 * 1024;
  EXPECT_CALL(mock_interface_, GetAudioBufferBudget())
      .WillOnce(Return(kBudgetBytes));

  base::HistogramTester histogram_tester;
  EXPECT_EQ(GetDemuxerStreamAudioMemoryLimit(nullptr),
            static_cast<size_t>(kBudgetBytes));
  histogram_tester.ExpectTotalCount(kAudioBufferBudgetHistogram, 0);
}

TEST_F(DemuxerMemoryLimitStarboardTest,
       AudioBufferBudgetMetricSkipsGetDemuxerMemoryLimit) {
  constexpr int kAudioBudgetBytes = 5 * 1024 * 1024;
  constexpr int kVideoBudgetBytes = 30 * 1024 * 1024;
  EXPECT_CALL(mock_interface_, GetAudioBufferBudget())
      .WillOnce(Return(kAudioBudgetBytes));
  EXPECT_CALL(mock_interface_, GetVideoBufferBudget(_, _, _, _))
      .WillOnce(Return(kVideoBudgetBytes));

  base::HistogramTester histogram_tester;
  EXPECT_EQ(GetDemuxerMemoryLimit(DemuxerType::kChunkDemuxer),
            static_cast<size_t>(kAudioBudgetBytes + kVideoBudgetBytes));
  histogram_tester.ExpectTotalCount(kAudioBufferBudgetHistogram, 0);
}

}  // namespace
}  // namespace media
