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

#include "media/starboard/decoder_buffer_memory_info.h"

#include <cstdint>

#include "base/test/metrics/histogram_tester.h"
#include "media/base/starboard/sbmedia_histograms.h"
#include "media/base/starboard/sbmedia_interface.h"
#include "media/base/video_codecs.h"
#include "starboard/media.h"
#include "testing/gmock/include/gmock/gmock.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "ui/gfx/geometry/size.h"

namespace media {
namespace {

using ::testing::Return;

constexpr int kBytesPerMiB = 1024 * 1024;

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

class DecoderBufferMemoryInfoTest : public ::testing::Test {
 protected:
  void SetUp() override { SetSbMediaInterfaceForTesting(&mock_interface_); }

  void TearDown() override { SetSbMediaInterfaceForTesting(nullptr); }

  MockSbMediaInterface mock_interface_;
};

TEST_F(DecoderBufferMemoryInfoTest, VideoBufferBudgetRecords1080pTier) {
  EXPECT_CALL(mock_interface_,
              GetVideoBufferBudget(kSbMediaVideoCodecH264, 1920, 1080, 8))
      .WillOnce(Return(30 * kBytesPerMiB));

  base::HistogramTester histogram_tester;
  EXPECT_EQ(
      GetVideoDecoderBufferLimitBytes(VideoCodec::kH264, gfx::Size(1920, 1080),
                                      /*bits_per_pixel=*/8),
      30 * kBytesPerMiB);
  histogram_tester.ExpectUniqueSample(kVideoBufferBudget1080pHistogram,
                                      /*sample=*/30,
                                      /*expected_bucket_count=*/1);
  histogram_tester.ExpectTotalCount(kVideoBufferBudget4kSdrHistogram, 0);
  histogram_tester.ExpectTotalCount(kVideoBufferBudget4kHdrHistogram, 0);
  histogram_tester.ExpectTotalCount(kVideoBufferBudgetAbove4kHistogram, 0);
}

TEST_F(DecoderBufferMemoryInfoTest,
       VideoBufferBudgetRecordsUnspecifiedResolutionIn1080pTier) {
  EXPECT_CALL(mock_interface_,
              GetVideoBufferBudget(kSbMediaVideoCodecH264, 0, 2160, 8))
      .WillOnce(Return(30 * kBytesPerMiB));
  EXPECT_CALL(mock_interface_,
              GetVideoBufferBudget(kSbMediaVideoCodecH264, 3840, 0, 10))
      .WillOnce(Return(30 * kBytesPerMiB));

  base::HistogramTester histogram_tester;
  EXPECT_EQ(
      GetVideoDecoderBufferLimitBytes(VideoCodec::kH264, gfx::Size(0, 2160),
                                      /*bits_per_pixel=*/8),
      30 * kBytesPerMiB);
  EXPECT_EQ(
      GetVideoDecoderBufferLimitBytes(VideoCodec::kH264, gfx::Size(3840, 0),
                                      /*bits_per_pixel=*/10),
      30 * kBytesPerMiB);
  histogram_tester.ExpectUniqueSample(kVideoBufferBudget1080pHistogram,
                                      /*sample=*/30,
                                      /*expected_bucket_count=*/2);
  histogram_tester.ExpectTotalCount(kVideoBufferBudget4kSdrHistogram, 0);
  histogram_tester.ExpectTotalCount(kVideoBufferBudget4kHdrHistogram, 0);
  histogram_tester.ExpectTotalCount(kVideoBufferBudgetAbove4kHistogram, 0);
}

TEST_F(DecoderBufferMemoryInfoTest, VideoBufferBudgetRecords4kSdrTier) {
  EXPECT_CALL(mock_interface_,
              GetVideoBufferBudget(kSbMediaVideoCodecVp9, 3840, 2160, 8))
      .WillOnce(Return(100 * kBytesPerMiB));
  EXPECT_CALL(mock_interface_,
              GetVideoBufferBudget(kSbMediaVideoCodecVp9, 2560, 1440, 8))
      .WillOnce(Return(100 * kBytesPerMiB));

  base::HistogramTester histogram_tester;
  EXPECT_EQ(
      GetVideoDecoderBufferLimitBytes(VideoCodec::kVP9, gfx::Size(3840, 2160),
                                      /*bits_per_pixel=*/8),
      100 * kBytesPerMiB);
  EXPECT_EQ(
      GetVideoDecoderBufferLimitBytes(VideoCodec::kVP9, gfx::Size(2560, 1440),
                                      /*bits_per_pixel=*/8),
      100 * kBytesPerMiB);
  histogram_tester.ExpectUniqueSample(kVideoBufferBudget4kSdrHistogram,
                                      /*sample=*/100,
                                      /*expected_bucket_count=*/2);
  histogram_tester.ExpectTotalCount(kVideoBufferBudget1080pHistogram, 0);
  histogram_tester.ExpectTotalCount(kVideoBufferBudget4kHdrHistogram, 0);
  histogram_tester.ExpectTotalCount(kVideoBufferBudgetAbove4kHistogram, 0);
}

TEST_F(DecoderBufferMemoryInfoTest, VideoBufferBudgetRecords4kHdrTier) {
  EXPECT_CALL(mock_interface_,
              GetVideoBufferBudget(kSbMediaVideoCodecAv1, 3840, 2160, 10))
      .WillOnce(Return(160 * kBytesPerMiB));

  base::HistogramTester histogram_tester;
  EXPECT_EQ(
      GetVideoDecoderBufferLimitBytes(VideoCodec::kAV1, gfx::Size(3840, 2160),
                                      /*bits_per_pixel=*/10),
      160 * kBytesPerMiB);
  histogram_tester.ExpectUniqueSample(kVideoBufferBudget4kHdrHistogram,
                                      /*sample=*/160,
                                      /*expected_bucket_count=*/1);
  histogram_tester.ExpectTotalCount(kVideoBufferBudget1080pHistogram, 0);
  histogram_tester.ExpectTotalCount(kVideoBufferBudget4kSdrHistogram, 0);
  histogram_tester.ExpectTotalCount(kVideoBufferBudgetAbove4kHistogram, 0);
}

TEST_F(DecoderBufferMemoryInfoTest, VideoBufferBudgetRecordsAbove4kTier) {
  EXPECT_CALL(mock_interface_,
              GetVideoBufferBudget(kSbMediaVideoCodecAv1, 7680, 4320, 10))
      .WillOnce(Return(200 * kBytesPerMiB));

  base::HistogramTester histogram_tester;
  EXPECT_EQ(
      GetVideoDecoderBufferLimitBytes(VideoCodec::kAV1, gfx::Size(7680, 4320),
                                      /*bits_per_pixel=*/10),
      200 * kBytesPerMiB);
  histogram_tester.ExpectUniqueSample(kVideoBufferBudgetAbove4kHistogram,
                                      /*sample=*/200,
                                      /*expected_bucket_count=*/1);
  histogram_tester.ExpectTotalCount(kVideoBufferBudget1080pHistogram, 0);
  histogram_tester.ExpectTotalCount(kVideoBufferBudget4kSdrHistogram, 0);
  histogram_tester.ExpectTotalCount(kVideoBufferBudget4kHdrHistogram, 0);
}

TEST_F(DecoderBufferMemoryInfoTest, VideoBufferBudgetRecordsZero) {
  EXPECT_CALL(mock_interface_,
              GetVideoBufferBudget(kSbMediaVideoCodecH264, 1920, 1080, 8))
      .WillOnce(Return(0));

  base::HistogramTester histogram_tester;
  EXPECT_EQ(
      GetVideoDecoderBufferLimitBytes(VideoCodec::kH264, gfx::Size(1920, 1080),
                                      /*bits_per_pixel=*/8),
      0);
  histogram_tester.ExpectUniqueSample(kVideoBufferBudget1080pHistogram,
                                      /*sample=*/0,
                                      /*expected_bucket_count=*/1);
}

TEST_F(DecoderBufferMemoryInfoTest, VideoBufferBudgetClampsSubMiBToOneMiB) {
  EXPECT_CALL(mock_interface_,
              GetVideoBufferBudget(kSbMediaVideoCodecH264, 1920, 1080, 8))
      .WillOnce(Return(512 * 1024));

  base::HistogramTester histogram_tester;
  EXPECT_EQ(
      GetVideoDecoderBufferLimitBytes(VideoCodec::kH264, gfx::Size(1920, 1080),
                                      /*bits_per_pixel=*/8),
      512 * 1024);
  histogram_tester.ExpectUniqueSample(kVideoBufferBudget1080pHistogram,
                                      /*sample=*/1,
                                      /*expected_bucket_count=*/1);
}

TEST_F(DecoderBufferMemoryInfoTest, VideoBufferBudgetRecordsCappedBudget) {
  EXPECT_CALL(mock_interface_,
              GetVideoBufferBudget(kSbMediaVideoCodecVp9, 3840, 2160, 10))
      .WillOnce(Return(64 * kBytesPerMiB));

  base::HistogramTester histogram_tester;
  EXPECT_EQ(
      GetVideoDecoderBufferLimitBytes(VideoCodec::kVP9, gfx::Size(3840, 2160),
                                      /*bits_per_pixel=*/10),
      64 * kBytesPerMiB);
  histogram_tester.ExpectUniqueSample(kVideoBufferBudget4kHdrHistogram,
                                      /*sample=*/64,
                                      /*expected_bucket_count=*/1);
}

TEST_F(DecoderBufferMemoryInfoTest, VideoBufferBudgetRecordsPortraitIn4kSdr) {
  EXPECT_CALL(mock_interface_,
              GetVideoBufferBudget(kSbMediaVideoCodecH264, 1080, 1920, 8))
      .WillOnce(Return(100 * kBytesPerMiB));

  base::HistogramTester histogram_tester;
  EXPECT_EQ(
      GetVideoDecoderBufferLimitBytes(VideoCodec::kH264, gfx::Size(1080, 1920),
                                      /*bits_per_pixel=*/8),
      100 * kBytesPerMiB);
  histogram_tester.ExpectUniqueSample(kVideoBufferBudget4kSdrHistogram,
                                      /*sample=*/100,
                                      /*expected_bucket_count=*/1);
  histogram_tester.ExpectTotalCount(kVideoBufferBudget1080pHistogram, 0);
  histogram_tester.ExpectTotalCount(kVideoBufferBudget4kHdrHistogram, 0);
  histogram_tester.ExpectTotalCount(kVideoBufferBudgetAbove4kHistogram, 0);
}

TEST_F(DecoderBufferMemoryInfoTest,
       VideoBufferBudgetRecordsJustOver4kBoundaryInAbove4k) {
  EXPECT_CALL(mock_interface_,
              GetVideoBufferBudget(kSbMediaVideoCodecVp9, 3841, 2160, 8))
      .WillOnce(Return(200 * kBytesPerMiB));

  base::HistogramTester histogram_tester;
  EXPECT_EQ(
      GetVideoDecoderBufferLimitBytes(VideoCodec::kVP9, gfx::Size(3841, 2160),
                                      /*bits_per_pixel=*/8),
      200 * kBytesPerMiB);
  histogram_tester.ExpectUniqueSample(kVideoBufferBudgetAbove4kHistogram,
                                      /*sample=*/200,
                                      /*expected_bucket_count=*/1);
  histogram_tester.ExpectTotalCount(kVideoBufferBudget1080pHistogram, 0);
  histogram_tester.ExpectTotalCount(kVideoBufferBudget4kSdrHistogram, 0);
  histogram_tester.ExpectTotalCount(kVideoBufferBudget4kHdrHistogram, 0);
}

}  // namespace
}  // namespace media
