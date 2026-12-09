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

#include "cobalt/media/progressive/avc_parser.h"

#include <memory>
#include <vector>

#include "base/memory/ref_counted.h"
#include "cobalt/media/progressive/avc_access_unit.h"
#include "media/base/media_log.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace cobalt {
namespace media {
namespace {

// Header byte of an H.264 NAL (Network Abstraction Layer) unit carrying an SPS
// (Sequence Parameter Set): nal_ref_idc 3, nal_unit_type 7.
const uint8 kSPSHeaderByte = 0x67;

// Exposes protected AVCParser::ParseAVCConfigRecord() for unit testing.
// Owned via scoped_refptr (ref-counted ProgressiveParser) and used on the test
// thread only.
class TestAVCParser : public AVCParser {
 public:
  explicit TestAVCParser(::media::MediaLog* media_log)
      : AVCParser(nullptr, media_log) {}

  bool ParseConfig() override { return true; }
  scoped_refptr<AvcAccessUnit> GetNextAU(
      ::media::DemuxerStream::Type type) override {
    return nullptr;
  }
  bool SeekTo(base::TimeDelta timestamp) override { return true; }

  bool ParseConfigRecord(uint8* buffer, uint32 size) {
    return ParseAVCConfigRecord(buffer, size);
  }

 private:
  ~TestAVCParser() override {}
};

// An empty SPS is rejected without reading past it. Zero bytes are allocated
// so ASAN catches any dereference of |buffer|.
TEST(AVCParserTest, ParseSPSRejectsEmptySPS) {
  std::unique_ptr<uint8[]> buffer(new uint8[0]);
  AVCParser::SPSRecord record;

  EXPECT_FALSE(AVCParser::ParseSPS(buffer.get(), 0, &record));
}

// An SPS with only its header byte has no fields to parse and is rejected.
TEST(AVCParserTest, ParseSPSRejectsHeaderOnlySPS) {
  std::unique_ptr<uint8[]> buffer(new uint8[1]{kSPSHeaderByte});
  AVCParser::SPSRecord record;

  EXPECT_FALSE(AVCParser::ParseSPS(buffer.get(), 1, &record));
}

// A truncated SPS ending in an emulation prevention byte (00 00 03) stops at
// the end of the buffer through RBSP (Raw Byte Sequence Payload) parsing.
TEST(AVCParserTest,
     ParseSPSRejectsTruncatedSPSWithTrailingEmulationPreventionByte) {
  std::unique_ptr<uint8[]> buffer(
      new uint8[5]{kSPSHeaderByte, 0x42, 0x00, 0x00, 0x03});
  AVCParser::SPSRecord record;

  EXPECT_FALSE(AVCParser::ParseSPS(buffer.get(), 5, &record));
}

// An AVC (Advanced Video Coding) configuration record with a zero-length SPS
// is rejected immediately instead of scanning PPS (Picture Parameter Set)
// entries or calling ParseSPS().
TEST(AVCParserTest, ParseAVCConfigRecordRejectsEmptySPS) {
  ::media::MediaLog media_log;
  scoped_refptr<TestAVCParser> parser =
      base::MakeRefCounted<TestAVCParser>(&media_log);
  std::vector<uint8> avcc = {
      0x01,        // configurationVersion
      0x42, 0x00,  // profile_idc, profile_compatibility
      0x1e,        // level_idc
      0xff,        // 4-byte NAL unit length prefix
      0xe1,        // 1 SPS entry
      0x00, 0x00,  // sps_size = 0
      0x01,        // 1 PPS entry
      0x00, 0x01,  // pps_size = 1
      0x68,        // PPS header byte
  };

  EXPECT_FALSE(parser->ParseConfigRecord(avcc.data(), avcc.size()));
}

}  // namespace
}  // namespace media
}  // namespace cobalt
