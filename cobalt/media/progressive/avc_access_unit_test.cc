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

#include "cobalt/media/progressive/avc_access_unit.h"

#include <cstdint>
#include <cstring>
#include <vector>

#include "base/memory/aligned_memory.h"
#include "base/time/time.h"
#include "cobalt/media/progressive/data_source_reader.h"
#include "cobalt/media/progressive/progressive_parser.h"
#include "media/base/decoder_buffer.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace cobalt {
namespace media {
namespace {

// Allocates each DecoderBuffer as its own exactly-sized heap block, so that
// ASAN reports any write past the end of the buffer.
class ExactSizeDecoderBufferAllocator
    : public ::media::DecoderBuffer::Allocator {
 public:
  ExactSizeDecoderBufferAllocator() { Allocator::Set(this); }
  ~ExactSizeDecoderBufferAllocator() { Allocator::Set(nullptr); }

  void* Allocate(size_t size, size_t alignment) override {
    return base::AlignedAlloc(size, alignment);
  }
  void Free(void* p, size_t size) override { base::AlignedFree(p); }

  int GetAudioBufferBudget() const override { return 0; }
  int GetBufferAlignment() const override { return sizeof(void*); }
  int GetBufferPadding() const override { return 0; }
  base::TimeDelta GetBufferGarbageCollectionDurationThreshold() const override {
    return base::TimeDelta();
  }
  int GetProgressiveBufferBudget(SbMediaVideoCodec codec, int resolution_width,
                                 int resolution_height,
                                 int bits_per_pixel) const override {
    return 0;
  }
  int GetVideoBufferBudget(SbMediaVideoCodec codec, int resolution_width,
                           int resolution_height,
                           int bits_per_pixel) const override {
    return 0;
  }
};

// Serves blocking reads from an in-memory stream buffer for VideoAUTest.
// Owned via scoped_refptr (ref-counted DataSourceReader) and used on the test
// thread only.
class FakeDataSourceReader : public DataSourceReader {
 public:
  explicit FakeDataSourceReader(const std::vector<uint8>& data) : data_(data) {}

  int BlockingRead(int64 position, int size, uint8* data) override {
    if (position < 0 || size < 0 ||
        static_cast<uint64_t>(position) + static_cast<uint64_t>(size) >
            data_.size()) {
      return kReadError;
    }
    if (size == 0) {
      return 0;
    }
    memcpy(data, data_.data() + position, size);
    return size;
  }

 private:
  ~FakeDataSourceReader() override {}

  const std::vector<uint8> data_;
};

// Stubs out ProgressiveParser for VideoAUTest and counts Prepend() calls.
// Owned via scoped_refptr (ref-counted ProgressiveParser) and used on the test
// thread only.
class FakeProgressiveParser : public ProgressiveParser {
 public:
  FakeProgressiveParser() : ProgressiveParser(nullptr) {}

  bool ParseConfig() override { return true; }
  scoped_refptr<AvcAccessUnit> GetNextAU(
      ::media::DemuxerStream::Type type) override {
    return nullptr;
  }
  bool Prepend(scoped_refptr<AvcAccessUnit> au,
               scoped_refptr<::media::DecoderBuffer> buffer) override {
    ++prepend_count_;
    return true;
  }
  bool SeekTo(base::TimeDelta timestamp) override { return true; }

  int prepend_count() const { return prepend_count_; }

 private:
  ~FakeProgressiveParser() override {}

  int prepend_count_ = 0;
};

// Reads keyframe H.264 video access units (one frame's worth of data) into
// DecoderBuffers that ASAN can bounds-check.
//
// VideoAU::Read() copies one frame from the file into a DecoderBuffer. In the
// file, the frame is a series of NAL (Network Abstraction Layer) units, each
// preceded by a length prefix. Read() replaces each length prefix with a 4-byte
// start code (00 00 00 01). It writes after space reserved at the front of the
// buffer, which Prepend() fills in once the copy succeeds:
//
//   +----------------+----------------------------------+--------+
//   | reserved space | 00 00 00 01 data 00 00 00 01 ... | unused |
//   +----------------+----------------------------------+--------+
//   0                prepend_size                        data_size()
class VideoAUTest : public testing::Test {
 protected:
  // Creates a keyframe video access unit covering all of |au_data|, and reads
  // it into a buffer of |buffer_size| bytes, or of the access unit's max size
  // if 0. |length_prefix_size| is the size of each NAL unit's length prefix.
  bool CreateAndRead(const std::vector<uint8>& au_data, size_t prepend_size,
                     uint8 length_prefix_size, size_t buffer_size = 0) {
    scoped_refptr<FakeDataSourceReader> reader(
        new FakeDataSourceReader(au_data));
    au_ = AvcAccessUnit::CreateVideoAU(
        0, au_data.size(), prepend_size, length_prefix_size, true,
        base::TimeDelta(), base::TimeDelta(), parser_.get());
    buffer_ = base::MakeRefCounted<::media::DecoderBuffer>(
        buffer_size ? buffer_size : au_->GetMaxSize());
    return au_->Read(reader.get(), buffer_.get());
  }

