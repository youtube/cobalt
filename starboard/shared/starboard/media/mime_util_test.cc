// Copyright 2023 The Cobalt Authors. All Rights Reserved.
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

#include "starboard/shared/starboard/media/mime_util.h"

#include <optional>
#include <string>

#include "starboard/common/media.h"
#include "starboard/common/media_buildflags.h"
#include "starboard/media.h"
#include "starboard/shared/starboard/media/media_support_internal.h"
#include "starboard/shared/starboard/media/mime_type.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace starboard {
namespace {

// The codecs tested by these tests were introduced in SB_API_VERSION 14.
constexpr char kEmptyKeySystem[] = "";
constexpr int64_t kBitrate = 44100;

TEST(MimeUtilTest, ChecksSupportedMp3Containers) {
  const std::string valid_mp3_mime_str_1 =
      "audio/mpeg; codecs=\"mp3\"; bitrate=44100";
  auto valid_mp3_mime_1 = MimeType::Create(valid_mp3_mime_str_1);
  ASSERT_TRUE(valid_mp3_mime_1);
  EXPECT_EQ(
      CanPlayMimeAndKeySystem(valid_mp3_mime_str_1.c_str(), kEmptyKeySystem),
      MediaIsAudioSupported(kSbMediaAudioCodecMp3, &*valid_mp3_mime_1, kBitrate)
          ? kSbMediaSupportTypeProbably
          : kSbMediaSupportTypeNotSupported);

  const std::string valid_mp3_mime_str_2 =
      "audio/mp3; codecs=\"mp3\"; bitrate=44100";
  auto valid_mp3_mime_2 = MimeType::Create(valid_mp3_mime_str_2);
  ASSERT_TRUE(valid_mp3_mime_2);
  EXPECT_EQ(
      CanPlayMimeAndKeySystem(valid_mp3_mime_str_2.c_str(), kEmptyKeySystem),
      MediaIsAudioSupported(kSbMediaAudioCodecMp3, &*valid_mp3_mime_2, kBitrate)
          ? kSbMediaSupportTypeProbably
          : kSbMediaSupportTypeNotSupported);
}

TEST(MimeUtilTest, ChecksUnsupportedMp3Containers) {
  // Invalid container for MP3 codec.
  const std::string invalid_mp3_mime_str =
      "audio/mp4; codecs=\"mp3\"; bitrate=44100";
  auto invalid_mp3_mime = MimeType::Create(invalid_mp3_mime_str);
  ASSERT_TRUE(invalid_mp3_mime);
  EXPECT_EQ(
      CanPlayMimeAndKeySystem(invalid_mp3_mime_str.c_str(), kEmptyKeySystem),
      kSbMediaSupportTypeNotSupported);
}

TEST(MimeUtilTest, ChecksSupportedFlacContainers) {
  const std::string valid_flac_mime_str_1 =
      "audio/ogg; codecs=\"flac\"; bitrate=44100";
  auto valid_flac_mime_1 = MimeType::Create(valid_flac_mime_str_1);
  ASSERT_TRUE(valid_flac_mime_1);
  EXPECT_EQ(
      CanPlayMimeAndKeySystem(valid_flac_mime_str_1.c_str(), kEmptyKeySystem),
      MediaIsAudioSupported(kSbMediaAudioCodecMp3, &*valid_flac_mime_1,
                            kBitrate)
          ? kSbMediaSupportTypeProbably
          : kSbMediaSupportTypeNotSupported);

  const std::string valid_flac_mime_str_2 =
      "audio/flac; codecs=\"flac\"; bitrate=44100";
  auto valid_flac_mime_2 = MimeType::Create(valid_flac_mime_str_2);
  ASSERT_TRUE(valid_flac_mime_2);
  EXPECT_EQ(
      CanPlayMimeAndKeySystem(valid_flac_mime_str_2.c_str(), kEmptyKeySystem),
      MediaIsAudioSupported(kSbMediaAudioCodecMp3, &*valid_flac_mime_2,
                            kBitrate)
          ? kSbMediaSupportTypeProbably
          : kSbMediaSupportTypeNotSupported);
}

TEST(MimeUtilTest, ChecksUnsupportedFlacContainers) {
  // Invalid container for FLAC codec.
  const std::string invalid_flac_mime_str =
      "audio/mp4; codecs=\"flac\"; bitrate=44100";
  auto invalid_flac_mime = MimeType::Create(invalid_flac_mime_str);
  ASSERT_TRUE(invalid_flac_mime);
  EXPECT_EQ(
      CanPlayMimeAndKeySystem(invalid_flac_mime_str.c_str(), kEmptyKeySystem),
      kSbMediaSupportTypeNotSupported);
}

TEST(MimeUtilTest, ChecksSupportedPcmContainers) {
  const std::string valid_pcm_mime_str =
      "audio/wav; codecs=\"1\"; bitrate=44100";
  auto valid_pcm_mime = MimeType::Create(valid_pcm_mime_str);
  ASSERT_TRUE(valid_pcm_mime);
  EXPECT_EQ(
      CanPlayMimeAndKeySystem(valid_pcm_mime_str.c_str(), kEmptyKeySystem),
      MediaIsAudioSupported(kSbMediaAudioCodecPcm, &*valid_pcm_mime, kBitrate)
          ? kSbMediaSupportTypeProbably
          : kSbMediaSupportTypeNotSupported);
}

TEST(MimeUtilTest, ChecksUnsupportedWavCodecs) {
  const std::string invalid_wav_mime_str =
      "audio/wav; codecs=\"aac\"; bitrate=44100";
  auto invalid_wav_mime = MimeType::Create(invalid_wav_mime_str);
  ASSERT_TRUE(invalid_wav_mime);
  EXPECT_EQ(
      CanPlayMimeAndKeySystem(invalid_wav_mime_str.c_str(), kEmptyKeySystem),
      kSbMediaSupportTypeNotSupported);
}

TEST(MimeUtilTest, ChecksAv2Containers) {
  // AV2 is never supported in WebM.
  EXPECT_EQ(CanPlayMimeAndKeySystem("video/webm; codecs=\"av02.0.08M.10\"",
                                    kEmptyKeySystem),
            kSbMediaSupportTypeNotSupported);

  const std::string mp4_mime_str = "video/mp4; codecs=\"av02.0.08M.10\"";
#if BUILDFLAG(STARBOARD_ENABLE_AV2)
  // MP4 is accepted, so the result is up to the platform.
  auto mp4_mime = MimeType::Create(mp4_mime_str);
  ASSERT_TRUE(mp4_mime);
  std::optional<ParsedVideoCodec> codec_info = ParseVideoCodec("av02.0.08M.10");
  ASSERT_TRUE(codec_info);
  VideoSupportQueryParams params;
  params.codec_info = *codec_info;
  EXPECT_EQ(CanPlayMimeAndKeySystem(mp4_mime_str.c_str(), kEmptyKeySystem),
            MediaIsVideoSupported(&*mp4_mime, params)
                ? kSbMediaSupportTypeProbably
                : kSbMediaSupportTypeNotSupported);
#else   // BUILDFLAG(STARBOARD_ENABLE_AV2)
  EXPECT_EQ(CanPlayMimeAndKeySystem(mp4_mime_str.c_str(), kEmptyKeySystem),
            kSbMediaSupportTypeNotSupported);
#endif  // BUILDFLAG(STARBOARD_ENABLE_AV2)
}

}  // namespace

}  // namespace starboard
