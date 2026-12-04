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

#include "testing/gtest/include/gtest/gtest.h"

namespace cobalt {
namespace media {
namespace {

// Header byte of an H.264 NAL (Network Abstraction Layer) unit carrying an SPS
// (Sequence Parameter Set): nal_ref_idc 3, nal_unit_type 7.
const uint8 kSPSHeaderByte = 0x67;

// An empty SPS is rejected without reading past it. The bytes after it are
// allocated with their exact size so that ASAN catches any such read.
TEST(AVCParserTest, ParseSPSRejectsEmptySPS) {
  std::unique_ptr<uint8[]> buffer(new uint8[1]{kSPSHeaderByte});
  AVCParser::SPSRecord record;

  EXPECT_FALSE(AVCParser::ParseSPS(buffer.get(), 0, &record));
}

// An SPS with only its header byte has no fields to parse and is rejected.
TEST(AVCParserTest, ParseSPSRejectsHeaderOnlySPS) {
  std::unique_ptr<uint8[]> buffer(new uint8[1]{kSPSHeaderByte});
  AVCParser::SPSRecord record;

  EXPECT_FALSE(AVCParser::ParseSPS(buffer.get(), 1, &record));
}

}  // namespace
}  // namespace media
}  // namespace cobalt
