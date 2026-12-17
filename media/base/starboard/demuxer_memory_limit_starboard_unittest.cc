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

#include <cstddef>

#include "base/test/metrics/histogram_tester.h"
#include "base/test/scoped_feature_list.h"
#include "media/base/audio_decoder_config.h"
#include "media/base/demuxer.h"
#include "media/base/demuxer_memory_limit.h"
#include "media/base/media_switches.h"
#include "media/base/media_util.h"
#include "media/base/starboard/mock_sbmedia.h"
#include "media/base/starboard/sbmedia_histograms.h"
#include "media/base/starboard/sbmedia_interface.h"
#include "media/base/video_codecs.h"
#include "media/base/video_color_space.h"
#include "media/base/video_decoder_config.h"
#include "starboard/media.h"
#include "testing/gmock/include/gmock/gmock.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "ui/gfx/color_space.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/geometry/size.h"

namespace media {
namespace {

using ::testing::_;
using ::testing::Return;

AudioDecoderConfig MakeTestAudioConfig() {
  return AudioDecoderConfig(AudioCodec::kAAC, SampleFormat::kSampleFormatS16,
                            ChannelLayout::CHANNEL_LAYOUT_STEREO, 48'000,
                            EmptyExtraData(), EncryptionScheme::kUnencrypted);
}

VideoDecoderConfig MakeTestVideoConfig(
    VideoCodec codec,
    VideoCodecProfile profile,
    const gfx::Size& resolution,
    const VideoColorSpace& color_space = VideoColorSpace()) {
  return VideoDecoderConfig(
      codec, profile, VideoDecoderConfig::AlphaMode::kIsOpaque, color_space,
      kNoTransformation, resolution, gfx::Rect(resolution), resolution,
      EmptyExtraData(), EncryptionScheme::kUnencrypted);
}

class DemuxerMemoryLimitStarboardTest : public ::testing::Test {
 protected:
  void SetUp() override { SetSbMediaInterfaceForTesting(&mock_interface_); }

  void TearDown() override { SetSbMediaInterfaceForTesting(nullptr); }

