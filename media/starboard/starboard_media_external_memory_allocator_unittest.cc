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

#include "media/starboard/starboard_media_external_memory_allocator.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "base/containers/heap_array.h"
#include "base/containers/span.h"
#include "base/memory/raw_ptr.h"
#include "base/time/time.h"
#include "media/base/demuxer_stream.h"
#include "media/base/media_client.h"
#include "media/base/mock_filters.h"
#include "media/base/stream_parser_buffer.h"
#include "media/starboard/decoder_buffer_allocator.h"
#include "testing/gmock/include/gmock/gmock.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace media {
namespace {

// Test double for DecoderBuffer::Allocator that records stream types passed to
// Allocate() and Free().
//
// Reason for existence: Verifies end-to-end DemuxerStream::Type propagation
// from StreamParserBuffer into DecoderBuffer::Allocator.
//
// Expected lifetime and ownership: Stack-allocated per test and installed via
// DecoderBuffer::Allocator::Set() for the duration of the test body.
//
// Threading model: Single-threaded test double.
class RecordingDecoderBufferAllocator : public DecoderBuffer::Allocator {
 public:
  // DecoderBuffer::Allocator overrides.
  Handle Allocate(DemuxerStream::Type type, size_t size) override {
    allocated_types_.push_back(type);
    return reinterpret_cast<Handle>(new uint8_t[size > 0 ? size : 1]);
  }

  void Free(DemuxerStream::Type type, Handle handle, size_t size) override {
    freed_types_.push_back(type);
    delete[] reinterpret_cast<uint8_t*>(handle);
  }

  base::TimeDelta GetBufferGarbageCollectionDurationThreshold() const override {
    return base::TimeDelta();
  }

  const std::vector<DemuxerStream::Type>& allocated_types() const {
    return allocated_types_;
  }

  const std::vector<DemuxerStream::Type>& freed_types() const {
    return freed_types_;
  }

 private:
  std::vector<DemuxerStream::Type> allocated_types_;
  std::vector<DemuxerStream::Type> freed_types_;
};

// Saves the current global DecoderBuffer::Allocator and restores it on exit,
// honoring the clear-before-replace contract.
class ScopedRestoreDecoderBufferAllocator {
 public:
  ScopedRestoreDecoderBufferAllocator()
      : original_(DecoderBuffer::Allocator::Get()) {}
  ~ScopedRestoreDecoderBufferAllocator() {
    DecoderBuffer::Allocator::Set(nullptr);
    if (original_) {
      DecoderBuffer::Allocator::Set(original_);
    }
  }

  ScopedRestoreDecoderBufferAllocator(
      const ScopedRestoreDecoderBufferAllocator&) = delete;
  ScopedRestoreDecoderBufferAllocator& operator=(
      const ScopedRestoreDecoderBufferAllocator&) = delete;

 private:
  raw_ptr<DecoderBuffer::Allocator> original_;
};

// Installs a temporary global DecoderBuffer::Allocator and clears it on exit
// before the stack-allocated test double is destroyed.
class ScopedInstallDecoderBufferAllocator {
 public:
  explicit ScopedInstallDecoderBufferAllocator(
      DecoderBuffer::Allocator* allocator) {
    DecoderBuffer::Allocator::Set(nullptr);
    DecoderBuffer::Allocator::Set(allocator);
  }
  ~ScopedInstallDecoderBufferAllocator() {
    DecoderBuffer::Allocator::Set(nullptr);
  }

  ScopedInstallDecoderBufferAllocator(
      const ScopedInstallDecoderBufferAllocator&) = delete;
  ScopedInstallDecoderBufferAllocator& operator=(
      const ScopedInstallDecoderBufferAllocator&) = delete;
};

// Installs a temporary global MediaClient and clears it on exit. Tests using
// this guard assume no prior MediaClient was installed in the suite.
class ScopedMediaClient {
 public:
  explicit ScopedMediaClient(MediaClient* client) { SetMediaClient(client); }
  ~ScopedMediaClient() { SetMediaClient(nullptr); }