  ExactSizeDecoderBufferAllocator allocator_;
  scoped_refptr<FakeProgressiveParser> parser_ =
      base::MakeRefCounted<FakeProgressiveParser>();
  scoped_refptr<AvcAccessUnit> au_;
  scoped_refptr<::media::DecoderBuffer> buffer_;
};

// Each length prefix is replaced with a start code after the reserved space:
//
//   file:   [00 00 00 02][AA BB] [00 00 00 03][CC DD EE]
//   buffer: [8 reserved bytes][00 00 00 01][AA BB] [00 00 00 01][CC DD EE]
TEST_F(VideoAUTest, ReplacesLengthPrefixesWithStartCodes) {
  const size_t kPrependSize = 8;
  const std::vector<uint8> au_data = {
      0, 0, 0, 2, 0xaa, 0xbb,        // length 2, then 2 data bytes
      0, 0, 0, 3, 0xcc, 0xdd, 0xee,  // length 3, then 3 data bytes
  };

  ASSERT_TRUE(CreateAndRead(au_data, kPrependSize, 4));
  EXPECT_EQ(1, parser_->prepend_count());

  const std::vector<uint8> expected = {
      0, 0, 0, 1, 0xaa, 0xbb,        // start code, then 2 data bytes
      0, 0, 0, 1, 0xcc, 0xdd, 0xee,  // start code, then 3 data bytes
  };
  ASSERT_EQ(kPrependSize + expected.size(), buffer_->data_size());
  EXPECT_EQ(0, memcmp(buffer_->data() + kPrependSize, expected.data(),
                      expected.size()));
}

// 1000 empty NAL units with 1-byte length prefixes become 1000 4-byte start
// codes (4000 bytes), more than the 2024 bytes of room after the reserved
// space. Read() must stop at the end of the buffer and fail:
//
//   +-----------------+-------------------+
//   | 1000 reserved   | 2024 bytes of room|  (3024-byte buffer)
//   +-----------------+-------------------+
//                                         ^ writes must stop here
TEST_F(VideoAUTest, RejectsAccessUnitThatExpandsPastBuffer) {
  const size_t kPrependSize = 1000;
  const std::vector<uint8> au_data(1000, 0);

  EXPECT_FALSE(CreateAndRead(au_data, kPrependSize, 1));
  EXPECT_EQ(0, parser_->prepend_count());
}

// A 63-byte buffer can't hold 64 bytes of reserved space, so the first start
// code would land past its end. Read() must fail before writing anything.
TEST_F(VideoAUTest, RejectsBufferSmallerThanPrepend) {
  const size_t kPrependSize = 64;
  const std::vector<uint8> au_data = {0, 0, 0, 1, 0xaa};

  EXPECT_FALSE(CreateAndRead(au_data, kPrependSize, 4, kPrependSize - 1));
  EXPECT_EQ(0, parser_->prepend_count());
}

// Start-code expansion leaves enough remaining space for the next 4-byte start
// code, but fewer than nal_size bytes for the final NAL (Network Abstraction
// Layer) unit's payload, exercising the buf_left < nal_size guard.
TEST_F(VideoAUTest, RejectsAccessUnitWhoseNalUnitPayloadExpandsPastBuffer) {
  const size_t kPrependSize = 1000;
  std::vector<uint8> au_data(342, 0);  // 342 empty 1-byte-prefixed NAL units
  au_data.push_back(200);  // Final NAL unit claims 200 payload bytes
  au_data.insert(au_data.end(), 200, 0xaa);

  // GetMaxSize() = 543 + 1000 + 0 + 1024 = 2567 -> buf_left = 1567.
  // After 342 empty NAL units (1368 bytes) + 4-byte start code, buf_left is
  // 195 < 200.
  EXPECT_FALSE(CreateAndRead(au_data, kPrependSize, 1));
  EXPECT_EQ(0, parser_->prepend_count());
}

}  // namespace
}  // namespace media
}  // namespace cobalt