  MockSbMedia mock_interface_;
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

TEST_F(DemuxerMemoryLimitStarboardTest, VideoBufferBudgetRecords1080pTier) {
  constexpr int kBudgetBytes = 30 * 1024 * 1024;
  EXPECT_CALL(mock_interface_,
              GetVideoBufferBudget(kSbMediaVideoCodecH264, 1920, 1080, 8))
      .WillOnce(Return(kBudgetBytes));
  const VideoDecoderConfig video_config = MakeTestVideoConfig(
      VideoCodec::kH264, H264PROFILE_MAIN, gfx::Size(1920, 1080));

  base::HistogramTester histogram_tester;
  EXPECT_EQ(GetDemuxerStreamVideoMemoryLimit(DemuxerType::kChunkDemuxer,
                                             &video_config),
            static_cast<size_t>(kBudgetBytes));
  histogram_tester.ExpectUniqueSample(kVideoBufferBudget1080pHistogram,
                                      /*sample=*/30,
                                      /*expected_bucket_count=*/1);
  histogram_tester.ExpectTotalCount(kVideoBufferBudget4kSdrHistogram, 0);
  histogram_tester.ExpectTotalCount(kVideoBufferBudget4kHdrHistogram, 0);
  histogram_tester.ExpectTotalCount(kVideoBufferBudgetAbove4kHistogram, 0);
}

TEST_F(DemuxerMemoryLimitStarboardTest,
       VideoBufferBudgetRecordsUnspecifiedResolutionIn1080pTier) {
  constexpr int kBudgetBytes = 30 * 1024 * 1024;
  EXPECT_CALL(mock_interface_,
              GetVideoBufferBudget(kSbMediaVideoCodecH264, 0, 2160, 8))
      .WillOnce(Return(kBudgetBytes));
  EXPECT_CALL(mock_interface_,
              GetVideoBufferBudget(kSbMediaVideoCodecVp9, 3840, 0, 10))
      .WillOnce(Return(kBudgetBytes));
  const VideoDecoderConfig zero_width = MakeTestVideoConfig(
      VideoCodec::kH264, H264PROFILE_MAIN, gfx::Size(0, 2160));
  const VideoDecoderConfig zero_height = MakeTestVideoConfig(
      VideoCodec::kVP9, VP9PROFILE_PROFILE2, gfx::Size(3840, 0));

  base::HistogramTester histogram_tester;
  EXPECT_EQ(
      GetDemuxerStreamVideoMemoryLimit(DemuxerType::kChunkDemuxer, &zero_width),
      static_cast<size_t>(kBudgetBytes));
  EXPECT_EQ(GetDemuxerStreamVideoMemoryLimit(DemuxerType::kChunkDemuxer,
                                             &zero_height),
            static_cast<size_t>(kBudgetBytes));
  histogram_tester.ExpectUniqueSample(kVideoBufferBudget1080pHistogram,
                                      /*sample=*/30,
                                      /*expected_bucket_count=*/2);
  histogram_tester.ExpectTotalCount(kVideoBufferBudget4kSdrHistogram, 0);
  histogram_tester.ExpectTotalCount(kVideoBufferBudget4kHdrHistogram, 0);
  histogram_tester.ExpectTotalCount(kVideoBufferBudgetAbove4kHistogram, 0);
}

TEST_F(DemuxerMemoryLimitStarboardTest, VideoBufferBudgetRecords4kSdrTier) {
  constexpr int kBudgetBytes = 100 * 1024 * 1024;
  EXPECT_CALL(mock_interface_,
              GetVideoBufferBudget(kSbMediaVideoCodecVp9, 3840, 2160, 8))
      .WillOnce(Return(kBudgetBytes));
  EXPECT_CALL(mock_interface_,
              GetVideoBufferBudget(kSbMediaVideoCodecVp9, 2560, 1440, 8))
      .WillOnce(Return(kBudgetBytes));
  const VideoDecoderConfig uhd = MakeTestVideoConfig(
      VideoCodec::kVP9, VP9PROFILE_PROFILE0, gfx::Size(3840, 2160));
  const VideoDecoderConfig qhd = MakeTestVideoConfig(
      VideoCodec::kVP9, VP9PROFILE_PROFILE0, gfx::Size(2560, 1440));

  base::HistogramTester histogram_tester;
  EXPECT_EQ(GetDemuxerStreamVideoMemoryLimit(DemuxerType::kChunkDemuxer, &uhd),
            static_cast<size_t>(kBudgetBytes));
  EXPECT_EQ(GetDemuxerStreamVideoMemoryLimit(DemuxerType::kChunkDemuxer, &qhd),
            static_cast<size_t>(kBudgetBytes));
  histogram_tester.ExpectUniqueSample(kVideoBufferBudget4kSdrHistogram,
                                      /*sample=*/100,
                                      /*expected_bucket_count=*/2);
  histogram_tester.ExpectTotalCount(kVideoBufferBudget1080pHistogram, 0);
  histogram_tester.ExpectTotalCount(kVideoBufferBudget4kHdrHistogram, 0);
  histogram_tester.ExpectTotalCount(kVideoBufferBudgetAbove4kHistogram, 0);
}

TEST_F(DemuxerMemoryLimitStarboardTest,
       VideoBufferBudgetRecordsPreOverrideBudgetWithFinchOverride) {
  constexpr int kStarboardBudgetBytes = 100 * 1024 * 1024;
  constexpr size_t kFinchOverrideBytes = 60 * 1024 * 1024;
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndEnableFeatureWithParameters(
      kCobaltVideoBufferBudget4kSdr,
      {{kCobaltVideoBufferBudget4kSdrMB.name, "60"}});
  EXPECT_CALL(mock_interface_,
              GetVideoBufferBudget(kSbMediaVideoCodecVp9, 3840, 2160, 8))
      .WillOnce(Return(kStarboardBudgetBytes));
  const VideoDecoderConfig video_config = MakeTestVideoConfig(
      VideoCodec::kVP9, VP9PROFILE_PROFILE0, gfx::Size(3840, 2160));

  base::HistogramTester histogram_tester;
  EXPECT_EQ(GetDemuxerStreamVideoMemoryLimit(DemuxerType::kChunkDemuxer,
                                             &video_config),
            kFinchOverrideBytes);
  histogram_tester.ExpectUniqueSample(kVideoBufferBudget4kSdrHistogram,
                                      /*sample=*/100,
                                      /*expected_bucket_count=*/1);
  histogram_tester.ExpectTotalCount(kVideoBufferBudget1080pHistogram, 0);
  histogram_tester.ExpectTotalCount(kVideoBufferBudget4kHdrHistogram, 0);
  histogram_tester.ExpectTotalCount(kVideoBufferBudgetAbove4kHistogram, 0);
}

TEST_F(DemuxerMemoryLimitStarboardTest, VideoBufferBudgetRecords4kHdrTier) {
  constexpr int kBudgetBytes = 160 * 1024 * 1024;
  EXPECT_CALL(mock_interface_,
              GetVideoBufferBudget(kSbMediaVideoCodecAv1, 3840, 2160, 10))
      .WillOnce(Return(kBudgetBytes));
  const VideoColorSpace hdr_color_space(VideoColorSpace::PrimaryID::BT2020,
                                        VideoColorSpace::TransferID::BT2020_10,
                                        VideoColorSpace::MatrixID::BT2020_NCL,
                                        gfx::ColorSpace::RangeID::LIMITED);
  const VideoDecoderConfig video_config =
      MakeTestVideoConfig(VideoCodec::kAV1, AV1PROFILE_PROFILE_MAIN,
                          gfx::Size(3840, 2160), hdr_color_space);

  base::HistogramTester histogram_tester;
  EXPECT_EQ(GetDemuxerStreamVideoMemoryLimit(DemuxerType::kChunkDemuxer,
                                             &video_config),
            static_cast<size_t>(kBudgetBytes));
  histogram_tester.ExpectUniqueSample(kVideoBufferBudget4kHdrHistogram,
                                      /*sample=*/160,
                                      /*expected_bucket_count=*/1);
  histogram_tester.ExpectTotalCount(kVideoBufferBudget1080pHistogram, 0);
  histogram_tester.ExpectTotalCount(kVideoBufferBudget4kSdrHistogram, 0);
  histogram_tester.ExpectTotalCount(kVideoBufferBudgetAbove4kHistogram, 0);
}

TEST_F(DemuxerMemoryLimitStarboardTest, VideoBufferBudgetRecordsAbove4kTier) {
  constexpr int kBudgetBytes = 200 * 1024 * 1024;
  EXPECT_CALL(mock_interface_,
              GetVideoBufferBudget(kSbMediaVideoCodecAv1, 7680, 4320, 10))
      .WillOnce(Return(kBudgetBytes));
  const VideoColorSpace hdr_color_space(VideoColorSpace::PrimaryID::BT2020,
                                        VideoColorSpace::TransferID::BT2020_10,
                                        VideoColorSpace::MatrixID::BT2020_NCL,
                                        gfx::ColorSpace::RangeID::LIMITED);
  const VideoDecoderConfig video_config =
      MakeTestVideoConfig(VideoCodec::kAV1, AV1PROFILE_PROFILE_MAIN,
                          gfx::Size(7680, 4320), hdr_color_space);

  base::HistogramTester histogram_tester;
  EXPECT_EQ(GetDemuxerStreamVideoMemoryLimit(DemuxerType::kChunkDemuxer,
                                             &video_config),
            static_cast<size_t>(kBudgetBytes));
  histogram_tester.ExpectUniqueSample(kVideoBufferBudgetAbove4kHistogram,
                                      /*sample=*/200,
                                      /*expected_bucket_count=*/1);
  histogram_tester.ExpectTotalCount(kVideoBufferBudget1080pHistogram, 0);
  histogram_tester.ExpectTotalCount(kVideoBufferBudget4kSdrHistogram, 0);
  histogram_tester.ExpectTotalCount(kVideoBufferBudget4kHdrHistogram, 0);
}

TEST_F(DemuxerMemoryLimitStarboardTest, VideoBufferBudgetRecordsZero) {
  EXPECT_CALL(mock_interface_,
              GetVideoBufferBudget(kSbMediaVideoCodecH264, 1920, 1080, 8))
      .WillOnce(Return(0));
  const VideoDecoderConfig video_config = MakeTestVideoConfig(
      VideoCodec::kH264, H264PROFILE_MAIN, gfx::Size(1920, 1080));

  base::HistogramTester histogram_tester;
  EXPECT_EQ(GetDemuxerStreamVideoMemoryLimit(DemuxerType::kChunkDemuxer,
                                             &video_config),
            0u);
  histogram_tester.ExpectUniqueSample(kVideoBufferBudget1080pHistogram,
                                      /*sample=*/0,
                                      /*expected_bucket_count=*/1);
}

TEST_F(DemuxerMemoryLimitStarboardTest,
       VideoBufferBudgetRecordsNegativeAsZero) {
  EXPECT_CALL(mock_interface_,
              GetVideoBufferBudget(kSbMediaVideoCodecH264, 1920, 1080, 8))
      .WillOnce(Return(-1));
  const VideoDecoderConfig video_config = MakeTestVideoConfig(
      VideoCodec::kH264, H264PROFILE_MAIN, gfx::Size(1920, 1080));

  base::HistogramTester histogram_tester;
  EXPECT_EQ(GetDemuxerStreamVideoMemoryLimit(DemuxerType::kChunkDemuxer,
                                             &video_config),
            static_cast<size_t>(-1));
  histogram_tester.ExpectUniqueSample(kVideoBufferBudget1080pHistogram,
                                      /*sample=*/0,
                                      /*expected_bucket_count=*/1);
}

TEST_F(DemuxerMemoryLimitStarboardTest, VideoBufferBudgetClampsSubMiBToOneMiB) {
  constexpr int kBudgetBytes = 512 * 1024;
  EXPECT_CALL(mock_interface_,
              GetVideoBufferBudget(kSbMediaVideoCodecH264, 1920, 1080, 8))
      .WillOnce(Return(kBudgetBytes));
  const VideoDecoderConfig video_config = MakeTestVideoConfig(
      VideoCodec::kH264, H264PROFILE_MAIN, gfx::Size(1920, 1080));

  base::HistogramTester histogram_tester;
  EXPECT_EQ(GetDemuxerStreamVideoMemoryLimit(DemuxerType::kChunkDemuxer,
                                             &video_config),
            static_cast<size_t>(kBudgetBytes));
  histogram_tester.ExpectUniqueSample(kVideoBufferBudget1080pHistogram,
                                      /*sample=*/1,
                                      /*expected_bucket_count=*/1);
}

TEST_F(DemuxerMemoryLimitStarboardTest,
       VideoBufferBudgetRecordsPortraitIn4kSdr) {
  constexpr int kBudgetBytes = 100 * 1024 * 1024;
  EXPECT_CALL(mock_interface_,
              GetVideoBufferBudget(kSbMediaVideoCodecH264, 1080, 1920, 8))
      .WillOnce(Return(kBudgetBytes));
  const VideoDecoderConfig video_config = MakeTestVideoConfig(
      VideoCodec::kH264, H264PROFILE_MAIN, gfx::Size(1080, 1920));

  base::HistogramTester histogram_tester;
  EXPECT_EQ(GetDemuxerStreamVideoMemoryLimit(DemuxerType::kChunkDemuxer,
                                             &video_config),
            static_cast<size_t>(kBudgetBytes));
  histogram_tester.ExpectUniqueSample(kVideoBufferBudget4kSdrHistogram,
                                      /*sample=*/100,
                                      /*expected_bucket_count=*/1);
  histogram_tester.ExpectTotalCount(kVideoBufferBudget1080pHistogram, 0);
  histogram_tester.ExpectTotalCount(kVideoBufferBudget4kHdrHistogram, 0);
  histogram_tester.ExpectTotalCount(kVideoBufferBudgetAbove4kHistogram, 0);
}

TEST_F(DemuxerMemoryLimitStarboardTest,
       VideoBufferBudgetRecordsJustOver4kBoundaryInAbove4k) {
  constexpr int kBudgetBytes = 200 * 1024 * 1024;
  EXPECT_CALL(mock_interface_,
              GetVideoBufferBudget(kSbMediaVideoCodecVp9, 3841, 2160, 8))
      .WillOnce(Return(kBudgetBytes));
  const VideoDecoderConfig video_config = MakeTestVideoConfig(
      VideoCodec::kVP9, VP9PROFILE_PROFILE0, gfx::Size(3841, 2160));

  base::HistogramTester histogram_tester;
  EXPECT_EQ(GetDemuxerStreamVideoMemoryLimit(DemuxerType::kChunkDemuxer,
                                             &video_config),
            static_cast<size_t>(kBudgetBytes));
  histogram_tester.ExpectUniqueSample(kVideoBufferBudgetAbove4kHistogram,
                                      /*sample=*/200,
                                      /*expected_bucket_count=*/1);
  histogram_tester.ExpectTotalCount(kVideoBufferBudget1080pHistogram, 0);
  histogram_tester.ExpectTotalCount(kVideoBufferBudget4kSdrHistogram, 0);
  histogram_tester.ExpectTotalCount(kVideoBufferBudget4kHdrHistogram, 0);
}

TEST_F(DemuxerMemoryLimitStarboardTest, VideoBufferBudgetSkipsNullVideoConfig) {
  constexpr int kBudgetBytes = 30 * 1024 * 1024;
  EXPECT_CALL(mock_interface_,
              GetVideoBufferBudget(kSbMediaVideoCodecH264, 1920, 1080, 8))
      .WillOnce(Return(kBudgetBytes));

  base::HistogramTester histogram_tester;
  EXPECT_EQ(
      GetDemuxerStreamVideoMemoryLimit(DemuxerType::kChunkDemuxer, nullptr),
      static_cast<size_t>(kBudgetBytes));
  histogram_tester.ExpectTotalCount(kVideoBufferBudget1080pHistogram, 0);
  histogram_tester.ExpectTotalCount(kVideoBufferBudget4kSdrHistogram, 0);
  histogram_tester.ExpectTotalCount(kVideoBufferBudget4kHdrHistogram, 0);
  histogram_tester.ExpectTotalCount(kVideoBufferBudgetAbove4kHistogram, 0);
}

TEST_F(DemuxerMemoryLimitStarboardTest,
       VideoBufferBudgetSkipsGetDemuxerMemoryLimit) {
  constexpr int kAudioBudgetBytes = 5 * 1024 * 1024;
  constexpr int kVideoBudgetBytes = 30 * 1024 * 1024;
  EXPECT_CALL(mock_interface_, GetAudioBufferBudget())
      .WillOnce(Return(kAudioBudgetBytes));
  EXPECT_CALL(mock_interface_, GetVideoBufferBudget(_, _, _, _))
      .WillOnce(Return(kVideoBudgetBytes));

  base::HistogramTester histogram_tester;
  EXPECT_EQ(GetDemuxerMemoryLimit(DemuxerType::kChunkDemuxer),
            static_cast<size_t>(kAudioBudgetBytes + kVideoBudgetBytes));
  histogram_tester.ExpectTotalCount(kVideoBufferBudget1080pHistogram, 0);
  histogram_tester.ExpectTotalCount(kVideoBufferBudget4kSdrHistogram, 0);
  histogram_tester.ExpectTotalCount(kVideoBufferBudget4kHdrHistogram, 0);
  histogram_tester.ExpectTotalCount(kVideoBufferBudgetAbove4kHistogram, 0);
}

}  // namespace
}  // namespace media