  ScopedMediaClient(const ScopedMediaClient&) = delete;
  ScopedMediaClient& operator=(const ScopedMediaClient&) = delete;
};

class StarboardMediaExternalMemoryAllocatorTest : public ::testing::Test {
 protected:
  void SetUp() override {
    // Ensure the singleton DecoderBufferAllocator is initialized.
    ASSERT_NE(DecoderBufferAllocator::Get(), nullptr);
  }
};

TEST_F(StarboardMediaExternalMemoryAllocatorTest, CopyFromValidSpan) {
  StarboardMediaExternalMemoryAllocator allocator;
  std::vector<uint8_t> input = {0x10, 0x20, 0x30, 0x40, 0x50};

  size_t initial_allocated =
      DecoderBufferAllocator::Get()->GetAllocatedMemory();

  auto ext_mem = allocator.CopyFrom(input);
  ASSERT_NE(ext_mem, nullptr);

  base::span<const uint8_t> span = ext_mem->Span();
  EXPECT_EQ(span.size(), input.size());
  EXPECT_TRUE(std::equal(span.begin(), span.end(), input.begin()));

  size_t allocated_after_copy =
      DecoderBufferAllocator::Get()->GetAllocatedMemory();
  EXPECT_GE(allocated_after_copy, initial_allocated + input.size());

  // Destroy the external memory wrapper and verify memory reclamation.
  ext_mem.reset();
  size_t allocated_after_free =
      DecoderBufferAllocator::Get()->GetAllocatedMemory();
  EXPECT_EQ(allocated_after_free, initial_allocated);
}

TEST_F(StarboardMediaExternalMemoryAllocatorTest,
       MultipleAllocationsAndReclamation) {
  StarboardMediaExternalMemoryAllocator allocator;
  std::vector<uint8_t> input1(1024, 0xAA);
  std::vector<uint8_t> input2(2048, 0xBB);

  size_t initial_allocated =
      DecoderBufferAllocator::Get()->GetAllocatedMemory();

  auto ext_mem1 = allocator.CopyFrom(input1);
  auto ext_mem2 = allocator.CopyFrom(input2);
  ASSERT_NE(ext_mem1, nullptr);
  ASSERT_NE(ext_mem2, nullptr);

  EXPECT_EQ(ext_mem1->Span().size(), 1024u);
  EXPECT_EQ(ext_mem2->Span().size(), 2048u);

  size_t allocated_both = DecoderBufferAllocator::Get()->GetAllocatedMemory();
  EXPECT_GE(allocated_both, initial_allocated + 3072u);

  // Note: Starboard's default EmbeddedMetadataReuseAllocatorBase defers
  // deallocation (batched free) until all allocated blocks are freed. Thus,
  // freeing only ext_mem1 may keep GetAllocatedMemory() unchanged until
  // ext_mem2 is also released.
  ext_mem1.reset();
  ext_mem2.reset();
  EXPECT_EQ(DecoderBufferAllocator::Get()->GetAllocatedMemory(),
            initial_allocated);
}

TEST_F(StarboardMediaExternalMemoryAllocatorTest, CopyFromMultipleParts) {
  StarboardMediaExternalMemoryAllocator allocator;

  // Deliberately odd sizes, so that every part but the first lands on an
  // unaligned offset within the block.
  std::vector<uint8_t> part1 = {0x01, 0x02, 0x03};
  std::vector<uint8_t> part2 = {0x04};
  std::vector<uint8_t> part3(1021, 0xCD);

  std::vector<base::span<const uint8_t>> parts = {part1, part2, part3};
  std::vector<uint8_t> expected;
  for (const auto& part : parts) {
    expected.insert(expected.end(), part.begin(), part.end());
  }

  auto ext_mem = allocator.CopyFrom(parts, DemuxerStream::VIDEO);
  ASSERT_NE(ext_mem, nullptr);

  base::span<const uint8_t> span = ext_mem->Span();
  ASSERT_EQ(span.size(), expected.size());
  EXPECT_TRUE(std::equal(span.begin(), span.end(), expected.begin()));
}

TEST_F(StarboardMediaExternalMemoryAllocatorTest, CopyFromSinglePart) {
  StarboardMediaExternalMemoryAllocator allocator;
  std::vector<uint8_t> input = {0x10, 0x20, 0x30, 0x40, 0x50};

  std::vector<base::span<const uint8_t>> parts = {input};

  auto ext_mem = allocator.CopyFrom(parts, DemuxerStream::AUDIO);
  ASSERT_NE(ext_mem, nullptr);

  base::span<const uint8_t> span = ext_mem->Span();
  ASSERT_EQ(span.size(), input.size());
  EXPECT_TRUE(std::equal(span.begin(), span.end(), input.begin()));
}

TEST_F(StarboardMediaExternalMemoryAllocatorTest, CopyFromPartsWithEmptyPart) {
  StarboardMediaExternalMemoryAllocator allocator;
  std::vector<uint8_t> part1 = {0xAA, 0xBB};
  std::vector<uint8_t> empty;
  std::vector<uint8_t> part3 = {0xCC};

  std::vector<base::span<const uint8_t>> parts = {part1, empty, part3};
  const std::vector<uint8_t> expected = {0xAA, 0xBB, 0xCC};

  auto ext_mem = allocator.CopyFrom(parts, DemuxerStream::AUDIO);
  ASSERT_NE(ext_mem, nullptr);

  base::span<const uint8_t> span = ext_mem->Span();
  ASSERT_EQ(span.size(), expected.size());
  EXPECT_TRUE(std::equal(span.begin(), span.end(), expected.begin()));
}

TEST_F(StarboardMediaExternalMemoryAllocatorTest,
       CopyFromPartsOfZeroTotalSize) {
  StarboardMediaExternalMemoryAllocator allocator;
  std::vector<uint8_t> empty1;
  std::vector<uint8_t> empty2;

  std::vector<base::span<const uint8_t>> parts = {empty1, empty2};

  auto ext_mem = allocator.CopyFrom(parts, DemuxerStream::AUDIO);
  ASSERT_NE(ext_mem, nullptr);
  EXPECT_TRUE(ext_mem->Span().empty());
}

TEST_F(StarboardMediaExternalMemoryAllocatorTest, CopyFromPartsReclaimsMemory) {
  StarboardMediaExternalMemoryAllocator allocator;
  std::vector<uint8_t> part1(1024, 0xAA);
  std::vector<uint8_t> part2(2048, 0xBB);

  std::vector<base::span<const uint8_t>> parts = {part1, part2};
  const size_t total_size = part1.size() + part2.size();

  size_t initial_allocated =
      DecoderBufferAllocator::Get()->GetAllocatedMemory();

  auto ext_mem = allocator.CopyFrom(parts, DemuxerStream::VIDEO);
  ASSERT_NE(ext_mem, nullptr);
  EXPECT_EQ(ext_mem->Span().size(), total_size);

  // The gathered frame is accounted for in the pool.
  EXPECT_GE(DecoderBufferAllocator::Get()->GetAllocatedMemory(),
            initial_allocated + total_size);

  ext_mem.reset();
  EXPECT_EQ(DecoderBufferAllocator::Get()->GetAllocatedMemory(),
            initial_allocated);
}

TEST_F(StarboardMediaExternalMemoryAllocatorTest, CopyFromPreservesStreamType) {
  StarboardMediaExternalMemoryAllocator allocator;
  std::vector<uint8_t> audio_data(256, 0x11);
  std::vector<uint8_t> video_data(1024, 0x22);

  auto audio_mem = allocator.CopyFrom(audio_data, DemuxerStream::AUDIO);
  auto video_mem = allocator.CopyFrom(video_data, DemuxerStream::VIDEO);
  ASSERT_NE(audio_mem, nullptr);
  ASSERT_NE(video_mem, nullptr);

  EXPECT_EQ(audio_mem->type(), DemuxerStream::AUDIO);
  EXPECT_EQ(video_mem->type(), DemuxerStream::VIDEO);
}

TEST_F(StarboardMediaExternalMemoryAllocatorTest,
       StreamParserBufferPropagatesStreamTypeToAllocator) {
  ScopedRestoreDecoderBufferAllocator restore_original_allocator;
  RecordingDecoderBufferAllocator recording_allocator;
  ScopedInstallDecoderBufferAllocator install_recording(&recording_allocator);

  {
    std::vector<uint8_t> audio_bytes(128, 0xAA);
    auto audio_buf = StreamParserBuffer::CopyFrom(
        audio_bytes, /*is_key_frame=*/true, DemuxerStream::AUDIO,
        /*track_id=*/1);
    ASSERT_NE(audio_buf, nullptr);

    auto video_array = base::HeapArray<uint8_t>::WithSize(512);
    auto video_buf = StreamParserBuffer::FromArray(
        std::move(video_array), /*is_key_frame=*/true, DemuxerStream::VIDEO,
        /*track_id=*/2);
    ASSERT_NE(video_buf, nullptr);
  }

  const std::vector<DemuxerStream::Type> expected = {DemuxerStream::AUDIO,
                                                     DemuxerStream::VIDEO};
  EXPECT_EQ(recording_allocator.allocated_types(), expected);
  ASSERT_EQ(recording_allocator.freed_types().size(), 2u);
  EXPECT_EQ(recording_allocator.freed_types()[0], DemuxerStream::VIDEO);
  EXPECT_EQ(recording_allocator.freed_types()[1], DemuxerStream::AUDIO);
}

TEST_F(StarboardMediaExternalMemoryAllocatorTest,
       StreamParserBufferCopyFromWithMediaClientPropagatesStreamType) {
  ScopedRestoreDecoderBufferAllocator restore_original_allocator;
  RecordingDecoderBufferAllocator recording_allocator;
  StarboardMediaExternalMemoryAllocator external_allocator;

  // MediaClient's ctor installs its own DecoderBufferAllocator, so clear the
  // global slot before constructing MockMediaClient and replace it afterward.
  DecoderBuffer::Allocator::Set(nullptr);
  testing::NiceMock<MockMediaClient> mock_media_client;
  ON_CALL(mock_media_client, GetMediaAllocator())
      .WillByDefault(testing::Return(&external_allocator));

  ScopedMediaClient scoped_media_client(&mock_media_client);
  ScopedInstallDecoderBufferAllocator install_recording(&recording_allocator);

  {
    std::vector<uint8_t> audio_bytes(128, 0xAA);
    auto audio_buf = StreamParserBuffer::CopyFrom(
        audio_bytes, /*is_key_frame=*/true, DemuxerStream::AUDIO,
        /*track_id=*/1);
    ASSERT_NE(audio_buf, nullptr);

    std::vector<uint8_t> video_bytes(512, 0xBB);
    auto video_buf = StreamParserBuffer::CopyFrom(
        video_bytes, /*is_key_frame=*/true, DemuxerStream::VIDEO,
        /*track_id=*/2);
    ASSERT_NE(video_buf, nullptr);
  }

  const std::vector<DemuxerStream::Type> expected = {DemuxerStream::AUDIO,
                                                     DemuxerStream::VIDEO};
  EXPECT_EQ(recording_allocator.allocated_types(), expected);
  ASSERT_EQ(recording_allocator.freed_types().size(), 2u);
  EXPECT_EQ(recording_allocator.freed_types()[0], DemuxerStream::VIDEO);
  EXPECT_EQ(recording_allocator.freed_types()[1], DemuxerStream::AUDIO);
}

}  // namespace
}  // namespace media
