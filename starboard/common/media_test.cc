// Copyright 2022 The Cobalt Authors. All Rights Reserved.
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

#include "starboard/common/media.h"

#include <optional>
#include <sstream>
#include <string>
#include <string_view>

#include "starboard/common/log.h"
#include "starboard/common/media_buildflags.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace starboard {
namespace {

class ParseVideoCodecTest : public ::testing::Test {
 protected:
  bool Parse(std::string_view codec_string) {
    std::optional<ParsedVideoCodec> result = ParseVideoCodec(codec_string);
    if (!result) {
      return false;
    }
    EXPECT_NE(result->codec, kSbMediaVideoCodecNone);
    codec_ = result->codec;
    profile_ = result->profile;
    level_ = result->level;
    bit_depth_ = result->bit_depth;
    color_primary_id_ = result->primary_id;
    transfer_id_ = result->transfer_id;
    matrix_id_ = result->matrix_id;
    return true;
  }

  SbMediaVideoCodec codec_;
  int profile_;
  int level_;
  int bit_depth_;
  SbMediaPrimaryId color_primary_id_;
  SbMediaTransferId transfer_id_;
  SbMediaMatrixId matrix_id_;
};

TEST_F(ParseVideoCodecTest, SimpleCodecs) {
  const char* kCodecStrings[] = {"vp8", "vp9"};
  const SbMediaVideoCodec kVideoCodecs[] = {kSbMediaVideoCodecVp8,
                                            kSbMediaVideoCodecVp9};
  for (size_t i = 0; i < SB_ARRAY_SIZE(kCodecStrings); ++i) {
    ASSERT_TRUE(Parse(kCodecStrings[i]));
    EXPECT_EQ(codec_, kVideoCodecs[i]);
    EXPECT_EQ(profile_, -1);
    EXPECT_EQ(level_, -1);
    EXPECT_EQ(bit_depth_, 8);
    EXPECT_EQ(color_primary_id_, kSbMediaPrimaryIdUnspecified);
    EXPECT_EQ(transfer_id_, kSbMediaTransferIdUnspecified);
    EXPECT_EQ(matrix_id_, kSbMediaMatrixIdUnspecified);
  }
}

TEST_F(ParseVideoCodecTest, EmptyString) {
  ASSERT_FALSE(Parse(""));
}

TEST_F(ParseVideoCodecTest, ShortFormAv1) {
  ASSERT_TRUE(Parse("av01.0.01M.08"));
  EXPECT_EQ(codec_, kSbMediaVideoCodecAv1);
  EXPECT_EQ(profile_, 0);
  EXPECT_EQ(level_, 21);
  EXPECT_EQ(bit_depth_, 8);
  EXPECT_EQ(color_primary_id_, kSbMediaPrimaryIdBt709);
  EXPECT_EQ(transfer_id_, kSbMediaTransferIdBt709);
  EXPECT_EQ(matrix_id_, kSbMediaMatrixIdBt709);
}

TEST_F(ParseVideoCodecTest, LongFormAv1) {
  ASSERT_TRUE(Parse("av01.0.04M.10.0.110.09.16.09.0"));
  EXPECT_EQ(codec_, kSbMediaVideoCodecAv1);
  EXPECT_EQ(profile_, 0);
  EXPECT_EQ(level_, 30);
  EXPECT_EQ(bit_depth_, 10);
  EXPECT_EQ(color_primary_id_, kSbMediaPrimaryIdBt2020);
  EXPECT_EQ(transfer_id_, kSbMediaTransferIdSmpteSt2084);
  EXPECT_EQ(matrix_id_, kSbMediaMatrixIdBt2020NonconstantLuminance);
}

// Verify long-form AV1 codec strings used by 8-bit SDR streams with BT.470BG
// primaries (05) and SMPTE 170M (06) or BT.470BG (05) matrix coefficients
// parse all codec metadata fields accurately.
TEST_F(ParseVideoCodecTest, LongFormAv1Bt470BgColorimetry) {
  ASSERT_TRUE(Parse("av01.0.08M.08.0.110.05.01.06.0"));
  EXPECT_EQ(codec_, kSbMediaVideoCodecAv1);
  EXPECT_EQ(profile_, 0);
  EXPECT_EQ(level_, 40);
  EXPECT_EQ(bit_depth_, 8);
  EXPECT_EQ(color_primary_id_, kSbMediaPrimaryIdBt470Bg);
  EXPECT_EQ(transfer_id_, kSbMediaTransferIdBt709);
  EXPECT_EQ(matrix_id_, kSbMediaMatrixIdSmpte170M);

  ASSERT_TRUE(Parse("av01.0.08M.08.0.110.05.01.05.0"));
  EXPECT_EQ(matrix_id_, kSbMediaMatrixIdBt470Bg);
}

TEST_F(ParseVideoCodecTest, InvalidAv1) {
  EXPECT_FALSE(Parse("av01.0.04M.10.0.110.9.16.9.0"));
  EXPECT_FALSE(Parse("av01.0.04M.10.0.110.09.16.09"));
  EXPECT_FALSE(Parse("av01.0.04M.10.0.110.09.16"));
  EXPECT_FALSE(Parse("av01.0.04M.10.0.110.09"));
  EXPECT_FALSE(Parse("av01.0.04M.10.0.110"));
  EXPECT_FALSE(Parse("av01.0.04M.10.0"));
  EXPECT_FALSE(Parse("av01.0.04M"));
  EXPECT_FALSE(Parse("av01.0"));
  EXPECT_FALSE(Parse("av01"));

  EXPECT_FALSE(Parse("av02.0.04M.10.0.110.09.16.09.0"));
  EXPECT_FALSE(Parse("av01.0.04X.10.0.110.09.16.09.0"));
  EXPECT_FALSE(Parse("av01.0.04M.10.0.110.09.16.09.2"));
}

#if BUILDFLAG(STARBOARD_ENABLE_AV2)
TEST_F(ParseVideoCodecTest, ShortFormAv2) {
  for (const char* codec :
       {"av02.0.08M.10", "av2E.0.08M.10", "av2e.0.08M.10", "av02.00.08M.10"}) {
    SCOPED_TRACE(codec);
    ASSERT_TRUE(Parse(codec));
    EXPECT_EQ(codec_, kSbMediaVideoCodecAv2);
    EXPECT_EQ(profile_, 0);
    EXPECT_EQ(level_, 40);
    EXPECT_EQ(bit_depth_, 10);
    EXPECT_EQ(color_primary_id_, kSbMediaPrimaryIdBt709);
    EXPECT_EQ(transfer_id_, kSbMediaTransferIdBt709);
    EXPECT_EQ(matrix_id_, kSbMediaMatrixIdBt709);
  }
}

TEST_F(ParseVideoCodecTest, LongFormAv2) {
  ASSERT_TRUE(Parse("av02.2.13H.12.3.22.09.16.09.1"));
  EXPECT_EQ(codec_, kSbMediaVideoCodecAv2);
  EXPECT_EQ(profile_, 2);
  EXPECT_EQ(level_, 51);
  EXPECT_EQ(bit_depth_, 12);
  EXPECT_EQ(color_primary_id_, kSbMediaPrimaryIdBt2020);
  EXPECT_EQ(transfer_id_, kSbMediaTransferIdSmpteSt2084);
  EXPECT_EQ(matrix_id_, kSbMediaMatrixIdBt2020NonconstantLuminance);
}

TEST_F(ParseVideoCodecTest, PartialFormAv2) {
  // Unlike AV1, optional AV2 fields can be omitted one at a time.
  ASSERT_TRUE(Parse("av02.31.08M.08.3"));
  EXPECT_EQ(profile_, 31);
  ASSERT_TRUE(Parse("av02.0.08M.10.4.25"));
  ASSERT_TRUE(Parse("av02.0.08M.10.3.20.09"));
  EXPECT_EQ(color_primary_id_, kSbMediaPrimaryIdBt2020);
  EXPECT_EQ(transfer_id_, kSbMediaTransferIdBt709);
}

TEST_F(ParseVideoCodecTest, Av2Levels) {
  // seq_level_idx uses the same x.y -> |xy| mapping as AV1.
  ASSERT_TRUE(Parse("av02.0.00M.08"));
  EXPECT_EQ(level_, 20);
  ASSERT_TRUE(Parse("av02.0.23H.08"));
  EXPECT_EQ(level_, 73);
  // 24-30 are reserved and 31 is unconstrained, which can't be expressed.
  EXPECT_FALSE(Parse("av02.0.24H.08"));
  EXPECT_FALSE(Parse("av02.0.31H.08"));
}

TEST_F(ParseVideoCodecTest, InvalidAv2) {
  EXPECT_FALSE(Parse("av02"));                   // Too few fields.
  EXPECT_FALSE(Parse("av02.0"));                 // Too few fields.
  EXPECT_FALSE(Parse("av02.0.08M"));             // Too few fields.
  EXPECT_FALSE(Parse("av2x.0.08M.10"));          // Unknown 4CC.
  EXPECT_FALSE(Parse("av02..08M.10"));           // Empty profile.
  EXPECT_FALSE(Parse("av02.a.08M.10"));          // Non-digit profile.
  EXPECT_FALSE(Parse("av02.0.08M.10."));         // Empty channel count.
  EXPECT_FALSE(Parse("av02.0.08m.10"));          // Tier is case sensitive.
  EXPECT_FALSE(Parse("av02.6.08M.10"));          // Invalid profile.
  EXPECT_FALSE(Parse("av02.000.08M.10"));        // Profile is 1 or 2 digits.
  EXPECT_FALSE(Parse("av02.+0.08M.10"));         // Signed profile.
  EXPECT_FALSE(Parse("av02.0.32M.10"));          // Level > 23.
  EXPECT_FALSE(Parse("av02.0.08X.10"));          // Invalid tier.
  EXPECT_FALSE(Parse("av02.0.08M.09"));          // Invalid bit depth.
  EXPECT_FALSE(Parse("av02.0.08M.10.0"));        // Channel count 0.
  EXPECT_FALSE(Parse("av02.0.08M.10.03"));       // Channel count is 1 digit.
  EXPECT_FALSE(Parse("av02.0.08M.10.5"));        // Channel count > 4.
  EXPECT_FALSE(Parse("av02.0.08M.10.1"));        // Monochrome.
  EXPECT_FALSE(Parse("av02.0.08M.10.2.00"));     // Monochrome.
  EXPECT_FALSE(Parse("av02.0.08M.10.3.00"));     // 4:4:4.
  EXPECT_FALSE(Parse("av02.0.08M.10.3.10"));     // 4:2:2.
  EXPECT_FALSE(Parse("av02.0.08M.10.3.32"));     // Invalid subsampling type.
  EXPECT_FALSE(Parse("av02.0.08M.10.3.26"));     // Invalid sample location.
  EXPECT_FALSE(Parse("av02.0.08M.10.3.22.9"));   // Primaries is 2 digits.
  EXPECT_FALSE(Parse("av02.0.08M.10.3.22.00"));  // Primaries < 1.
  EXPECT_FALSE(Parse("av02.0.08M.10.3.22.13"));  // Primaries > 12.
  // Primaries 22 is valid per spec but not supported by Cobalt.
  EXPECT_FALSE(Parse("av02.0.08M.10.3.22.22"));
  EXPECT_FALSE(Parse("av02.0.08M.10.3.22.09.19"));         // Transfer > 18.
  EXPECT_FALSE(Parse("av02.0.08M.10.3.22.09.16.12"));      // Matrix > 11.
  EXPECT_FALSE(Parse("av02.0.08M.10.3.22.09.16.09.2"));    // Range > 1.
  EXPECT_FALSE(Parse("av02.0.08M.10.3.22.09.16.09.0.0"));  // Too many fields.
}
#else   // BUILDFLAG(STARBOARD_ENABLE_AV2)
TEST_F(ParseVideoCodecTest, Av2DisabledByBuildFlag) {
  for (const char* codec : {"av02.0.08M.10", "av2E.0.08M.10", "av2e.0.08M.10",
                            "av02.2.13H.12.3.22.09.16.09.1"}) {
    SCOPED_TRACE(codec);
    EXPECT_FALSE(Parse(codec));
  }
}
#endif  // BUILDFLAG(STARBOARD_ENABLE_AV2)

TEST_F(ParseVideoCodecTest, Avc) {
  ASSERT_TRUE(Parse("avc1.640028"));
  EXPECT_EQ(codec_, kSbMediaVideoCodecH264);
  EXPECT_EQ(profile_, 100);
  EXPECT_EQ(level_, 40);
  EXPECT_EQ(bit_depth_, 8);
  EXPECT_EQ(color_primary_id_, kSbMediaPrimaryIdUnspecified);
  EXPECT_EQ(transfer_id_, kSbMediaTransferIdUnspecified);
  EXPECT_EQ(matrix_id_, kSbMediaMatrixIdUnspecified);

  ASSERT_TRUE(Parse("avc3.640028"));
  EXPECT_EQ(codec_, kSbMediaVideoCodecH264);
  EXPECT_EQ(profile_, 100);
  EXPECT_EQ(level_, 40);
  EXPECT_EQ(bit_depth_, 8);
  EXPECT_EQ(color_primary_id_, kSbMediaPrimaryIdUnspecified);
  EXPECT_EQ(transfer_id_, kSbMediaTransferIdUnspecified);
  EXPECT_EQ(matrix_id_, kSbMediaMatrixIdUnspecified);
}

TEST_F(ParseVideoCodecTest, InvalidAvc) {
  EXPECT_FALSE(Parse("avc1.64002"));
  EXPECT_FALSE(Parse("avc2.640028"));
  EXPECT_FALSE(Parse("avc3.640028.1"));
  // Every char after "avc1." must be hex.
  EXPECT_FALSE(Parse("avc1.zz0028"));  // Profile.
  EXPECT_FALSE(Parse("avc1.6z0028"));
  EXPECT_FALSE(Parse("avc1.64zz28"));  // Constraint set flags.
  EXPECT_FALSE(Parse("avc3.4D0g1E"));
}

TEST_F(ParseVideoCodecTest, H265) {
  ASSERT_TRUE(Parse("hvc1.1.2.L93.B0"));
  EXPECT_EQ(codec_, kSbMediaVideoCodecH265);
  EXPECT_EQ(profile_, 1);
  EXPECT_EQ(level_, 31);
  ASSERT_TRUE(Parse("hev1.A4.41.H120.B0.12.34.56.78.90"));
  EXPECT_EQ(codec_, kSbMediaVideoCodecH265);
  EXPECT_EQ(profile_, 1);
  EXPECT_EQ(level_, 40);

  EXPECT_TRUE(Parse("hvc1.1.2.H93.B0"));
  EXPECT_TRUE(Parse("hvc1.A1.2.H93.B0"));
  EXPECT_TRUE(Parse("hvc1.B1.2.H93.B0"));
  EXPECT_TRUE(Parse("hvc1.C1.2.H93.B0"));
  EXPECT_TRUE(Parse("hvc1.C1.2.H93"));
  EXPECT_TRUE(Parse("hvc1.C1.ABCDEF01.H93.B0"));
}

TEST_F(ParseVideoCodecTest, InvalidH265) {
  EXPECT_FALSE(Parse("hvc2.1.2.L93.B0"));
  EXPECT_FALSE(Parse("hvc1.D1.2.L93.B0"));
  EXPECT_FALSE(Parse("hvc1.A111.2.L93.B0"));
  EXPECT_FALSE(Parse("hvc1.111.2.L93.B0"));
  EXPECT_FALSE(Parse("hvc1.1.ABCDEF012.L93.B0"));
  EXPECT_FALSE(Parse("hvc1.1.2.L92.B0"));
  EXPECT_FALSE(Parse("hvc1.1.2.P93.B0"));
  EXPECT_FALSE(Parse("hvc1.1.2.L93.B0.B1.B2.B3.B4.B5.B6"));
}

TEST_F(ParseVideoCodecTest, ShortFormVp9) {
  ASSERT_TRUE(Parse("vp09.00.41.08"));
  EXPECT_EQ(codec_, kSbMediaVideoCodecVp9);
  EXPECT_EQ(profile_, 0);
  EXPECT_EQ(level_, 41);
  EXPECT_EQ(bit_depth_, 8);
  EXPECT_EQ(color_primary_id_, kSbMediaPrimaryIdBt709);
  EXPECT_EQ(transfer_id_, kSbMediaTransferIdBt709);
  EXPECT_EQ(matrix_id_, kSbMediaMatrixIdBt709);
}

TEST_F(ParseVideoCodecTest, MediumFormVp9) {
  ASSERT_TRUE(Parse("vp09.02.10.10.01.09.16.09"));
  EXPECT_EQ(codec_, kSbMediaVideoCodecVp9);
  EXPECT_EQ(profile_, 2);
  EXPECT_EQ(level_, 10);
  EXPECT_EQ(bit_depth_, 10);
  EXPECT_EQ(color_primary_id_, kSbMediaPrimaryIdBt2020);
  EXPECT_EQ(transfer_id_, kSbMediaTransferIdSmpteSt2084);
  EXPECT_EQ(matrix_id_, kSbMediaMatrixIdBt2020NonconstantLuminance);
}

TEST_F(ParseVideoCodecTest, LongFormVp9) {
  ASSERT_TRUE(Parse("vp09.02.10.10.01.09.16.09.01"));
  EXPECT_EQ(codec_, kSbMediaVideoCodecVp9);
  EXPECT_EQ(profile_, 2);
  EXPECT_EQ(level_, 10);
  EXPECT_EQ(bit_depth_, 10);
  EXPECT_EQ(color_primary_id_, kSbMediaPrimaryIdBt2020);
  EXPECT_EQ(transfer_id_, kSbMediaTransferIdSmpteSt2084);
  EXPECT_EQ(matrix_id_, kSbMediaMatrixIdBt2020NonconstantLuminance);
}

TEST(ParsedVideoCodecTest, StreamOperator) {
  std::optional<ParsedVideoCodec> codec_info =
      ParseVideoCodec("vp09.02.10.10.01.09.16.09");
  ASSERT_TRUE(codec_info);

  std::stringstream ss;
  ss << *codec_info;
  EXPECT_EQ(
      ss.str(),
      std::string("codec=") + GetMediaVideoCodecName(codec_info->codec) +
          ", profile=2, level=10, bit_depth=10, primary_id=" +
          GetMediaPrimaryIdName(codec_info->primary_id) +
          ", transfer_id=" + GetMediaTransferIdName(codec_info->transfer_id) +
          ", matrix_id=" + GetMediaMatrixIdName(codec_info->matrix_id));
}

TEST_F(ParseVideoCodecTest, InvalidVp9) {
  EXPECT_FALSE(Parse("vp09.02.10.10.01.9.16.9"));
  EXPECT_FALSE(Parse("vp09.02.10.10.01.09.16"));
  EXPECT_FALSE(Parse("vp09.02.10.10.01.09"));
  EXPECT_FALSE(Parse("vp09.02.10.10.01"));
  EXPECT_FALSE(Parse("vp09.02.10"));
  EXPECT_FALSE(Parse("vp09.02"));
  EXPECT_FALSE(Parse("vp09"));
}

TEST_F(ParseVideoCodecTest, NonNullTerminatedView) {
  const std::string kBuffer = "vp09.02.10.10.01.09.16.09.01";
  // "vp09.02.10.10.01.09.16.09", i.e. the medium form.
  ASSERT_TRUE(Parse(std::string_view(kBuffer).substr(0, 25)));
  EXPECT_EQ(codec_, kSbMediaVideoCodecVp9);
  EXPECT_EQ(bit_depth_, 10);
  // "vp09.02.10.10.01.09.16", which is invalid.
  EXPECT_FALSE(Parse(std::string_view(kBuffer).substr(0, 22)));
}

TEST_F(ParseVideoCodecTest, NonNullTerminatedViewOfAllCodecs) {
  // Each view is a prefix of a longer buffer, and the parsing must not read
  // beyond the end of the view.
  const std::string kAv1 = "av01.0.04M.10.0.110.09.16.09.0";
  // "av01.0.04M.10", i.e. the short form.
  ASSERT_TRUE(Parse(std::string_view(kAv1).substr(0, 13)));
  EXPECT_EQ(codec_, kSbMediaVideoCodecAv1);
  EXPECT_EQ(bit_depth_, 10);
  EXPECT_EQ(color_primary_id_, kSbMediaPrimaryIdBt709);
  // "av01.0.04M.10.0.110.09.16.09", which is invalid.
  EXPECT_FALSE(Parse(std::string_view(kAv1).substr(0, kAv1.size() - 2)));

  const std::string kAvc = "avc1.6400281";
  // "avc1.640028".
  ASSERT_TRUE(Parse(std::string_view(kAvc).substr(0, 11)));
  EXPECT_EQ(codec_, kSbMediaVideoCodecH264);
  EXPECT_EQ(profile_, 100);
  EXPECT_EQ(level_, 40);
  // "avc1.64002", which is invalid.
  EXPECT_FALSE(Parse(std::string_view(kAvc).substr(0, 10)));

#if BUILDFLAG(STARBOARD_ENABLE_AV2)
  const std::string kAv2 = "av02.0.08M.10.3.22.09.16.09.0";
  // "av02.0.08M.10".
  ASSERT_TRUE(Parse(std::string_view(kAv2).substr(0, 13)));
  EXPECT_EQ(codec_, kSbMediaVideoCodecAv2);
  EXPECT_EQ(bit_depth_, 10);
  // "av02.0.08M.10.", which is invalid.
  EXPECT_FALSE(Parse(std::string_view(kAv2).substr(0, 14)));
  // "av02.0.08M.1", which is invalid.
  EXPECT_FALSE(Parse(std::string_view(kAv2).substr(0, 12)));
#endif  // BUILDFLAG(STARBOARD_ENABLE_AV2)

  const std::string kHevc = "hvc1.1.2.L93.B0.B";
  // "hvc1.1.2.L93.B0".
  ASSERT_TRUE(Parse(std::string_view(kHevc).substr(0, 15)));
  EXPECT_EQ(codec_, kSbMediaVideoCodecH265);
  EXPECT_EQ(profile_, 1);
  EXPECT_EQ(level_, 31);
  // "hvc1.1.2.L93".
  ASSERT_TRUE(Parse(std::string_view(kHevc).substr(0, 12)));
  EXPECT_EQ(level_, 31);
  // "hvc1.1.2.L93.B", which is invalid.
  EXPECT_FALSE(Parse(std::string_view(kHevc).substr(0, 14)));
  // "hvc1.1.2.L", which is invalid.
  EXPECT_FALSE(Parse(std::string_view(kHevc).substr(0, 10)));
  // "hvc1.1.2.", which is invalid.
  EXPECT_FALSE(Parse(std::string_view(kHevc).substr(0, 9)));
  // "hvc1.", which is invalid.
  EXPECT_FALSE(Parse(std::string_view(kHevc).substr(0, 5)));

  const std::string kVp9 = "vp9.2x";
  // "vp9.2".
  ASSERT_TRUE(Parse(std::string_view(kVp9).substr(0, 5)));
  EXPECT_EQ(codec_, kSbMediaVideoCodecVp9);
  EXPECT_EQ(profile_, 2);
  EXPECT_EQ(bit_depth_, 10);
}

TEST_F(ParseVideoCodecTest, EmbeddedNullCharacter) {
  // Characters after an embedded null are part of the codec string, so these
  // aren't treated as "vp9" or "avc1.640028".
  EXPECT_FALSE(Parse(std::string_view("vp9\0", 4)));
  EXPECT_FALSE(Parse(std::string_view("avc1.640028\0", 12)));
  // An embedded null is an invalid char wherever it appears.
  // "\000" is a full 3-digit octal escape, so the following digits aren't
  // absorbed into it.
  EXPECT_FALSE(Parse(std::string_view("avc1.\00040028", 11)));     // Profile.
  EXPECT_FALSE(Parse(std::string_view("avc1.64\000\00028", 11)));  // Flags.
#if BUILDFLAG(STARBOARD_ENABLE_AV2)
  EXPECT_FALSE(Parse(std::string_view("av02.0.08M.10\0", 14)));
  EXPECT_FALSE(Parse(std::string_view("av02.0.08M.1\0", 13)));  // Bit depth.
#endif  // BUILDFLAG(STARBOARD_ENABLE_AV2)
}

TEST_F(ParseVideoCodecTest, NonAsciiCharacters) {
  // Non-ASCII chars are negative when char is signed, and must be rejected
  // like any other invalid char.
  EXPECT_FALSE(Parse("vp09.0\xb9.41.08"));
  EXPECT_FALSE(Parse("av01.0.0\xb5M.08"));
  EXPECT_FALSE(Parse("avc1.6400\xe2\x82"));
  EXPECT_FALSE(Parse("hvc1.1.\xff.L93.B0"));
  EXPECT_FALSE(Parse("hvc1.1.2.L9\xb3.B0"));
  EXPECT_FALSE(Parse("hvc1.1.2.L93.\xc2\xb0"));
#if BUILDFLAG(STARBOARD_ENABLE_AV2)
  EXPECT_FALSE(Parse("av02.0.08M.1\xb0"));
  EXPECT_FALSE(Parse("av02.0.0\xb8M.10"));
#endif  // BUILDFLAG(STARBOARD_ENABLE_AV2)
}

}  // namespace
}  // namespace starboard
