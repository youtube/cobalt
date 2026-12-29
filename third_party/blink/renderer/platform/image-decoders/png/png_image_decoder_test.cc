// Copyright 2016 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifdef UNSAFE_BUFFERS_BUILD
// TODO(crbug.com/351564777): Remove this and convert code to safer constructs.
#pragma allow_unsafe_buffers
#endif

#include <memory>

#include "base/logging.h"
#include "base/test/scoped_feature_list.h"
#include "base/time/time.h"
#include "build/build_config.h"
#include "png.h"
#include "skia/buildflags.h"
#include "skia/rusty_png_feature.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "third_party/blink/renderer/platform/graphics/color_behavior.h"
#include "third_party/blink/renderer/platform/image-decoders/image_decoder_test_helpers.h"
#include "third_party/blink/renderer/platform/image-decoders/png/png_decoder_factory.h"
#include "third_party/blink/renderer/platform/wtf/shared_buffer.h"
#include "third_party/blink/renderer/platform/wtf/text/string_builder.h"
#include "third_party/blink/renderer/platform/wtf/vector.h"
#include "third_party/skia/include/core/SkColorSpace.h"
#include "third_party/skia/include/core/SkImage.h"
#include "third_party/skia/include/core/SkImageInfo.h"
#include "third_party/skia/include/core/SkRefCnt.h"
#include "third_party/skia/include/private/chromium/SkPMColor.h"

#if BUILDFLAG(IS_COBALT)
#include <algorithm>
#include <cmath>
#include <cstring>
#include <optional>
#include <utility>

#include "base/test/task_environment.h"
#include "third_party/blink/public/common/features.h"
#include "third_party/blink/renderer/platform/graphics/deferred_image_decoder.h"
#include "third_party/blink/renderer/platform/image-decoders/png/png_image_decoder.h"
#include "third_party/skia/include/core/SkYUVAPixmaps.h"
#endif  // BUILDFLAG(IS_COBALT)

// web_tests/images/resources/png-animated-idat-part-of-animation.png
// is modified in multiple tests to simulate erroneous PNGs. As a reference,
// the table below shows how the file is structured.
//
// Offset | 8     33    95    133   172   210   241   279   314   352   422
// -------------------------------------------------------------------------
// Chunk  | IHDR  acTL  fcTL  IDAT  fcTL  fdAT  fcTL  fdAT  fcTL  fdAT  IEND
//
// In between the acTL and fcTL there are two other chunks, PLTE and tRNS, but
// those are not specifically used in this test suite. The same holds for a
// tEXT chunk in between the last fdAT and IEND.
//
// In the current behavior of PNG image decoders, the 4 frames are detected when
// respectively 141, 249, 322 and 430 bytes are received. The first frame should
// be detected when the IDAT has been received, and non-first frames when the
// next fcTL or IEND chunk has been received. Note that all offsets are +8,
// because a chunk is identified by byte 4-7.

namespace blink {

namespace {

std::unique_ptr<ImageDecoder> CreatePNGDecoder(
    ImageDecoder::AlphaOption alpha_option,
    ColorBehavior color_behavior) {
  return CreatePngImageDecoder(alpha_option, ImageDecoder::kDefaultBitDepth,
                               color_behavior,
                               ImageDecoder::kNoDecodedImageByteLimit);
}

std::unique_ptr<ImageDecoder> CreatePNGDecoder(
    ImageDecoder::AlphaOption alpha_option) {
  return CreatePNGDecoder(alpha_option, ColorBehavior::kTransformToSRGB);
}

std::unique_ptr<ImageDecoder> CreatePNGDecoder() {
  return CreatePNGDecoder(ImageDecoder::kAlphaNotPremultiplied);
}

std::unique_ptr<ImageDecoder> Create16BitPNGDecoder() {
  return CreatePngImageDecoder(ImageDecoder::kAlphaNotPremultiplied,
                               ImageDecoder::kHighBitDepthToHalfFloat,
                               ColorBehavior::kTag,
                               ImageDecoder::kNoDecodedImageByteLimit);
}

std::unique_ptr<ImageDecoder> CreatePNGDecoderWithPngData(
    const char* png_file) {
  auto decoder = CreatePNGDecoder();
  scoped_refptr<SharedBuffer> data = ReadFileToSharedBuffer(png_file);
  EXPECT_FALSE(data->empty());
  decoder->SetData(data.get(), true);
  return decoder;
}

void TestSize(const char* png_file, gfx::Size expected_size) {
  auto decoder = CreatePNGDecoderWithPngData(png_file);
  EXPECT_TRUE(decoder->IsSizeAvailable());
  EXPECT_EQ(expected_size, decoder->Size());
}

// Test whether querying for the size of the image works if we present the
// data byte by byte.
void TestSizeByteByByte(const char* png_file,
                        size_t bytes_needed_to_decode_size,
                        gfx::Size expected_size) {
  auto decoder = CreatePNGDecoder();
  Vector<char> data = ReadFile(png_file);
  ASSERT_FALSE(data.empty());
  ASSERT_LT(bytes_needed_to_decode_size, data.size());

  base::span<const char> source(data);
  scoped_refptr<SharedBuffer> partial_data = SharedBuffer::Create();
  for (size_t length = 1; length <= bytes_needed_to_decode_size; length++) {
    auto [single_byte, rest] = source.split_at(1u);
    source = rest;
    partial_data->Append(single_byte);
    decoder->SetData(partial_data.get(), false);

    if (length < bytes_needed_to_decode_size) {
      EXPECT_FALSE(decoder->IsSizeAvailable());
      EXPECT_TRUE(decoder->Size().IsEmpty());
      EXPECT_FALSE(decoder->Failed());
    } else {
      EXPECT_TRUE(decoder->IsSizeAvailable());
      EXPECT_EQ(expected_size, decoder->Size());
    }
  }
  EXPECT_FALSE(decoder->Failed());
}

void WriteUint32(uint32_t val, png_byte* data) {
  data[0] = val >> 24;
  data[1] = val >> 16;
  data[2] = val >> 8;
  data[3] = val;
}

void TestRepetitionCount(const char* png_file, int expected_repetition_count) {
  auto decoder = CreatePNGDecoderWithPngData(png_file);
  // Decoding the frame count sets the number of repetitions as well.
  decoder->FrameCount();
  EXPECT_FALSE(decoder->Failed());
  EXPECT_EQ(expected_repetition_count, decoder->RepetitionCount());
}

struct PublicFrameInfo {
  base::TimeDelta duration;
  gfx::Rect frame_rect;
  ImageFrame::AlphaBlendSource alpha_blend;
  ImageFrame::DisposalMethod disposal_method;
};

// This is the frame data for the following PNG image:
// web_tests/images/resources/png-animated-idat-part-of-animation.png
static PublicFrameInfo g_png_animated_frame_info[] = {
    {base::Milliseconds(500),
     {gfx::Point(0, 0), gfx::Size(5, 5)},
     ImageFrame::kBlendAtopBgcolor,
     ImageFrame::kDisposeKeep},
    {base::Milliseconds(900),
     {gfx::Point(1, 1), gfx::Size(3, 1)},
     ImageFrame::kBlendAtopBgcolor,
     ImageFrame::kDisposeOverwriteBgcolor},
    {base::Milliseconds(2000),
     {gfx::Point(1, 2), gfx::Size(3, 2)},
     ImageFrame::kBlendAtopPreviousFrame,
     ImageFrame::kDisposeKeep},
    {base::Milliseconds(1500),
     {gfx::Point(1, 2), gfx::Size(3, 1)},
     ImageFrame::kBlendAtopBgcolor,
     ImageFrame::kDisposeKeep},
};

void CompareFrameWithExpectation(const PublicFrameInfo& expected,
                                 ImageDecoder* decoder,
                                 size_t index) {
  EXPECT_EQ(expected.duration, decoder->FrameDurationAtIndex(index));

  const auto* frame = decoder->DecodeFrameBufferAtIndex(index);
  ASSERT_TRUE(frame);

  EXPECT_EQ(expected.duration, frame->Duration());
  EXPECT_EQ(expected.disposal_method, frame->GetDisposalMethod());
  EXPECT_EQ(expected.frame_rect, frame->OriginalFrameRect());
  EXPECT_EQ(expected.alpha_blend, frame->GetAlphaBlendSource());
}

// This function removes |length| bytes at |offset|, and then calls FrameCount.
// It assumes the missing bytes should result in a failed decode because the
// parser jumps |length| bytes too far in the next chunk.
void TestMissingDataBreaksDecoding(const char* png_file,
                                   size_t offset,
                                   size_t length) {
  auto decoder = CreatePNGDecoder();
  Vector<char> data = ReadFile(png_file);
  ASSERT_FALSE(data.empty());

  auto [before, rest] = base::span(data).split_at(offset);
  auto after = rest.subspan(length);
  scoped_refptr<SharedBuffer> invalid_data = SharedBuffer::Create(before);
  invalid_data->Append(after);
  ASSERT_EQ(data.size() - length, invalid_data->size());

  decoder->SetData(invalid_data, true);
  decoder->FrameCount();
  EXPECT_TRUE(decoder->Failed());
}

// Verify that a decoder with a parse error converts to a static image.
static void ExpectStatic(ImageDecoder* decoder) {
  EXPECT_EQ(1u, decoder->FrameCount());
  EXPECT_FALSE(decoder->Failed());

  ImageFrame* frame = decoder->DecodeFrameBufferAtIndex(0);
  ASSERT_NE(nullptr, frame);
  EXPECT_EQ(ImageFrame::kFrameComplete, frame->GetStatus());
  EXPECT_FALSE(decoder->Failed());
  EXPECT_EQ(kAnimationNone, decoder->RepetitionCount());
}

// Decode up to the indicated fcTL offset and then provide an fcTL with the
// wrong chunk size (20 instead of 26).
void TestInvalidFctlSize(const char* png_file,
                         size_t offset_fctl,
                         size_t expected_frame_count,
                         bool should_fail) {
  Vector<char> data = ReadFile(png_file);
  ASSERT_FALSE(data.empty());

  auto decoder = CreatePNGDecoder();
  scoped_refptr<SharedBuffer> invalid_data =
      SharedBuffer::Create(base::span(data).first(offset_fctl));

  // Test if this gives the correct frame count, before the fcTL is parsed.
  decoder->SetData(invalid_data, false);
  EXPECT_EQ(expected_frame_count, decoder->FrameCount());
  ASSERT_FALSE(decoder->Failed());

  // Append the wrong size to the data stream
  png_byte size_chunk[4];
  WriteUint32(20, size_chunk);
  invalid_data->Append(size_chunk);

  // Skip the size in the original data, but provide a truncated fcTL,
  // which is 4B of tag, 20B of data and 4B of CRC, totalling 28B.
  invalid_data->Append(base::span(data).subspan(offset_fctl + 4, 28u));
  // Append the rest of the data
  const size_t offset_post_fctl = offset_fctl + 38;
  invalid_data->Append(base::span(data).subspan(offset_post_fctl));

  decoder->SetData(invalid_data, false);
  if (should_fail) {
    EXPECT_EQ(expected_frame_count, decoder->FrameCount());
    EXPECT_EQ(true, decoder->Failed());
  } else {
    // `SkiaImageDecoderBase` doesn't report an overall failure, unless *all*
    // frames fail.  If some animated frames have an error, then other animated
    // frames may continue to work.  This is by design - see
    // https://crbug.com/371592786#comment3.
    if (!skia::IsRustyPngEnabled()) {
      ExpectStatic(decoder.get());
    }
  }
}

// Verify that the decoder can successfully decode the first frame when
// initially only half of the frame data is received, resulting in a partially
// decoded image, and then the rest of the image data is received. Verify that
// the bitmap hashes of the two stages are different. Also verify that the final
// bitmap hash is equivalent to the hash when all data is provided at once.
//
// This verifies that the decoder correctly keeps track of where it stopped
// decoding when the image was not yet fully received.
void TestProgressiveDecodingContinuesAfterFullData(
    const char* png_file,
    size_t offset_mid_first_frame) {
  Vector<char> full_data = ReadFile(png_file);
  ASSERT_FALSE(full_data.empty());

  auto decoder_upfront = CreatePNGDecoder();
  decoder_upfront->SetData(SharedBuffer::Create(full_data), true);
  EXPECT_GE(decoder_upfront->FrameCount(), 1u);
  const ImageFrame* const frame_upfront =
      decoder_upfront->DecodeFrameBufferAtIndex(0);
  ASSERT_EQ(ImageFrame::kFrameComplete, frame_upfront->GetStatus());
  const unsigned hash_upfront = HashBitmap(frame_upfront->Bitmap());

  auto decoder = CreatePNGDecoder();
  scoped_refptr<SharedBuffer> partial_data =
      SharedBuffer::Create(base::span(full_data).first(offset_mid_first_frame));
  decoder->SetData(partial_data, false);

  EXPECT_EQ(1u, decoder->FrameCount());
  const ImageFrame* frame = decoder->DecodeFrameBufferAtIndex(0);
  EXPECT_EQ(frame->GetStatus(), ImageFrame::kFramePartial);
  const unsigned hash_partial = HashBitmap(frame->Bitmap());

  decoder->SetData(SharedBuffer::Create(full_data), true);
  frame = decoder->DecodeFrameBufferAtIndex(0);
  EXPECT_EQ(frame->GetStatus(), ImageFrame::kFrameComplete);
  const unsigned hash_full = HashBitmap(frame->Bitmap());

  EXPECT_FALSE(decoder->Failed());
  EXPECT_NE(hash_full, hash_partial);
  EXPECT_EQ(hash_full, hash_upfront);
}

enum class RustFeatureState { kRustEnabled, kRustDisabled };

class PNGTests : public testing::TestWithParam<RustFeatureState> {
 public:
  PNGTests() {
    switch (GetParam()) {
      case RustFeatureState::kRustEnabled:
        features_.InitAndEnableFeature(skia::kRustyPngFeature);
        break;
      case RustFeatureState::kRustDisabled:
        features_.InitAndDisableFeature(skia::kRustyPngFeature);
        break;
    }
  }

 protected:
  base::test::ScopedFeatureList features_;
};

// Animated PNG Tests

using AnimatedPNGTests = PNGTests;
TEST_P(AnimatedPNGTests, sizeTest) {
  TestSize(
      "/images/resources/"
      "png-animated-idat-part-of-animation.png",
      gfx::Size(5, 5));
  TestSize(
      "/images/resources/"
      "png-animated-idat-not-part-of-animation.png",
      gfx::Size(227, 35));
}

TEST_P(AnimatedPNGTests, repetitionCountTest) {
  TestRepetitionCount(
      "/images/resources/"
      "png-animated-idat-part-of-animation.png",
      6u);
  // This is an "animated" image with only one frame, that is, the IDAT is
  // ignored and there is one fdAT frame. so it should be considered
  // non-animated.
  TestRepetitionCount(
      "/images/resources/"
      "png-animated-idat-not-part-of-animation.png",
      kAnimationNone);
}

// Test if the decoded metadata corresponds to the defined expectations
TEST_P(AnimatedPNGTests, MetaDataTest) {
  const char* png_file =
      "/images/resources/"
      "png-animated-idat-part-of-animation.png";
  constexpr size_t kExpectedFrameCount = 4;

  auto decoder = CreatePNGDecoderWithPngData(png_file);
  ASSERT_EQ(kExpectedFrameCount, decoder->FrameCount());
  for (size_t i = 0; i < kExpectedFrameCount; i++) {
    CompareFrameWithExpectation(g_png_animated_frame_info[i], decoder.get(), i);
  }
}

TEST_P(AnimatedPNGTests, EmptyFrame) {
  const char* png_file = "/images/resources/empty-frame.png";
  auto decoder = CreatePNGDecoderWithPngData(png_file);
  // Frame 0 is empty. Ensure that decoding frame 1 (which depends on frame 0)
  // fails (rather than crashing).
  EXPECT_EQ(2u, decoder->FrameCount());
  EXPECT_FALSE(decoder->Failed());

  ImageFrame* frame = decoder->DecodeFrameBufferAtIndex(1);
  ASSERT_NE(nullptr, frame);
  EXPECT_EQ(ImageFrame::kFrameEmpty, frame->GetStatus());

  ASSERT_TRUE(decoder->Failed());
}

TEST_P(AnimatedPNGTests, ByteByByteSizeAvailable) {
  TestSizeByteByByte(
      "/images/resources/"
      "png-animated-idat-part-of-animation.png",
      141u, gfx::Size(5, 5));
  TestSizeByteByByte(
      "/images/resources/"
      "png-animated-idat-not-part-of-animation.png",
      79u, gfx::Size(227, 35));
}

TEST_P(AnimatedPNGTests, ByteByByteMetaData) {
  const char* png_file =
      "/images/resources/"
      "png-animated-idat-part-of-animation.png";
  constexpr size_t kExpectedFrameCount = 4;

  // These are the byte offsets where each frame should have been parsed.
  // It boils down to the offset of the first fcTL / IEND after the last
  // frame data chunk, plus 8 bytes for recognition. The exception on this is
  // the first frame, which is reported when its first framedata is seen.
  size_t frame_offsets[kExpectedFrameCount] = {141, 249, 322, 430};
  if (skia::IsRustyPngEnabled()) {
    // The original offsets correspond to 8 bytes after the corresponding
    // `fcTL` and `fdAT` chunk.  `SkPngRustCodec` can discover and report
    // frame metadata earlier - as soon as the `fdAT` chunk is recognized.
    frame_offsets[1] = 218;
    frame_offsets[2] = 287;
    frame_offsets[3] = 360;
  }

  auto decoder = CreatePNGDecoder();
  Vector<char> data = ReadFile(png_file);
  ASSERT_FALSE(data.empty());
  size_t frames_parsed = 0;

  base::span<const char> source(data);
  scoped_refptr<SharedBuffer> partial_data = SharedBuffer::Create();
  for (size_t length = 1; length <= frame_offsets[kExpectedFrameCount - 1];
       length++) {
    auto [single_byte, rest] = source.split_at(1u);
    source = rest;
    partial_data->Append(single_byte);
    decoder->SetData(partial_data.get(), false);
    EXPECT_FALSE(decoder->Failed());
    if (length < frame_offsets[frames_parsed]) {
      EXPECT_EQ(frames_parsed, decoder->FrameCount());
    } else {
      if (skia::IsRustyPngEnabled() && frames_parsed > 0) {
        // `SkPngRustCodec` cannot discover new frames when in the middle of an
        // incremental decode (see http://review.skia.org/913917).  To make
        // progress, we need to finish the previous decode.
        EXPECT_NE(nullptr,
                  decoder->DecodeFrameBufferAtIndex(frames_parsed - 1));
      }

      ASSERT_EQ(frames_parsed + 1, decoder->FrameCount());
      CompareFrameWithExpectation(g_png_animated_frame_info[frames_parsed],
                                  decoder.get(), frames_parsed);
      frames_parsed++;
    }
  }
  EXPECT_EQ(kExpectedFrameCount, decoder->FrameCount());
  EXPECT_FALSE(decoder->Failed());
}

TEST_P(AnimatedPNGTests, TestRandomFrameDecode) {
  TestRandomFrameDecode(&CreatePNGDecoder,
                        "/images/resources/"
                        "png-animated-idat-part-of-animation.png",
                        2u);
}

TEST_P(AnimatedPNGTests, TestDecodeAfterReallocation) {
  TestDecodeAfterReallocatingData(&CreatePNGDecoder,
                                  "/images/resources/"
                                  "png-animated-idat-part-of-animation.png");
}

TEST_P(AnimatedPNGTests, ProgressiveDecode) {
  TestProgressiveDecoding(&CreatePNGDecoder,
                          "/images/resources/"
                          "png-animated-idat-part-of-animation.png",
                          13u);
}

TEST_P(AnimatedPNGTests, ParseAndDecodeByteByByte) {
  TestByteByByteDecode(&CreatePNGDecoder,
                       "/images/resources/"
                       "png-animated-idat-part-of-animation.png",
                       4u, 6u);
}

TEST_P(AnimatedPNGTests, FailureDuringParsing) {
  // Test the first fcTL in the stream. Because no frame data has been set at
  // this point, the expected frame count is zero. 95 bytes is just before the
  // first fcTL chunk, at which the first frame is detected. This is before the
  // IDAT, so it should be treated as a static image.
  TestInvalidFctlSize(
      "/images/resources/"
      "png-animated-idat-part-of-animation.png",
      95u, 0u, false);

  // Test for the third fcTL in the stream. This should see 1 frame before the
  // fcTL, and then fail when parsing it.
  size_t expected_frame_count = 1u;
  bool should_fail = true;
  if (skia::IsRustyPngEnabled()) {
    // `SkiaImageDecoderBase` doesn't report an overall failure, unless *all*
    // frames fail.  If some animated frames have an error, then other animated
    // frames may continue to work.  This is by design - see
    // https://crbug.com/371592786#comment3.
    expected_frame_count = 2u;
    should_fail = false;
  }
  TestInvalidFctlSize(
      "/images/resources/"
      "png-animated-idat-part-of-animation.png",
      241u, expected_frame_count, should_fail);
}

TEST_P(AnimatedPNGTests, ActlErrors) {
  const char* png_file =
      "/images/resources/"
      "png-animated-idat-part-of-animation.png";
  Vector<char> data = ReadFile(png_file);
  ASSERT_FALSE(data.empty());

  const size_t kOffsetActl = 33u;
  const size_t kAcTLSize = 20u;
  {
    // Remove the acTL chunk from the stream. This results in a static image.
    scoped_refptr<SharedBuffer> no_actl_data =
        SharedBuffer::Create(base::span(data).first(kOffsetActl));
    no_actl_data->Append(base::span(data).subspan(kOffsetActl + kAcTLSize));

    auto decoder = CreatePNGDecoder();
    decoder->SetData(no_actl_data, true);
    EXPECT_EQ(1u, decoder->FrameCount());
    EXPECT_FALSE(decoder->Failed());
    EXPECT_EQ(kAnimationNone, decoder->RepetitionCount());
  }

  // Store the acTL for more tests.
  char ac_tl[kAcTLSize];
  memcpy(ac_tl, data.data() + kOffsetActl, kAcTLSize);

  // Insert an extra acTL at a couple of different offsets.
  // Prior to the IDAT, this should result in a static image. After, this
  // should fail.
  struct {
    size_t offset;
    bool should_fail;
  } kGRecs[] = {{8u, false},
                {kOffsetActl, false},
                {133u, false},
                {172u, true},
                {422u, true}};
  if (skia::IsRustyPngEnabled()) {
    // https://www.w3.org/TR/2003/REC-PNG-20031110/#5ChunkOrdering says that the
    // IHDR chunk "shall be first". Rust `png` crate treats this situation as an
    // error in accordance with the spec.
    kGRecs[0].should_fail = true;

    // `SkiaImageDecoderBase` doesn't report an overall failure, unless *all*
    // frames fail.  This is by design - see
    // https://crbug.com/371592786#comment3.
    kGRecs[3].should_fail = false;
    kGRecs[4].should_fail = false;
  }
  for (const auto& rec : kGRecs) {
    const size_t offset = rec.offset;
    scoped_refptr<SharedBuffer> extra_actl_data =
        SharedBuffer::Create(base::span(data).first(offset));
    extra_actl_data->Append(ac_tl);
    extra_actl_data->Append(base::span(data).subspan(offset));
    auto decoder = CreatePNGDecoder();
    decoder->SetData(extra_actl_data, true);

    // `blink::PNGImageDecoder` falls back to the static image upon encountering
    // APNG-specific issues (as suggested by the APNG spec).
    // `blink::SkiaImageDecoderBase` in this situation animates the successful
    // frames, and ignore the failed frames (this is by design - see
    // https://crbug.com/371592786#comment3).
    wtf_size_t frame_count = decoder->FrameCount();
    if (skia::IsRustyPngEnabled()) {
      EXPECT_LE(0u, frame_count);
      EXPECT_LE(frame_count, 4u);
    } else {
      EXPECT_EQ(rec.should_fail ? 0u : 1u, decoder->FrameCount());
    }
    EXPECT_EQ(rec.should_fail, decoder->Failed());
  }

  // An acTL after IDAT is ignored.
  png_file =
      "/images/resources/"
      "cHRM_color_spin.png";
  {
    Vector<char> data2 = ReadFile(png_file);
    ASSERT_FALSE(data2.empty());
    const size_t kPostIDATOffset = 30971u;
    for (size_t times = 0; times < 2; times++) {
      scoped_refptr<SharedBuffer> extra_actl_data =
          SharedBuffer::Create(base::span(data2).first(kPostIDATOffset));
      for (size_t i = 0; i < times; i++) {
        extra_actl_data->Append(ac_tl);
      }
      extra_actl_data->Append(base::span(data2).subspan(kPostIDATOffset));

      auto decoder = CreatePNGDecoder();
      decoder->SetData(extra_actl_data, true);
      EXPECT_EQ(1u, decoder->FrameCount());
      EXPECT_FALSE(decoder->Failed());
      EXPECT_EQ(kAnimationNone, decoder->RepetitionCount());
      EXPECT_NE(nullptr, decoder->DecodeFrameBufferAtIndex(0));
      EXPECT_FALSE(decoder->Failed());
    }
  }
}

TEST_P(AnimatedPNGTests, fdatBeforeIdat) {
  const char* png_file =
      "/images/resources/"
      "png-animated-idat-not-part-of-animation.png";
  Vector<char> data = ReadFile(png_file);
  ASSERT_FALSE(data.empty());

  // Insert fcTL and fdAT prior to the IDAT
  const size_t kIdatOffset = 71u;
  scoped_refptr<SharedBuffer> modified_data_buffer =
      SharedBuffer::Create(base::span(data).first(kIdatOffset));
  // Copy fcTL and fdAT
  const size_t kFctlPlusFdatSize = 38u + 1566u;
  modified_data_buffer->Append(
      base::span(data).subspan(2519u, kFctlPlusFdatSize));
  // Copy IDAT
  modified_data_buffer->Append(base::span(data).subspan(kIdatOffset, 2448u));
  // Copy the remaining
  modified_data_buffer->Append(base::span(data).subspan(4123u, 39u + 12u));
  // Data has just been rearranged.
  ASSERT_EQ(data.size(), modified_data_buffer->size());

  {
    // This broken APNG will be treated as a static png.
    auto decoder = CreatePNGDecoder();
    decoder->SetData(modified_data_buffer.get(), true);
    ExpectStatic(decoder.get());
  }

  Vector<char> modified_data = modified_data_buffer->CopyAs<Vector<char>>();

  {
    // Remove the acTL from the modified image. It now has fdAT before
    // IDAT, but no acTL, so fdAT should be ignored.
    const size_t kOffsetActl = 33u;
    const size_t kAcTLSize = 20u;
    scoped_refptr<SharedBuffer> modified_data_buffer2 =
        SharedBuffer::Create(base::span(modified_data).first(kOffsetActl));
    modified_data_buffer2->Append(
        base::span(modified_data).subspan(kOffsetActl + kAcTLSize));
    auto decoder = CreatePNGDecoder();
    decoder->SetData(modified_data_buffer2.get(), true);
    ExpectStatic(decoder.get());

    Vector<char> modified_data2 = modified_data_buffer2->CopyAs<Vector<char>>();
    // Likewise, if an acTL follows the fdAT, it is ignored.
    const size_t kInsertionOffset = kIdatOffset + kFctlPlusFdatSize - kAcTLSize;
    scoped_refptr<SharedBuffer> modified_data3 = SharedBuffer::Create(
        base::span(modified_data2).first(kInsertionOffset));
    modified_data3->Append(base::span(data).subspan(kOffsetActl, kAcTLSize));
    modified_data3->Append(
        base::span(modified_data2).subspan(kInsertionOffset));
    decoder = CreatePNGDecoder();
    decoder->SetData(modified_data3.get(), true);
    ExpectStatic(decoder.get());
  }
}

TEST_P(AnimatedPNGTests, FrameOverflowX) {
  const char* png_file =
      "/images/resources/"
      "png-animated-idat-part-of-animation.png";
  Vector<char> data = ReadFile(png_file);
  ASSERT_FALSE(data.empty());

  // Change the x_offset for frame 1
  const size_t kFctlOffset = 172u;
  scoped_refptr<SharedBuffer> modified_data =
      SharedBuffer::Create(base::span(data).first(kFctlOffset));
  const size_t kFctlSize = 38u;
  png_byte fctl[kFctlSize];
  memcpy(fctl, data.data() + kFctlOffset, kFctlSize);

  // Set the x_offset to a value that will overflow
  WriteUint32(4294967295, fctl + 20);
  // Correct the crc
  WriteUint32(689600712, fctl + 34);
  modified_data->Append(base::span(fctl).first(kFctlSize));
  const size_t kAfterFctl = kFctlOffset + kFctlSize;
  modified_data->Append(base::span(data).subspan(kAfterFctl));

  auto decoder = CreatePNGDecoder();
  decoder->SetData(modified_data.get(), true);
  for (size_t i = 0; i < decoder->FrameCount(); i++) {
    decoder->DecodeFrameBufferAtIndex(i);
  }

  if (skia::IsRustyPngEnabled()) {
    // `SkiaImageDecoderBase` doesn't report an overall failure, unless *all*
    // frames fail.  This is by design - see
    // https://crbug.com/371592786#comment3.
    ASSERT_FALSE(decoder->Failed());
    EXPECT_EQ(decoder->FrameCount(), 1u);
  } else {
    ASSERT_TRUE(decoder->Failed());
  }
}

// This test is exactly the same as above, except it changes y_offset.
TEST_P(AnimatedPNGTests, FrameOverflowY) {
  const char* png_file =
      "/images/resources/"
      "png-animated-idat-part-of-animation.png";
  Vector<char> data = ReadFile(png_file);
  ASSERT_FALSE(data.empty());

  // Change the y_offset for frame 1
  const size_t kFctlOffset = 172u;
  scoped_refptr<SharedBuffer> modified_data =
      SharedBuffer::Create(base::span(data).first(kFctlOffset));
  const size_t kFctlSize = 38u;
  png_byte fctl[kFctlSize];
  memcpy(fctl, data.data() + kFctlOffset, kFctlSize);

  // Set the y_offset to a value that will overflow
  WriteUint32(4294967295, fctl + 24);
  // Correct the crc
  WriteUint32(2094185741, fctl + 34);
  modified_data->Append(base::span(fctl).first(kFctlSize));
  const size_t kAfterFctl = kFctlOffset + kFctlSize;
  modified_data->Append(base::span(data).subspan(kAfterFctl));

  auto decoder = CreatePNGDecoder();
  decoder->SetData(modified_data.get(), true);
  for (size_t i = 0; i < decoder->FrameCount(); i++) {
    decoder->DecodeFrameBufferAtIndex(i);
  }

  if (skia::IsRustyPngEnabled()) {
    // `SkiaImageDecoderBase` doesn't report an overall failure, unless *all*
    // frames fail.  This is by design - see
    // https://crbug.com/371592786#comment3.
    ASSERT_FALSE(decoder->Failed());
    EXPECT_EQ(decoder->FrameCount(), 1u);
  } else {
    ASSERT_TRUE(decoder->Failed());
  }
}

TEST_P(AnimatedPNGTests, IdatSizeMismatch) {
  // The default image must fill the image
  const char* png_file =
      "/images/resources/"
      "png-animated-idat-part-of-animation.png";
  Vector<char> data = ReadFile(png_file);
  ASSERT_FALSE(data.empty());

  const size_t kFctlOffset = 95u;
  scoped_refptr<SharedBuffer> modified_data =
      SharedBuffer::Create(base::span(data).first(kFctlOffset));
  const size_t kFctlSize = 38u;
  png_byte fctl[kFctlSize];
  memcpy(fctl, data.data() + kFctlOffset, kFctlSize);
  // Set the height to a smaller value, so it does not fill the image.
  WriteUint32(3, fctl + 16);
  // Correct the crc
  WriteUint32(3210324191, fctl + 34);
  modified_data->Append(base::span(fctl).first(kFctlSize));
  const size_t kAfterFctl = kFctlOffset + kFctlSize;
  modified_data->Append(base::span(data).subspan(kAfterFctl));

  auto decoder = CreatePNGDecoder();
  decoder->SetData(modified_data.get(), true);

  if (skia::IsRustyPngEnabled()) {
    // `SkiaImageDecoderBase` doesn't report an overall failure, unless *all*
    // frames fail.  If some animated frames have an error, then other animated
    // frames may continue to work.  This is by design - see
    // https://crbug.com/371592786#comment3.
    EXPECT_FALSE(decoder->Failed());
    EXPECT_EQ(decoder->FrameCount(), 4u);
  } else {
    ExpectStatic(decoder.get());
  }
}

TEST_P(AnimatedPNGTests, EmptyFdatFails) {
  const char* png_file =
      "/images/resources/"
      "png-animated-idat-part-of-animation.png";
  Vector<char> data = ReadFile(png_file);
  ASSERT_FALSE(data.empty());

  // Modify the third fdAT to be empty.
  constexpr size_t kOffsetThirdFdat = 352;
  scoped_refptr<SharedBuffer> modified_data =
      SharedBuffer::Create(base::span(data).first(kOffsetThirdFdat));
  png_byte four_bytes[4u];
  WriteUint32(0, four_bytes);
  modified_data->Append(four_bytes);

  // fdAT tag
  modified_data->Append(base::span(data).subspan(kOffsetThirdFdat + 4u, 4u));

  // crc computed from modified fdAT chunk
  WriteUint32(4122214294, four_bytes);
  modified_data->Append(four_bytes);

  // IEND
  constexpr size_t kIENDOffset = 422u;
  modified_data->Append(base::span(data).subspan(kIENDOffset, 12u));

  auto decoder = CreatePNGDecoder();
  decoder->SetData(std::move(modified_data), true);
  for (size_t i = 0; i < decoder->FrameCount(); i++) {
    decoder->DecodeFrameBufferAtIndex(i);
  }

  if (skia::IsRustyPngEnabled()) {
    // `SkiaImageDecoderBase` doesn't report an overall failure, unless *all*
    // frames fail.  This is by design - see
    // https://crbug.com/371592786#comment3.
    ASSERT_FALSE(decoder->Failed());
    EXPECT_EQ(decoder->FrameCount(), 3u);
  } else {
    ASSERT_TRUE(decoder->Failed());
  }
}

// Originally, the third frame has an offset of (1,2) and a size of (3,2). By
// changing the offset to (4,4), the frame rect is no longer within the image
// size of 5x5. This results in a failure.
TEST_P(AnimatedPNGTests, VerifyFrameOutsideImageSizeFails) {
  const char* png_file =
      "/images/resources/"
      "png-animated-idat-part-of-animation.png";
  Vector<char> data = ReadFile(png_file);
  auto decoder = CreatePNGDecoder();
  ASSERT_FALSE(data.empty());

  const size_t kOffsetThirdFctl = 241;
  scoped_refptr<SharedBuffer> modified_data =
      SharedBuffer::Create(base::span(data).first(kOffsetThirdFctl));
  const size_t kFctlSize = 38u;
  png_byte fctl[kFctlSize];
  memcpy(fctl, data.data() + kOffsetThirdFctl, kFctlSize);
  // Modify offset and crc.
  WriteUint32(4, fctl + 20u);
  WriteUint32(4, fctl + 24u);
  WriteUint32(3700322018, fctl + 34u);

  modified_data->Append(fctl);
  modified_data->Append(base::span(data).subspan(kOffsetThirdFctl + kFctlSize));

  decoder->SetData(modified_data, true);

  gfx::Size expected_size(5, 5);
  EXPECT_TRUE(decoder->IsSizeAvailable());
  EXPECT_EQ(expected_size, decoder->Size());

  if (skia::IsRustyPngEnabled()) {
    // `SkiaImageDecoderBase` doesn't report an overall failure, unless *all*
    // frames fail.  This is by design - see
    // https://crbug.com/371592786#comment3.
    EXPECT_EQ(decoder->FrameCount(), 2u);
    ASSERT_FALSE(decoder->Failed());
  } else {
    EXPECT_EQ(decoder->FrameCount(), 0u);
    ASSERT_TRUE(decoder->Failed());
  }
}

TEST_P(AnimatedPNGTests, ProgressiveDecodingContinuesAfterFullData) {
  // 160u is a randomly chosen offset in the IDAT chunk of the first frame.
  TestProgressiveDecodingContinuesAfterFullData(
      "/images/resources/"
      "png-animated-idat-part-of-animation.png",
      160u);
}

TEST_P(AnimatedPNGTests, RandomDecodeAfterClearFrameBufferCache) {
  TestRandomDecodeAfterClearFrameBufferCache(
      &CreatePNGDecoder,
      "/images/resources/"
      "png-animated-idat-part-of-animation.png",
      2u);
}

TEST_P(AnimatedPNGTests, VerifyAlphaBlending) {
  TestAlphaBlending(&CreatePNGDecoder,
                    "/images/resources/"
                    "png-animated-idat-part-of-animation.png");
}

// This tests if the frame count gets set correctly when parsing FrameCount
// fails in one of the parsing queries.
//
// First, enough data is provided such that two frames should be registered.
// The decoder should at this point not be in the failed status.
//
// Then, we provide the rest of the data except for the last IEND chunk, but
// tell the decoder that this is all the data we have.  The frame count should
// be three, since one extra frame should be discovered. The fourth frame
// should *not* be registered since the reader should not be able to determine
// where the frame ends. The decoder should *not* be in the failed state since
// there are three frames which can be shown.
// Attempting to decode the third frame should fail, since the file is
// truncated.
TEST_P(AnimatedPNGTests, FailureMissingIendChunk) {
  Vector<char> full_data = ReadFile(
      "/images/resources/"
      "png-animated-idat-part-of-animation.png");
  ASSERT_FALSE(full_data.empty());
  auto decoder = CreatePNGDecoder();

  const size_t kOffsetTwoFrames = 249;
  const size_t kExpectedFramesAfter249Bytes = 2;
  scoped_refptr<SharedBuffer> temp_data =
      SharedBuffer::Create(base::span(full_data).first(kOffsetTwoFrames));
  decoder->SetData(temp_data.get(), false);
  EXPECT_EQ(kExpectedFramesAfter249Bytes, decoder->FrameCount());
  EXPECT_FALSE(decoder->Failed());

  // Provide the rest of the data except for the last IEND chunk.
  temp_data =
      SharedBuffer::Create(base::span(full_data).first(full_data.size() - 12));
  decoder->SetData(temp_data.get(), true);

  for (size_t i = 0; i < decoder->FrameCount(); i++) {
    EXPECT_FALSE(decoder->Failed());
    decoder->DecodeFrameBufferAtIndex(i);
  }

  if (skia::IsRustyPngEnabled()) {
    // `SkiaImageDecoderBase` doesn't report an overall failure, unless *all*
    // frames fail.  This is by design - see
    // https://crbug.com/371592786#comment3.
    ASSERT_FALSE(decoder->Failed());
    EXPECT_EQ(decoder->FrameCount(), 4u);
  } else {
    ASSERT_TRUE(decoder->Failed());
    EXPECT_EQ(decoder->FrameCount(), 3u);
  }
}

// Verify that a malformatted PNG, where the IEND appears before any frame data
// (IDAT), invalidates the decoder.
TEST_P(AnimatedPNGTests, VerifyIENDBeforeIDATInvalidatesDecoder) {
  Vector<char> full_data = ReadFile(
      "/images/resources/"
      "png-animated-idat-part-of-animation.png");
  ASSERT_FALSE(full_data.empty());
  auto decoder = CreatePNGDecoder();

  const size_t kOffsetIDAT = 133;
  scoped_refptr<SharedBuffer> data =
      SharedBuffer::Create(base::span(full_data).first(kOffsetIDAT));
  data->Append(base::span(full_data).last(12u));
  data->Append(base::span(full_data).subspan(kOffsetIDAT));
  decoder->SetData(data.get(), true);

  const size_t kExpectedFrameCount = 0u;
  EXPECT_EQ(kExpectedFrameCount, decoder->FrameCount());
  EXPECT_TRUE(decoder->Failed());
}

// All IDAT chunks must be before all fdAT chunks
TEST_P(AnimatedPNGTests, MixedDataChunks) {
  const char* png_file =
      "/images/resources/"
      "png-animated-idat-part-of-animation.png";
  Vector<char> full_data = ReadFile(png_file);
  ASSERT_FALSE(full_data.empty());

  // Add an extra fdAT after the first IDAT, skipping fcTL.
  const size_t kPostIDAT = 172u;
  scoped_refptr<SharedBuffer> data =
      SharedBuffer::Create(base::span(full_data).first(kPostIDAT));
  const size_t kFcTLSize = 38u;
  const size_t kFdATSize = 31u;
  png_byte fdat[kFdATSize];
  memcpy(fdat, full_data.data() + kPostIDAT + kFcTLSize, kFdATSize);
  // Modify the sequence number
  WriteUint32(1u, fdat + 8);
  data->Append(fdat);
  const size_t kIENDOffset = 422u;
  data->Append(base::span(full_data).subspan(kIENDOffset));
  auto decoder = CreatePNGDecoder();
  decoder->SetData(data.get(), true);
  decoder->FrameCount();

  if (skia::IsRustyPngEnabled()) {
    // `SkiaImageDecoderBase` doesn't report an overall failure, unless *all*
    // frames fail.  This is by design - see
    // https://crbug.com/371592786#comment3.
    EXPECT_FALSE(decoder->Failed());
    EXPECT_EQ(decoder->FrameCount(), 1u);
  } else {
    EXPECT_TRUE(decoder->Failed());
  }

  // Insert an IDAT after an fdAT.
  const size_t kPostfdAT = kPostIDAT + kFcTLSize + kFdATSize;
  data = SharedBuffer::Create(base::span(full_data).first(kPostfdAT));
  const size_t kIDATOffset = 133u;
  data->Append(base::span(full_data).first(kPostIDAT).subspan(kIDATOffset));
  // Append the rest.
  data->Append(base::span(full_data).subspan(kPostIDAT));
  decoder = CreatePNGDecoder();
  decoder->SetData(data.get(), true);
  decoder->FrameCount();

  if (skia::IsRustyPngEnabled()) {
    // `SkiaImageDecoderBase` doesn't report an overall failure, unless *all*
    // frames fail.  This is by design - see
    // https://crbug.com/371592786#comment3.
    EXPECT_FALSE(decoder->Failed());
    EXPECT_EQ(decoder->FrameCount(), 2u);
  } else {
    EXPECT_TRUE(decoder->Failed());
  }
}

// Verify that erroneous values for the disposal method and alpha blending
// cause the decoder to fail.
TEST_P(AnimatedPNGTests, VerifyInvalidDisposalAndBlending) {
  const char* png_file =
      "/images/resources/"
      "png-animated-idat-part-of-animation.png";
  Vector<char> full_data = ReadFile(png_file);
  ASSERT_FALSE(full_data.empty());
  auto decoder = CreatePNGDecoder();

  // The disposal byte in the frame control chunk is the 24th byte, alpha
  // blending the 25th. |kOffsetDisposalOp| is 241 bytes to get to the third
  // fctl chunk, 8 bytes to skip the length and tag bytes, and 24 bytes to get
  // to the disposal op.
  //
  // Write invalid values to the disposal and alpha blending byte, correct the
  // crc and append the rest of the buffer.
  const size_t kOffsetDisposalOp = 241 + 8 + 24;
  scoped_refptr<SharedBuffer> data =
      SharedBuffer::Create(base::span(full_data).first(kOffsetDisposalOp));
  png_byte disposal_and_blending[6u];
  disposal_and_blending[0] = 7;
  disposal_and_blending[1] = 9;
  WriteUint32(2408835439u, disposal_and_blending + 2u);
  data->Append(disposal_and_blending);
  data->Append(base::span(full_data).subspan(kOffsetDisposalOp + 6u));

  decoder->SetData(data.get(), true);
  decoder->FrameCount();

  if (skia::IsRustyPngEnabled()) {
    // `SkiaImageDecoderBase` doesn't report an overall failure, unless *all*
    // frames fail.  This is by design - see
    // https://crbug.com/371592786#comment3.
    ASSERT_FALSE(decoder->Failed());
    EXPECT_EQ(decoder->FrameCount(), 2u);
  } else {
    ASSERT_TRUE(decoder->Failed());
  }
}

// This test verifies that the following situation does not invalidate the
// decoder:
// - Frame 0 is decoded progressively, but there's not enough data to fully
//   decode it.
// - The rest of the image data is received.
// - Frame X, with X > 0, and X does not depend on frame 0, is decoded.
// - Frame 0 is decoded.
// This is a tricky case since the decoder resets the png struct for each frame,
// and this test verifies that it does not break the decoding of frame 0, even
// though it already started in the first call.
TEST_P(AnimatedPNGTests, VerifySuccessfulFirstFrameDecodeAfterLaterFrame) {
  const char* png_file =
      "/images/resources/"
      "png-animated-three-independent-frames.png";
  auto decoder = CreatePNGDecoder();
  Vector<char> full_data = ReadFile(png_file);
  ASSERT_FALSE(full_data.empty());

  // 160u is a randomly chosen offset in the IDAT chunk of the first frame.
  const size_t kMiddleFirstFrame = 160u;
  scoped_refptr<SharedBuffer> data =
      SharedBuffer::Create(base::span(full_data).first(kMiddleFirstFrame));
  decoder->SetData(data.get(), false);

  ASSERT_EQ(1u, decoder->FrameCount());
  ASSERT_EQ(ImageFrame::kFramePartial,
            decoder->DecodeFrameBufferAtIndex(0)->GetStatus());

  decoder->SetData(SharedBuffer::Create(full_data), true);
  if (skia::IsRustyPngEnabled()) {
    // `SkPngRustCodec` cannot discover new frames when in the middle of an
    // incremental decode (see http://review.skia.org/913917).  To make
    // progress, we need to finish the previous decode.
    EXPECT_EQ(ImageFrame::kFrameComplete,
              decoder->DecodeFrameBufferAtIndex(0)->GetStatus());
  }
  ASSERT_EQ(3u, decoder->FrameCount());
  ASSERT_EQ(ImageFrame::kFrameComplete,
            decoder->DecodeFrameBufferAtIndex(1)->GetStatus());
  // The point is that this call does not decode frame 0, which it won't do if
  // it does not have it as its required previous frame.
  ASSERT_EQ(kNotFound,
            decoder->DecodeFrameBufferAtIndex(1)->RequiredPreviousFrameIndex());

  EXPECT_EQ(ImageFrame::kFrameComplete,
            decoder->DecodeFrameBufferAtIndex(0)->GetStatus());
  EXPECT_FALSE(decoder->Failed());
}

// If the decoder attempts to decode a non-first frame which is subset and
// independent, it needs to discard its png_struct so it can use a modified
// IHDR. Test this by comparing a decode of frame 1 after frame 0 to a decode
// of frame 1 without decoding frame 0.
TEST_P(AnimatedPNGTests, DecodeFromIndependentFrame) {
  const char* png_file =
      "/images/resources/"
      "png-animated-idat-part-of-animation.png";
  Vector<char> original_data = ReadFile(png_file);
  ASSERT_FALSE(original_data.empty());

  // This file almost fits the bill. Modify it to dispose frame 0, making
  // frame 1 independent.
  const size_t kDisposeOffset = 127u;
  auto data =
      SharedBuffer::Create(base::span(original_data).first(kDisposeOffset));
  // 1 Corresponds to APNG_DISPOSE_OP_BACKGROUND
  const char kOne = '\001';
  data->Append(base::span_from_ref(kOne));
  // No need to modify the blend op
  data->Append(base::span(original_data).subspan(kDisposeOffset + 1, 1u));
  // Modify the CRC
  png_byte crc[4];
  WriteUint32(2226670956, crc);
  data->Append(crc);
  data->Append(base::span(original_data).subspan(data->size()));
  ASSERT_EQ(original_data.size(), data->size());

  auto decoder = CreatePNGDecoder();
  decoder->SetData(data.get(), true);

  ASSERT_EQ(4u, decoder->FrameCount());
  ASSERT_FALSE(decoder->Failed());

  auto* frame = decoder->DecodeFrameBufferAtIndex(0);
  ASSERT_TRUE(frame);
  ASSERT_EQ(ImageFrame::kDisposeOverwriteBgcolor, frame->GetDisposalMethod());

  frame = decoder->DecodeFrameBufferAtIndex(1);
  ASSERT_TRUE(frame);
  ASSERT_FALSE(decoder->Failed());
  ASSERT_NE(gfx::Rect(decoder->Size()), frame->OriginalFrameRect());
  ASSERT_EQ(kNotFound, frame->RequiredPreviousFrameIndex());

  const auto hash = HashBitmap(frame->Bitmap());

  // Now decode starting from frame 1.
  decoder = CreatePNGDecoder();
  decoder->SetData(data.get(), true);

  frame = decoder->DecodeFrameBufferAtIndex(1);
  ASSERT_TRUE(frame);
  EXPECT_EQ(hash, HashBitmap(frame->Bitmap()));
}

// If the first frame is subset from IHDR (only allowed if the first frame is
// not the default image), the decoder has to destroy the png_struct it used
// for parsing so it can use a modified IHDR.
TEST_P(AnimatedPNGTests, SubsetFromIHDR) {
  const char* png_file =
      "/images/resources/"
      "png-animated-idat-not-part-of-animation.png";
  Vector<char> original_data = ReadFile(png_file);
  ASSERT_FALSE(original_data.empty());

  const size_t kFcTLOffset = 2519u;
  auto data =
      SharedBuffer::Create(base::span(original_data).first(kFcTLOffset));

  const size_t kFcTLSize = 38u;
  png_byte fc_tl[kFcTLSize];
  memcpy(fc_tl, original_data.data() + kFcTLOffset, kFcTLSize);
  // Modify to have a subset frame (yOffset 1, height 34 out of 35).
  WriteUint32(34, fc_tl + 16u);
  WriteUint32(1, fc_tl + 24u);
  WriteUint32(3972842751, fc_tl + 34u);
  data->Append(fc_tl);

  // Append the rest of the data.
  // Note: If PNGImageDecoder changes to reject an image with too many
  // rows, the fdAT data will need to be modified as well.
  data->Append(base::span(original_data)
                   .subspan(kFcTLOffset + kFcTLSize,
                            original_data.size() - data->size()));
  ASSERT_EQ(original_data.size(), data->size());

  // This will test both byte by byte and using the full data, and compare.
  TestByteByByteDecode(CreatePNGDecoder, data.get(), 1, kAnimationNone);
}

TEST_P(AnimatedPNGTests, Offset) {
  const char* png_file = "/images/resources/apng18.png";
  Vector<char> original_data = ReadFile(png_file);
  ASSERT_FALSE(original_data.empty());

  Vector<unsigned> baseline_hashes;
  scoped_refptr<SharedBuffer> original_data_buffer =
      SharedBuffer::Create(original_data);
  CreateDecodingBaseline(CreatePNGDecoder, original_data_buffer.get(),
                         &baseline_hashes);
  constexpr size_t kExpectedFrameCount = 13;
  ASSERT_EQ(kExpectedFrameCount, baseline_hashes.size());

  constexpr size_t kOffset = 37;
  char buffer[kOffset] = {};

  auto data = SharedBuffer::Create(buffer);
  data->Append(original_data);

  // Use the same defaults as CreatePNGDecoder, except use the (arbitrary)
  // non-zero offset.
  auto decoder = CreatePngImageDecoder(
      ImageDecoder::kAlphaNotPremultiplied, ImageDecoder::kDefaultBitDepth,
      ColorBehavior::kTransformToSRGB, ImageDecoder::kNoDecodedImageByteLimit,
      kOffset);
  decoder->SetData(data, true);
  ASSERT_EQ(kExpectedFrameCount, decoder->FrameCount());

  for (size_t i = 0; i < kExpectedFrameCount; ++i) {
    auto* frame = decoder->DecodeFrameBufferAtIndex(i);
    EXPECT_EQ(baseline_hashes[i], HashBitmap(frame->Bitmap()));
  }
}

TEST_P(AnimatedPNGTests, ExtraChunksBeforeIHDR) {
  const char* png_file = "/images/resources/apng18.png";
  Vector<char> original_data = ReadFile(png_file);
  ASSERT_FALSE(original_data.empty());

  Vector<unsigned> baseline_hashes;
  scoped_refptr<SharedBuffer> original_data_buffer =
      SharedBuffer::Create(original_data);
  CreateDecodingBaseline(CreatePNGDecoder, original_data_buffer.get(),
                         &baseline_hashes);
  constexpr size_t kExpectedFrameCount = 13;
  ASSERT_EQ(kExpectedFrameCount, baseline_hashes.size());

  constexpr size_t kPngSignatureSize = 8;
  auto data =
      SharedBuffer::Create(base::span(original_data).first(kPngSignatureSize));

  // Arbitrary chunk of data.
  constexpr size_t kExtraChunkSize = 13;
  constexpr png_byte kExtraChunk[kExtraChunkSize] = {
      0, 0, 0, 1, 't', 'R', 'c', 'N', 68, 82, 0, 87, 10};
  data->Append(kExtraChunk);

  // Append the rest of the data from the original.
  data->Append(base::span(original_data).subspan(kPngSignatureSize));
  ASSERT_EQ(original_data.size() + kExtraChunkSize, data->size());

  auto decoder = CreatePNGDecoder();
  decoder->SetData(data, true);

  if (skia::IsRustyPngEnabled()) {
    // https://www.w3.org/TR/2003/REC-PNG-20031110/#5ChunkOrdering says that the
    // IHDR chunk "shall be first". Rust `png` crate treats this situation as an
    // error in accordance with the spec.
    //
    // FWIW the `ExtraChunksBeforeIHDR` test was added for
    // https://crbug.com/40090523 and the test input was found by a fuzzer.
    // Reporting a failure seems like a valid way to handle such inputs
    // (as long as there are no heap buffer overflows or other memory safety
    // issues).
    EXPECT_EQ(0u, decoder->FrameCount());
    EXPECT_TRUE(decoder->Failed());
  } else {
    ASSERT_EQ(kExpectedFrameCount, decoder->FrameCount());
    for (size_t i = 0; i < kExpectedFrameCount; ++i) {
      auto* frame = decoder->DecodeFrameBufferAtIndex(i);
      EXPECT_EQ(baseline_hashes[i], HashBitmap(frame->Bitmap()));
    }
    EXPECT_FALSE(decoder->Failed());
  }
}

// Static PNG tests

using StaticPNGTests = PNGTests;
TEST_P(StaticPNGTests, repetitionCountTest) {
  TestRepetitionCount("/images/resources/png-simple.png", kAnimationNone);
}

TEST_P(StaticPNGTests, sizeTest) {
  TestSize("/images/resources/png-simple.png", gfx::Size(111, 29));
}

TEST_P(StaticPNGTests, MetaDataTest) {
  const size_t kExpectedFrameCount = 1;
  const base::TimeDelta kExpectedDuration;
  auto decoder =
      CreatePNGDecoderWithPngData("/images/resources/png-simple.png");
  EXPECT_EQ(kExpectedFrameCount, decoder->FrameCount());
  EXPECT_EQ(kExpectedDuration, decoder->FrameDurationAtIndex(0));
}

TEST_P(StaticPNGTests, RepetitionCountForPartialNonanimatedInput) {
  // IDAT begins at offset 85 and ends at offset 1295.
  const size_t kOffsetInMiddleOfIDAT = 200u;
  const bool kAllDataReceived = false;
  const char kTestFile[] = "/images/resources/png-simple.png";

  Vector<char> full_data = ReadFile(kTestFile);
  scoped_refptr<SharedBuffer> partial_data =
      SharedBuffer::Create(base::span(full_data).first(kOffsetInMiddleOfIDAT));

  std::unique_ptr<ImageDecoder> decoder = CreatePNGDecoder();
  decoder->SetData(partial_data.get(), kAllDataReceived);

  EXPECT_TRUE(decoder->IsSizeAvailable());
  EXPECT_EQ(kAnimationNone, decoder->RepetitionCount());
  EXPECT_EQ(1u, decoder->FrameCount());
}

// circle-trns-before-plte.png is of color type 2 (PNG_COLOR_TYPE_RGB) and has
// a tRNS chunk before a PLTE chunk. The image has an opaque blue circle on a
// transparent green background.
//
// The PNG specification version 1.2 says:
//   When present, the tRNS chunk must precede the first IDAT chunk, and must
//   follow the PLTE chunk, if any.
// Therefore, in the default libpng configuration (which defines the
// PNG_READ_OPT_PLTE_SUPPORTED macro), the tRNS chunk is considered invalid and
// ignored. However, png_get_valid(png, info, PNG_INFO_tRNS) still returns a
// nonzero value, so an application may call png_set_tRNS_to_alpha(png) and
// assume libpng's output has alpha, resulting in memory errors. See
// https://github.com/glennrp/libpng/issues/482.
//
// Since Chromium chooses to undefine PNG_READ_OPT_PLTE_SUPPORTED in
// pnglibconf.h, it is not affected by this potential bug. For extra assurance,
// this test decodes this image and makes sure there are no errors.
TEST_P(StaticPNGTests, ColorType2TrnsBeforePlte) {
  auto decoder = CreatePNGDecoderWithPngData(
      "/images/resources/circle-trns-before-plte.png");
  ASSERT_EQ(decoder->FrameCount(), 1u);
  ImageFrame* frame = decoder->DecodeFrameBufferAtIndex(0);
  ASSERT_TRUE(frame);
  ASSERT_EQ(frame->GetStatus(), ImageFrame::kFrameComplete);
  ASSERT_EQ(frame->GetPixelFormat(), ImageFrame::kN32);
#ifdef PNG_READ_OPT_PLTE_SUPPORTED
  // When the color type is not PNG_COLOR_TYPE_PALETTE, the PLTE chunk is
  // optional. If PNG_READ_OPT_PLTE_SUPPORTED is defined, libpng performs full
  // processing of an optional PLTE chunk. In particular, it checks if there is
  // a tRNS chunk before the PLTE chunk and ignores any such tRNS chunks.
  // Therefore the tRNS chunk in this image is ignored and the frame should not
  // have alpha.
  EXPECT_FALSE(frame->HasAlpha());
  // The background is opaque green.
  EXPECT_EQ(*frame->GetAddr(1, 1), SkPMColorSetARGB(0xFF, 0, 0xFF, 0));
#else
  // If PNG_READ_OPT_PLTE_SUPPORTED is not defined, libpng performs only minimum
  // processing of an optional PLTE chunk. In particular, it doesn't check if
  // there is a tRNS chunk before the PLTE chunk (which would make the tRNS
  // chunk invalid). Therefore the tRNS chunk in this image is considered valid
  // and the frame should have alpha.
  EXPECT_TRUE(frame->HasAlpha());
  // The background is transparent green.
  EXPECT_EQ(*frame->GetAddr(1, 1), SkPMColorSetARGB(0, 0, 0xFF, 0));
#endif
}

TEST_P(StaticPNGTests, InvalidIHDRChunk) {
  TestMissingDataBreaksDecoding("/images/resources/png-simple.png", 20u, 2u);
}

TEST_P(StaticPNGTests, ProgressiveDecoding) {
  TestProgressiveDecoding(&CreatePNGDecoder, "/images/resources/png-simple.png",
                          11u);
}

TEST_P(StaticPNGTests, ProgressiveDecodingContinuesAfterFullData) {
  TestProgressiveDecodingContinuesAfterFullData(
      "/images/resources/png-simple.png", 1000u);
}

struct PNGSample {
  String filename;
  String color_space;
  bool is_transparent;
  bool is_high_bit_depth;
  scoped_refptr<SharedBuffer> png_contents;
  Vector<float> expected_pixels;
};

static void TestHighBitDepthPNGDecoding(const PNGSample& png_sample,
                                        ImageDecoder* decoder) {
  scoped_refptr<SharedBuffer> png = png_sample.png_contents;
  ASSERT_TRUE(png.get());
  decoder->SetData(png.get(), true);
  ASSERT_TRUE(decoder->IsSizeAvailable());
  ASSERT_TRUE(decoder->IsDecodedSizeAvailable());

  gfx::Size size(2, 2);
  ASSERT_EQ(size, decoder->Size());
  ASSERT_EQ(size, decoder->DecodedSize());
  ASSERT_EQ(true, decoder->ImageIsHighBitDepth());

  ASSERT_TRUE(decoder->FrameIsReceivedAtIndex(0));
  ASSERT_EQ(size, decoder->FrameSizeAtIndex(0));

  ASSERT_EQ(1u, decoder->FrameCount());
  ASSERT_EQ(kAnimationNone, decoder->RepetitionCount());

  auto* frame = decoder->DecodeFrameBufferAtIndex(0);
  ASSERT_TRUE(frame);
  ASSERT_EQ(ImageFrame::kFrameComplete, frame->GetStatus());
  ASSERT_EQ(ImageFrame::kRGBA_F16, frame->GetPixelFormat());

  sk_sp<SkImage> image = frame->FinalizePixelsAndGetImage();
  ASSERT_TRUE(image);

  ASSERT_EQ(2, image->width());
  ASSERT_EQ(2, image->height());
  ASSERT_EQ(kRGBA_F16_SkColorType, image->colorType());

  // Readback pixels and convert color components from half float to float.
  SkImageInfo info =
      SkImageInfo::Make(2, 2, kRGBA_F16_SkColorType, kUnpremul_SkAlphaType,
                        image->refColorSpace());
  std::unique_ptr<uint8_t[]> decoded_pixels(
      new uint8_t[info.computeMinByteSize()]());
  ASSERT_TRUE(
      image->readPixels(info, decoded_pixels.get(), info.minRowBytes(), 0, 0));

  float decoded_pixels_float_32[16];
  ASSERT_TRUE(skcms_Transform(
      decoded_pixels.get(), skcms_PixelFormat_RGBA_hhhh,
      skcms_AlphaFormat_Unpremul, nullptr, decoded_pixels_float_32,
      skcms_PixelFormat_RGBA_ffff, skcms_AlphaFormat_Unpremul, nullptr, 4));

  Vector<float> expected_pixels = png_sample.expected_pixels;
  const float decoding_tolerance = 0.001;
  for (int i = 0; i < 16; i++) {
    if (fabs(decoded_pixels_float_32[i] - expected_pixels[i]) >
        decoding_tolerance) {
      FAIL() << "Pixel comparison failed. File: " << png_sample.filename
             << ", component index: " << i
             << ", actual: " << decoded_pixels_float_32[i]
             << ", expected: " << expected_pixels[i]
             << ", tolerance: " << decoding_tolerance;
    }
  }
}

static void FillPNGSamplesSourcePixels(Vector<PNGSample>& png_samples) {
  // Color components of opaque and transparent 16 bit PNG, read with libpng
  // in BigEndian and scaled to [0,1]. The values are read from non-interlaced
  // samples, but used for both interlaced and non-interlaced test cases.
  // The sample pngs were all created by color converting the 8 bit sRGB source
  // in Adobe Photoshop 18. The only exception is e-sRGB test case, for which
  // Adobe software created a non-matching color profile (see crbug.com/874939).
  // Hence, SkEncoder was used to generate the e-sRGB file (see the skia fiddle
  // here: https://fiddle.skia.org/c/17beedfd66dac1ec930f0c414c50f847).
  static const Vector<float> source_pixels_opaque_srgb = {
      0.4986953536, 0.5826657511, 0.7013199054, 1,   // Top left pixel
      0.907988098,  0.8309605554, 0.492011902,  1,   // Top right pixel
      0.6233157855, 0.9726558328, 0.9766536965, 1,   // Bottom left pixel
      0.8946517128, 0.9663080797, 0.9053025101, 1};  // Bottom right pixel
  static const Vector<float> source_pixels_opaque_adobe_rgb = {
      0.4448004883, 0.5216296635, 0.6506294347, 1,   // Top left pixel
      0.8830548562, 0.7978179599, 0.4323186084, 1,   // Top right pixel
      0.6841992828, 0.9704280156, 0.9711299306, 1,   // Bottom left pixel
      0.8874799725, 0.96099794,   0.8875715267, 1};  // Bottom right pixel
  static const Vector<float> source_pixels_opaque_p3 = {
      0.515648127,  0.5802243076, 0.6912489509, 1,   // Top left pixel
      0.8954146639, 0.8337987335, 0.5691767758, 1,   // Top right pixel
      0.772121767,  0.9671625849, 0.973510338,  1,   // Bottom left pixel
      0.9118944076, 0.9645685512, 0.9110704204, 1};  // Bottom right pixel
  static const Vector<float> source_pixels_opaque_e_srgb = {
      0.6977539062, 0.5839843750, 0.4978027344, 1,   // Top left pixel
      0.4899902344, 0.8310546875, 0.9096679688, 1,   // Top right pixel
      0.9760742188, 0.9721679688, 0.6230468750, 1,   // Bottom left pixel
      0.9057617188, 0.9643554688, 0.8940429688, 1};  // Bottom right pixel
  static const Vector<float> source_pixels_opaque_prophoto = {
      0.5032883192, 0.5191271839, 0.6309147784, 1,   // Top left pixel
      0.8184176394, 0.8002899214, 0.5526970321, 1,   // Top right pixel
      0.842526894,  0.945616846,  0.9667048142, 1,   // Bottom left pixel
      0.9119554437, 0.9507133593, 0.9001754788, 1};  // Bottom right pixel
  static const Vector<float> source_pixels_opaque_rec2020 = {
      0.5390554665, 0.5766842145, 0.6851758602, 1,   // Top left pixel
      0.871061265,  0.831326772,  0.5805294881, 1,   // Top right pixel
      0.8386205844, 0.9599603265, 0.9727168688, 1,   // Bottom left pixel
      0.9235217823, 0.9611200122, 0.9112840467, 1};  // Bottom right pixel

  static const Vector<float> source_pixels_transparent_srgb = {
      0.3733272297,  0.4783093004, 0.6266422522, 0.8,   // Top left pixel
      0.8466468299,  0.7182879377, 0.153322652,  0.6,   // Top right pixel
      0.05831998169, 0.9316395819, 0.9416495003, 0.4,   // Bottom left pixel
      0.4733043412,  0.8316319524, 0.5266346227, 0.2};  // Bottom right pixel
  static const Vector<float> source_pixels_transparent_adobe_rgb = {
      0.305943389,  0.4019836728, 0.5632867933,  0.8,   // Top left pixel
      0.8051117723, 0.6630197604, 0.05374227512, 0.6,   // Top right pixel
      0.210482948,  0.926115816,  0.9278248264,  0.4,   // Bottom left pixel
      0.4374456397, 0.8050812543, 0.4379644465,  0.2};  // Bottom right pixel
  static const Vector<float> source_pixels_transparent_p3 = {
      0.3945372702, 0.475257496,  0.6140383001, 0.8,   // Top left pixel
      0.8257114519, 0.7230182345, 0.2819256886, 0.6,   // Top right pixel
      0.4302738994, 0.9179064622, 0.933806363,  0.4,   // Bottom left pixel
      0.5595330739, 0.8228122377, 0.5554436561, 0.2};  // Bottom right pixel
  static const Vector<float> source_pixels_transparent_e_srgb = {
      0.6230468750, 0.4782714844, 0.3723144531, 0.8,   // Top left pixel
      0.1528320312, 0.7172851562, 0.8466796875, 0.6,   // Top right pixel
      0.9409179688, 0.9331054688, 0.0588073730, 0.4,   // Bottom left pixel
      0.5253906250, 0.8310546875, 0.4743652344, 0.2};  // Bottom right pixel
  static const Vector<float> source_pixels_transparent_prophoto = {
      0.379064622,  0.3988708324, 0.5386282139, 0.8,   // Top left pixel
      0.6973525597, 0.6671396963, 0.2544289311, 0.6,   // Top right pixel
      0.6063477531, 0.864103151,  0.9168078126, 0.4,   // Bottom left pixel
      0.5598077363, 0.7536278325, 0.5009384298, 0.2};  // Bottom right pixel
  static const Vector<float> source_pixels_transparent_rec2020 = {
      0.4237735561, 0.4708323796, 0.6064698253, 0.8,   // Top left pixel
      0.7851224537, 0.7188677806, 0.3008468757, 0.6,   // Top right pixel
      0.5965819791, 0.8999618524, 0.9318532082, 0.4,   // Bottom left pixel
      0.6176699474, 0.805600061,  0.5565117876, 0.2};  // Bottom right pixel

  for (PNGSample& png_sample : png_samples) {
    if (png_sample.color_space == "sRGB") {
      png_sample.expected_pixels = png_sample.is_transparent
                                       ? source_pixels_transparent_srgb
                                       : source_pixels_opaque_srgb;
    } else if (png_sample.color_space == "AdobeRGB") {
      png_sample.expected_pixels = png_sample.is_transparent
                                       ? source_pixels_transparent_adobe_rgb
                                       : source_pixels_opaque_adobe_rgb;
    } else if (png_sample.color_space == "DisplayP3") {
      png_sample.expected_pixels = png_sample.is_transparent
                                       ? source_pixels_transparent_p3
                                       : source_pixels_opaque_p3;
    } else if (png_sample.color_space == "e-sRGB") {
      png_sample.expected_pixels = png_sample.is_transparent
                                       ? source_pixels_transparent_e_srgb
                                       : source_pixels_opaque_e_srgb;
    } else if (png_sample.color_space == "ProPhoto") {
      png_sample.expected_pixels = png_sample.is_transparent
                                       ? source_pixels_transparent_prophoto
                                       : source_pixels_opaque_prophoto;
    } else if (png_sample.color_space == "Rec2020") {
      png_sample.expected_pixels = png_sample.is_transparent
                                       ? source_pixels_transparent_rec2020
                                       : source_pixels_opaque_rec2020;
    } else {
      NOTREACHED();
    }
  }
}

static Vector<PNGSample> GetPNGSamplesInfo(bool include_8bit_pngs) {
  Vector<PNGSample> png_samples;
  Vector<String> interlace_status = {"", "_interlaced"};
  Vector<String> color_spaces = {"sRGB",   "AdobeRGB", "DisplayP3",
                                 "e-sRGB", "ProPhoto", "Rec2020"};
  Vector<String> alpha_status = {"_opaque", "_transparent"};

  for (String color_space : color_spaces) {
    for (String alpha : alpha_status) {
      PNGSample png_sample;
      StringBuilder filename;
      filename.Append("_");
      filename.Append(color_space);
      filename.Append(alpha);
      filename.Append(".png");
      png_sample.filename = filename.ToString();
      png_sample.color_space = color_space;
      png_sample.is_transparent = (alpha == "_transparent");

      for (String interlace : interlace_status) {
        PNGSample high_bit_depth_sample(png_sample);
        high_bit_depth_sample.filename =
            "2x2_16bit" + interlace + high_bit_depth_sample.filename;
        high_bit_depth_sample.is_high_bit_depth = true;
        png_samples.push_back(high_bit_depth_sample);
      }
      if (include_8bit_pngs) {
        PNGSample regular_bit_depth_sample(png_sample);
        regular_bit_depth_sample.filename =
            "2x2_8bit" + regular_bit_depth_sample.filename;
        regular_bit_depth_sample.is_high_bit_depth = false;
        png_samples.push_back(regular_bit_depth_sample);
      }
    }
  }

  return png_samples;
}

TEST_P(StaticPNGTests, DecodeHighBitDepthPngToHalfFloat) {
  const bool include_8bit_pngs = false;
  Vector<PNGSample> png_samples = GetPNGSamplesInfo(include_8bit_pngs);
  FillPNGSamplesSourcePixels(png_samples);
  String path = "/images/resources/png-16bit/";
  for (PNGSample& png_sample : png_samples) {
    SCOPED_TRACE(testing::Message()
                 << "Testing '" << png_sample.filename << "'");
    String full_path = path + png_sample.filename;
    png_sample.png_contents = ReadFileToSharedBuffer(full_path);
    auto decoder = Create16BitPNGDecoder();
    TestHighBitDepthPNGDecoding(png_sample, decoder.get());
  }
}

TEST_P(StaticPNGTests, ImageIsHighBitDepth) {
  const bool include_8bit_pngs = true;
  Vector<PNGSample> png_samples = GetPNGSamplesInfo(include_8bit_pngs);
  gfx::Size size(2, 2);

  String path = "/images/resources/png-16bit/";
  for (PNGSample& png_sample : png_samples) {
    String full_path = path + png_sample.filename;
    png_sample.png_contents = ReadFileToSharedBuffer(full_path);
    ASSERT_TRUE(png_sample.png_contents.get());

    std::unique_ptr<ImageDecoder> decoders[] = {CreatePNGDecoder(),
                                                Create16BitPNGDecoder()};
    for (auto& decoder : decoders) {
      decoder->SetData(png_sample.png_contents.get(), true);
      ASSERT_TRUE(decoder->IsSizeAvailable());
      ASSERT_TRUE(decoder->IsDecodedSizeAvailable());
      ASSERT_EQ(size, decoder->Size());
      ASSERT_EQ(size, decoder->DecodedSize());
      ASSERT_EQ(png_sample.is_high_bit_depth, decoder->ImageIsHighBitDepth());
    }
  }
}

TEST_P(PNGTests, VerifyFrameCompleteBehavior) {
  struct {
    const char* name;
    size_t expected_frame_count;
    size_t offset_in_first_frame;
  } g_recs[] = {
      {"/images/resources/"
       "png-animated-three-independent-frames.png",
       3u, 150u},
      {"/images/resources/"
       "png-animated-idat-part-of-animation.png",
       4u, 160u},

      {"/images/resources/png-simple.png", 1u, 700u},
      {"/images/resources/gracehopper.png", 1u, 40000u},
  };
  for (const auto& rec : g_recs) {
    Vector<char> full_data = ReadFile(rec.name);

    // Create with enough data for part of the first frame.
    auto decoder = CreatePNGDecoder();
    auto data = SharedBuffer::Create(
        base::span(full_data).first(rec.offset_in_first_frame));
    decoder->SetData(data.get(), false);

    EXPECT_FALSE(decoder->FrameIsReceivedAtIndex(0));

    // Parsing the size is not enough to mark the frame as complete.
    EXPECT_TRUE(decoder->IsSizeAvailable());
    EXPECT_FALSE(decoder->FrameIsReceivedAtIndex(0));

    const auto partial_frame_count = decoder->FrameCount();
    EXPECT_EQ(1u, partial_frame_count);

    // Frame is not complete, even after decoding partially.
    EXPECT_FALSE(decoder->FrameIsReceivedAtIndex(0));
    auto* frame = decoder->DecodeFrameBufferAtIndex(0);
    ASSERT_TRUE(frame);
    EXPECT_NE(ImageFrame::kFrameComplete, frame->GetStatus());
    EXPECT_FALSE(decoder->FrameIsReceivedAtIndex(0));

    decoder->SetData(SharedBuffer::Create(full_data), true);

    // With full data, parsing the size still does not mark a frame as complete
    // for animated images.  Except that SkiaImageDecoderBase knows that
    // IsAllDataReceived means that all frames have been received.
    EXPECT_TRUE(decoder->IsSizeAvailable());
    if ((rec.expected_frame_count > 1) && !skia::IsRustyPngEnabled()) {
      EXPECT_FALSE(decoder->FrameIsReceivedAtIndex(0));
    } else {
      EXPECT_TRUE(decoder->FrameIsReceivedAtIndex(0));
    }

    if (skia::IsRustyPngEnabled()) {
      // `SkPngRustCodec` cannot discover new frames when in the middle of an
      // incremental decode (see http://review.skia.org/913917).  To make
      // progress and discover additional frames, we need to finish the previous
      // decode.
      ASSERT_EQ(1u, decoder->FrameCount());
      frame = decoder->DecodeFrameBufferAtIndex(0);
      ASSERT_TRUE(frame);
      EXPECT_EQ(ImageFrame::kFrameComplete, frame->GetStatus());
    }

    const auto frame_count = decoder->FrameCount();
    ASSERT_EQ(rec.expected_frame_count, frame_count);

    // After parsing (the full file), all frames are complete.
    for (size_t i = 0; i < frame_count; ++i) {
      EXPECT_TRUE(decoder->FrameIsReceivedAtIndex(i));
    }

    frame = decoder->DecodeFrameBufferAtIndex(0);
    ASSERT_TRUE(frame);
    EXPECT_EQ(ImageFrame::kFrameComplete, frame->GetStatus());
    EXPECT_TRUE(decoder->FrameIsReceivedAtIndex(0));
  }
}

TEST_P(PNGTests, sizeMayOverflow) {
  auto decoder =
      CreatePNGDecoderWithPngData("/images/resources/crbug702934.png");
  EXPECT_FALSE(decoder->IsSizeAvailable());
  EXPECT_TRUE(decoder->Failed());
}

TEST_P(PNGTests, truncated) {
  auto decoder =
      CreatePNGDecoderWithPngData("/images/resources/crbug807324.png");

  // An update to libpng (without using the libpng-provided workaround)
  // resulted in truncating this image. It has no transparency, so no pixel
  // should be transparent.
  auto* frame = decoder->DecodeFrameBufferAtIndex(0);
  auto size = decoder->Size();
  for (int i = 0; i < size.width(); ++i) {
    for (int j = 0; j < size.height(); ++j) {
      ASSERT_NE(SK_ColorTRANSPARENT, *frame->GetAddr(i, j));
    }
  }
}

TEST_P(PNGTests, crbug827754) {
  const char* png_file = "/images/resources/crbug827754.png";
  scoped_refptr<SharedBuffer> data = ReadFileToSharedBuffer(png_file);
  ASSERT_TRUE(data);

  auto decoder = CreatePNGDecoder();
  decoder->SetData(data.get(), true);
  auto* frame = decoder->DecodeFrameBufferAtIndex(0);
  ASSERT_TRUE(frame);
  ASSERT_FALSE(decoder->Failed());
}

TEST_P(PNGTests, cicp) {
  const char* png_file = "/images/resources/cicp_pq.png";
  scoped_refptr<SharedBuffer> data = ReadFileToSharedBuffer(png_file);
  ASSERT_TRUE(data);

  auto decoder = CreatePNGDecoder();
  decoder->SetData(data.get(), true);
  auto* frame = decoder->DecodeFrameBufferAtIndex(0);
  ASSERT_TRUE(frame);
  ASSERT_FALSE(decoder->Failed());
  ASSERT_TRUE(decoder->HasEmbeddedColorProfile());
  ColorProfileTransform* transform = decoder->ColorTransform();
  ASSERT_TRUE(transform);  // Guaranteed by `HasEmbeddedColorProfile`.
  const skcms_ICCProfile* png_profile = transform->SrcProfile();
  ASSERT_TRUE(png_profile);
  EXPECT_TRUE(skcms_TransferFunction_isPQish(&png_profile->trc[0].parametric));
}

TEST_P(PNGTests, IgnoringColorProfile) {
  const char* png_file = "/images/resources/cicp_pq.png";
  scoped_refptr<SharedBuffer> data = ReadFileToSharedBuffer(png_file);
  ASSERT_TRUE(data);

  auto decoder = CreatePNGDecoder(ImageDecoder::kAlphaNotPremultiplied,
                                  ColorBehavior::kIgnore);
  decoder->SetData(data.get(), true);
  auto* frame = decoder->DecodeFrameBufferAtIndex(0);
  ASSERT_TRUE(frame);
  ASSERT_FALSE(decoder->Failed());
  ASSERT_FALSE(decoder->HasEmbeddedColorProfile());
}

TEST_P(PNGTests, HDRMetadata) {
  const char* png_file = "/images/resources/cicp_pq.png";
  scoped_refptr<SharedBuffer> data = ReadFileToSharedBuffer(png_file);
  ASSERT_TRUE(data);

  auto decoder = CreatePNGDecoder();
  decoder->SetData(data.get(), true);
  auto* frame = decoder->DecodeFrameBufferAtIndex(0);
  ASSERT_TRUE(frame);
  ASSERT_FALSE(decoder->Failed());
  const std::optional<gfx::HDRMetadata> hdr_metadata =
      decoder->GetHDRMetadata();

  // TODO(https://crbug.com/376550658): Add support for `cLLI` and `mDCV` chunks
  // to Rust png.
  if (skia::IsRustyPngEnabled()) {
    ASSERT_FALSE(hdr_metadata);
    GTEST_SKIP() << "SkPngRustCodec doesn't yet support cLLI nor mDCV chunks";
  }
  ASSERT_TRUE(hdr_metadata);

  ASSERT_TRUE(hdr_metadata->cta_861_3);
  EXPECT_EQ(hdr_metadata->cta_861_3->max_content_light_level, 4000u);
  EXPECT_EQ(hdr_metadata->cta_861_3->max_frame_average_light_level, 2627u);

  ASSERT_TRUE(hdr_metadata->smpte_st_2086);
  EXPECT_FLOAT_EQ(hdr_metadata->smpte_st_2086->primaries.fRX, .680f);
  EXPECT_FLOAT_EQ(hdr_metadata->smpte_st_2086->primaries.fRY, .320f);
  EXPECT_FLOAT_EQ(hdr_metadata->smpte_st_2086->primaries.fGX, .265f);
  EXPECT_FLOAT_EQ(hdr_metadata->smpte_st_2086->primaries.fGY, .690f);
  EXPECT_FLOAT_EQ(hdr_metadata->smpte_st_2086->primaries.fBX, .150f);
  EXPECT_FLOAT_EQ(hdr_metadata->smpte_st_2086->primaries.fBY, .060f);
  EXPECT_FLOAT_EQ(hdr_metadata->smpte_st_2086->primaries.fWX, .3127f);
  EXPECT_FLOAT_EQ(hdr_metadata->smpte_st_2086->primaries.fWY, .3290f);
  EXPECT_FLOAT_EQ(hdr_metadata->smpte_st_2086->luminance_max, 5000.f);
  EXPECT_FLOAT_EQ(hdr_metadata->smpte_st_2086->luminance_min, .01f);
}

TEST_P(AnimatedPNGTests, TrnsMeansAlpha) {
  const char* png_file =
      "/images/resources/"
      "png-animated-idat-part-of-animation.png";
  auto decoder = CreatePNGDecoderWithPngData(png_file);
  auto* frame = decoder->DecodeFrameBufferAtIndex(0);
  ASSERT_TRUE(frame->HasAlpha());
}

// This test is based on the test suite shared at
// https://philip.html5.org/tests/apng/tests.html#apng-dispose-op-none-basic
//
// To some extent this test duplicates `Codec_apng_dispose_op_none_basic` from
// Skia, but it also covers some additional aspects:
//
// * It covers `blink::PNGImageDecoder`
// * It covers additional `SkPngRustCodec` / `SkiaImageDecoderBase` aspects:
//     - `FrameIsReceivedAtIndex(2)` depends on recognizing `IsAllDataReceived`
//       at Blink layer, in `SkiaImageDecoderBase`
//     - Managing frame buffers, dispose ops, etc is also handled at Blink
//       layer (although this test provides only cursory coverage of this
//       aspect, because the test image uses only simple dispose ops and blend
//       ops).
TEST_P(AnimatedPNGTests, ApngTestSuiteDisposeOpNoneBasic) {
  const char* png_file =
      "/images/resources/"
      "apng-test-suite-dispose-op-none-basic.png";
  auto decoder = CreatePNGDecoderWithPngData(png_file);

  // At this point the decoder should have metadata for all 3 frames and should
  // realize that the input is complete (and therefore the data for all frames
  // is available).
  wtf_size_t frame_count = decoder->FrameCount();
  EXPECT_EQ(3u, decoder->FrameCount());
  EXPECT_TRUE(decoder->FrameIsReceivedAtIndex(0));
  EXPECT_TRUE(decoder->FrameIsReceivedAtIndex(1));
  EXPECT_TRUE(decoder->FrameIsReceivedAtIndex(2));

  // Decode the frames to see if the final result is green.
  for (wtf_size_t i = 0; i < frame_count; i++) {
    SCOPED_TRACE(testing::Message()
                 << "Testing DecodeFrameBufferAtIndex(" << i << ")");
    auto* frame = decoder->DecodeFrameBufferAtIndex(i);
    ASSERT_TRUE(frame);
    ASSERT_FALSE(decoder->Failed());
    SkColor actualColor = frame->Bitmap().getColor(0, 0);
    if (i == 0) {
      EXPECT_EQ(SkColorGetA(actualColor), 0xFFu);
      EXPECT_GE(SkColorGetR(actualColor), 0xFEu);
      EXPECT_EQ(SkColorGetG(actualColor), 0x00u);
      EXPECT_EQ(SkColorGetB(actualColor), 0x00u);
    } else if ((i == 1) || (i == 2)) {
      EXPECT_EQ(SkColorGetA(actualColor), 0xFFu);
      EXPECT_EQ(SkColorGetR(actualColor), 0x00u);
      EXPECT_GE(SkColorGetG(actualColor), 0xFEu);
      EXPECT_EQ(SkColorGetB(actualColor), 0x00u);
    }
  }
  EXPECT_FALSE(decoder->Failed());
}

TEST_P(PNGTests, CriticalPrivateChunkBeforeIHDR) {
  auto decoder = CreatePNGDecoder();
  scoped_refptr<SharedBuffer> data = ReadFileToSharedBuffer(
      kDecodersTestingDir, "private-critical-chunk-before-ihdr.png");
  EXPECT_FALSE(data->empty());
  decoder->SetData(data.get(), true);
  EXPECT_FALSE(decoder->IsSizeAvailable());
  EXPECT_TRUE(decoder->Failed());
}

// Regression tests for https://crbug.com/406054655
TEST_P(PNGTests, MalformedPlteOrTrnsChunks) {
  // See https://crbug.com/406054655#comment7 for description of the test files.
  std::array<const char*, 4> kTestFiles = {
      "basn3p01-based-long-plte.png",
      "basn3p01-based-long-trns.png",
      "basn3p01-based-long2-trns.png",
      "basn3p01-based-ok.png",
  };
  for (const auto& kTestFile : kTestFiles) {
    SCOPED_TRACE(testing::Message() << "Testing '" << kTestFile << "'");
    scoped_refptr<SharedBuffer> data =
        ReadFileToSharedBuffer(kDecodersTestingDir, kTestFile);
    EXPECT_FALSE(data->empty());
    auto decoder = CreatePNGDecoder();
    decoder->SetData(data.get(), true);
    const ImageFrame* frame = decoder->DecodeFrameBufferAtIndex(0);
    if (!decoder->Failed()) {
      EXPECT_EQ(1u, decoder->FrameCount());
      EXPECT_EQ(frame->GetStatus(), ImageFrame::kFrameComplete);
    }
  }
}

#if BUILDFLAG(SKIA_BUILD_RUST_PNG)
INSTANTIATE_TEST_SUITE_P(RustEnabled,
                         AnimatedPNGTests,
                         ::testing::Values(RustFeatureState::kRustEnabled));
INSTANTIATE_TEST_SUITE_P(RustEnabled,
                         PNGTests,
                         ::testing::Values(RustFeatureState::kRustEnabled));
INSTANTIATE_TEST_SUITE_P(RustEnabled,
                         StaticPNGTests,
                         ::testing::Values(RustFeatureState::kRustEnabled));
#endif

INSTANTIATE_TEST_SUITE_P(RustDisabled,
                         AnimatedPNGTests,
                         ::testing::Values(RustFeatureState::kRustDisabled));
INSTANTIATE_TEST_SUITE_P(RustDisabled,
                         PNGTests,
                         ::testing::Values(RustFeatureState::kRustDisabled));
INSTANTIATE_TEST_SUITE_P(RustDisabled,
                         StaticPNGTests,
                         ::testing::Values(RustFeatureState::kRustDisabled));

#if BUILDFLAG(IS_COBALT)
scoped_refptr<SharedBuffer> EncodeTestPng(
    int width,
    int height,
    int color_type,
    bool interlaced,
    const Vector<uint8_t>& pixel_data,
    const Vector<png_color>& palette = {},
    int bit_depth = 8,
    const Vector<uint8_t>& trans_alpha = {}) {
  png_structp png =
      png_create_write_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
  CHECK(png);
  png_infop info = png_create_info_struct(png);
  CHECK(info);

  scoped_refptr<SharedBuffer> encoded = SharedBuffer::Create();
  auto write_fn = [](png_structp png_ptr, png_bytep data, png_size_t length) {
    auto* out = static_cast<SharedBuffer*>(png_get_io_ptr(png_ptr));
    out->Append(base::span(reinterpret_cast<const char*>(data), length));
  };
  auto flush_fn = [](png_structp) {};
  png_set_write_fn(png, encoded.get(), write_fn, flush_fn);

  png_set_IHDR(png, info, static_cast<png_uint_32>(width),
               static_cast<png_uint_32>(height), bit_depth, color_type,
               interlaced ? PNG_INTERLACE_ADAM7 : PNG_INTERLACE_NONE,
               PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
  if (color_type == PNG_COLOR_TYPE_PALETTE) {
    CHECK(!palette.empty());
    png_set_PLTE(png, info, palette.data(), static_cast<int>(palette.size()));
  }
  if (!trans_alpha.empty()) {
    CHECK_EQ(color_type, PNG_COLOR_TYPE_PALETTE);
    png_set_tRNS(png, info, const_cast<png_bytep>(trans_alpha.data()),
                 static_cast<int>(trans_alpha.size()), nullptr);
  }
  png_write_info(png, info);

  const size_t channels = (color_type == PNG_COLOR_TYPE_RGB)          ? 3u
                          : (color_type == PNG_COLOR_TYPE_GRAY_ALPHA) ? 2u
                                                                      : 1u;
  const size_t bits_per_pixel = channels * static_cast<size_t>(bit_depth);
  const size_t row_bytes =
      (static_cast<size_t>(width) * bits_per_pixel + 7u) / 8u;
  Vector<png_bytep> rows(height);
  for (int y = 0; y < height; ++y) {
    rows[y] = const_cast<png_bytep>(pixel_data.data() + y * row_bytes);
  }
  png_write_image(png, rows.data());
  png_write_end(png, nullptr);
  png_destroy_write_struct(&png, &info);

  return encoded;
}

scoped_refptr<SharedBuffer> RewritePngWithoutHdrMetadata(
    const Vector<char>& png_bytes,
    bool keep_cicp,
    std::optional<std::pair<uint8_t, uint32_t>> cicp_transfer_and_crc =
        std::nullopt) {
  constexpr size_t kPngSignatureSize = 8u;
  CHECK_GE(png_bytes.size(), kPngSignatureSize);
  scoped_refptr<SharedBuffer> out =
      SharedBuffer::Create(base::span(png_bytes).first(kPngSignatureSize));
  size_t pos = kPngSignatureSize;
  bool saw_cicp = false;
  while (pos + 12u <= png_bytes.size()) {
    const auto* chunk =
        reinterpret_cast<const png_byte*>(png_bytes.data() + pos);
    const size_t len = png_get_uint_32(chunk);
    CHECK_LE(len, png_bytes.size() - pos - 12u);
    const size_t total = 12u + len;
    const auto* type = reinterpret_cast<const char*>(chunk + 4u);
    if (std::memcmp(type, "cLLI", 4u) == 0 ||
        std::memcmp(type, "mDCV", 4u) == 0) {
      pos += total;
      continue;
    }
    if (std::memcmp(type, "cICP", 4u) == 0) {
      saw_cicp = true;
      if (!keep_cicp) {
        pos += total;
        continue;
      }
      if (cicp_transfer_and_crc.has_value()) {
        CHECK_EQ(len, 4u);
        png_byte patched[16];
        std::memcpy(patched, chunk, sizeof(patched));
        // cICP layout: [primaries, transfer, matrix, full_range] at
        // bytes 8..11.
        patched[9] = cicp_transfer_and_crc->first;
        WriteUint32(cicp_transfer_and_crc->second, patched + 12u);
        out->Append(patched);
        pos += total;
        continue;
      }
    }
    out->Append(base::span(png_bytes).subspan(pos, total));
    pos += total;
  }
  CHECK_EQ(pos, png_bytes.size());
  CHECK(saw_cicp);
  return out;
}

template <typename GetRefColorFn>
void VerifyFullRangeYuvMatchesRgb(const uint8_t* y_plane,
                                  size_t y_stride,
                                  const uint8_t* u_plane,
                                  size_t u_stride,
                                  const uint8_t* v_plane,
                                  size_t v_stride,
                                  const gfx::Size& size,
                                  GetRefColorFn get_ref_color,
                                  int max_channel_diff) {
  for (int y = 0; y < size.height(); ++y) {
    for (int x = 0; x < size.width(); ++x) {
      const double yv = y_plane[static_cast<size_t>(y) * y_stride + x];
      const double uv =
          u_plane[static_cast<size_t>(y / 2) * u_stride + (x / 2)] - 128.0;
      const double vv =
          v_plane[static_cast<size_t>(y / 2) * v_stride + (x / 2)] - 128.0;
      const int rec_r =
          std::clamp(static_cast<int>(std::lround(yv + 1.402 * vv)), 0, 255);
      const int rec_g = std::clamp(
          static_cast<int>(std::lround(yv - 0.344136 * uv - 0.714136 * vv)), 0,
          255);
      const int rec_b =
          std::clamp(static_cast<int>(std::lround(yv + 1.772 * uv)), 0, 255);

      const SkColor ref = get_ref_color(x, y);
      EXPECT_NEAR(rec_r, static_cast<int>(SkColorGetR(ref)), max_channel_diff)
          << "R mismatch at (" << x << "," << y << ")";
      EXPECT_NEAR(rec_g, static_cast<int>(SkColorGetG(ref)), max_channel_diff)
          << "G mismatch at (" << x << "," << y << ")";
      EXPECT_NEAR(rec_b, static_cast<int>(SkColorGetB(ref)), max_channel_diff)
          << "B mismatch at (" << x << "," << y << ")";
    }
  }
}

scoped_refptr<SharedBuffer> EncodeTestRgbPng(int width,
                                             int height,
                                             bool interlaced,
                                             const Vector<uint8_t>& rgb_data) {
  return EncodeTestPng(width, height, PNG_COLOR_TYPE_RGB, interlaced, rgb_data);
}

void VerifyPngDecodeToYuvMatchesRgba(scoped_refptr<SharedBuffer> data,
                                     int max_channel_diff,
                                     wtf_size_t extra_stride_padding = 0) {
  // Reference RGBA decode (without toggling FeatureList so callers running
  // TaskEnvironment do not hit TSAN FeatureList mutation races).
  SkBitmap rgba_bitmap;
  {
    auto rgba_decoder = std::make_unique<PNGImageDecoder>(
        ImageDecoder::kAlphaPremultiplied, ImageDecoder::kDefaultBitDepth,
        ColorBehavior::kTag, ImageDecoder::kNoDecodedImageByteLimit);
    rgba_decoder->SetData(data.get(), /*all_data_received=*/true);
    ImageFrame* frame = rgba_decoder->DecodeFrameBufferAtIndex(0);
    ASSERT_TRUE(frame);
    ASSERT_EQ(ImageFrame::kFrameComplete, frame->GetStatus());
    rgba_bitmap = frame->Bitmap();
  }

  // YUV 4:2:0 decode (with feature enabled).
  auto yuv_decoder = std::make_unique<PNGImageDecoder>(
      ImageDecoder::kAlphaPremultiplied, ImageDecoder::kDefaultBitDepth,
      ColorBehavior::kTag, ImageDecoder::kNoDecodedImageByteLimit);
  yuv_decoder->SetData(data.get(), /*all_data_received=*/true);
  ASSERT_TRUE(yuv_decoder->IsSizeAvailable());
  ASSERT_TRUE(yuv_decoder->CanDecodeToYUV());
  EXPECT_EQ(cc::YUVSubsampling::k420, yuv_decoder->GetYUVSubsampling());
  EXPECT_EQ(SkYUVColorSpace::kJPEG_Full_SkYUVColorSpace,
            yuv_decoder->GetYUVColorSpace());

  const gfx::Size size = yuv_decoder->Size();
  const gfx::Size y_size = yuv_decoder->DecodedYUVSize(cc::YUVIndex::kY);
  const gfx::Size u_size = yuv_decoder->DecodedYUVSize(cc::YUVIndex::kU);
  const gfx::Size v_size = yuv_decoder->DecodedYUVSize(cc::YUVIndex::kV);
  EXPECT_EQ(size, y_size);
  EXPECT_EQ(gfx::Size((size.width() + 1) / 2, (size.height() + 1) / 2), u_size);
  EXPECT_EQ(u_size, v_size);

  wtf_size_t row_bytes[3] = {
      yuv_decoder->DecodedYUVWidthBytes(cc::YUVIndex::kY) +
          extra_stride_padding,
      yuv_decoder->DecodedYUVWidthBytes(cc::YUVIndex::kU) +
          extra_stride_padding,
      yuv_decoder->DecodedYUVWidthBytes(cc::YUVIndex::kV) +
          extra_stride_padding,
  };
  const size_t y_bytes = static_cast<size_t>(row_bytes[0]) * y_size.height();
  const size_t u_bytes = static_cast<size_t>(row_bytes[1]) * u_size.height();
  const size_t v_bytes = static_cast<size_t>(row_bytes[2]) * v_size.height();
  auto plane_storage = std::make_unique<uint8_t[]>(y_bytes + u_bytes + v_bytes);
  memset(plane_storage.get(), 0xA5, y_bytes + u_bytes + v_bytes);
  void* planes[3] = {
      plane_storage.get(),
      plane_storage.get() + y_bytes,
      plane_storage.get() + y_bytes + u_bytes,
  };
  yuv_decoder->SetImagePlanes(
      std::make_unique<ImagePlanes>(planes, row_bytes, kGray_8_SkColorType));
  yuv_decoder->DecodeToYUV();
  ASSERT_FALSE(yuv_decoder->Failed());
  ASSERT_TRUE(yuv_decoder->HasDisplayableYUVData());
  // Post-decode YUV metadata must stay valid (required by WebCodecs
  // ImageDecoderCore repeated decode() calls and matching JPEG/WebP/AVIF).
  EXPECT_TRUE(yuv_decoder->CanDecodeToYUV());
  EXPECT_EQ(cc::YUVSubsampling::k420, yuv_decoder->GetYUVSubsampling());
  EXPECT_EQ(size, yuv_decoder->DecodedYUVSize(cc::YUVIndex::kY));

  const uint8_t* y_plane = static_cast<const uint8_t*>(planes[0]);
  const uint8_t* u_plane = static_cast<const uint8_t*>(planes[1]);
  const uint8_t* v_plane = static_cast<const uint8_t*>(planes[2]);

  VerifyFullRangeYuvMatchesRgb(
      y_plane, row_bytes[0], u_plane, row_bytes[1], v_plane, row_bytes[2], size,
      [&rgba_bitmap](int x, int y) { return rgba_bitmap.getColor(x, y); },
      max_channel_diff);

  const gfx::Size plane_sizes[3] = {y_size, u_size, v_size};
  const uint8_t* plane_ptrs[3] = {y_plane, u_plane, v_plane};
  for (int p = 0; p < 3; ++p) {
    for (int y = 0; y < plane_sizes[p].height(); ++y) {
      for (wtf_size_t x = static_cast<wtf_size_t>(plane_sizes[p].width());
           x < row_bytes[p]; ++x) {
        EXPECT_EQ(0xA5u,
                  plane_ptrs[p][static_cast<size_t>(y) * row_bytes[p] + x])
            << "Padding overwritten in plane " << p << " at (" << x << "," << y
            << ")";
      }
    }
  }
}

// User journey: With CobaltOpaquePngDecodeToYuv at its default disabled state,
// static opaque PNG artwork continues using the standard RGBA decode path and
// keeps baseline kUnknown YUV subsampling metadata.
TEST(PNGImageDecoderYuvTest, DisabledByDefault) {
  Vector<uint8_t> rgb(64 * 64 * 3, 128);
  scoped_refptr<SharedBuffer> data =
      EncodeTestRgbPng(64, 64, /*interlaced=*/false, rgb);
  ASSERT_TRUE(data);
  auto decoder = std::make_unique<PNGImageDecoder>(
      ImageDecoder::kAlphaPremultiplied, ImageDecoder::kDefaultBitDepth,
      ColorBehavior::kTag, ImageDecoder::kNoDecodedImageByteLimit);
  decoder->SetData(data.get(), /*all_data_received=*/true);
  ASSERT_TRUE(decoder->IsSizeAvailable());
  EXPECT_FALSE(decoder->CanDecodeToYUV());
  EXPECT_EQ(cc::YUVSubsampling::kUnknown, decoder->GetYUVSubsampling());
}

// User journey: When a user scrolls through YouTube TV Music shelves containing
// opaque PNG artwork (RGB, grayscale, and opaque palettized PNGs in both even
// and odd dimensions, delivered in multiple network chunks),
// CobaltOpaquePngDecodeToYuv decodes them directly into full-range multi-plane
// YUV 4:2:0 matching RGBA pixels without full-frame RGBA allocation.
TEST(PNGImageDecoderYuvTest, OpaquePngDecodesToFullRangeYuvEvenAndOdd) {
  base::test::ScopedFeatureList feature_list;
  feature_list.InitWithFeaturesAndParameters(
      {{features::kCobaltOpaquePngDecodeToYuv,
        {{"CobaltOpaquePngDecodeToYuv_min_area", "0"}}}},
      {skia::kRustyPngFeature});
  base::test::TaskEnvironment task_environment;

  // 1) Synthetic even (16x10) and odd (15x9) 2x2-aligned solid color blocks
  //    (no chroma subsampling boundary smear -> tight +/-4 channel tolerance).
  for (const gfx::Size& dim : {gfx::Size(16, 10), gfx::Size(15, 9)}) {
    Vector<uint8_t> rgb(dim.width() * dim.height() * 3);
    for (int y = 0; y < dim.height(); ++y) {
      for (int x = 0; x < dim.width(); ++x) {
        // 4x4 uniform color tiles (pure red, green, blue, white, gray, black).
        const int tile = ((y / 4) * 3 + (x / 4)) % 6;
        uint8_t r = 0, g = 0, b = 0;
        switch (tile) {
          case 0:
            r = 240;
            g = 20;
            b = 20;
            break;
          case 1:
            r = 20;
            g = 220;
            b = 30;
            break;
          case 2:
            r = 20;
            g = 40;
            b = 240;
            break;
          case 3:
            r = 255;
            g = 255;
            b = 255;
            break;
          case 4:
            r = 128;
            g = 128;
            b = 128;
            break;
          case 5:
            r = 0;
            g = 0;
            b = 0;
            break;
        }
        const size_t idx = (y * dim.width() + x) * 3;
        rgb[idx + 0] = r;
        rgb[idx + 1] = g;
        rgb[idx + 2] = b;
      }
    }
    scoped_refptr<SharedBuffer> png_data =
        EncodeTestRgbPng(dim.width(), dim.height(), /*interlaced=*/false, rgb);
    VerifyPngDecodeToYuvMatchesRgba(png_data, /*max_channel_diff=*/4);
    if (dim.width() == 15) {
      // Also exercise padded/aligned plane strides (as used by GPU uploads and
      // media::VideoFrame).
      VerifyPngDecodeToYuvMatchesRgba(png_data, /*max_channel_diff=*/4,
                                      /*extra_stride_padding=*/16);
    }

    // Multi-chunk delivery where FrameCount() runs on chunk 1 before completion
    // (mirrors DeferredImageDecoder::PrepareLazyDecodedFrames).
    Vector<char> raw = png_data->CopyAs<Vector<char>>();
    ASSERT_GT(raw.size(), 60u);
    auto multi_chunk = std::make_unique<PNGImageDecoder>(
        ImageDecoder::kAlphaPremultiplied, ImageDecoder::kDefaultBitDepth,
        ColorBehavior::kTag, ImageDecoder::kNoDecodedImageByteLimit);
    scoped_refptr<SharedBuffer> partial =
        SharedBuffer::Create(base::span(raw).first(60u));
    multi_chunk->SetData(partial.get(), /*all_data_received=*/false);
    EXPECT_FALSE(multi_chunk->CanDecodeToYUV());
    ASSERT_TRUE(multi_chunk->IsSizeAvailable());
    EXPECT_EQ(1u, multi_chunk->FrameCount());
    multi_chunk->SetData(png_data.get(), /*all_data_received=*/true);
    EXPECT_TRUE(multi_chunk->CanDecodeToYUV());

    // End-to-end DeferredImageDecoder -> ImageFrameGenerator::GetYUVAInfo +
    // DecodeToYUV integration check.
    auto deferred = DeferredImageDecoder::Create(
        png_data, /*data_complete=*/true, ImageDecoder::kAlphaPremultiplied,
        ColorBehavior::kTag);
    ASSERT_TRUE(deferred);
    sk_sp<PaintImageGenerator> generator = deferred->CreateGenerator();
    ASSERT_TRUE(generator);
    SkYUVAPixmapInfo yuva_info;
    ASSERT_TRUE(generator->QueryYUVA(
        SkYUVAPixmapInfo::SupportedDataTypes::All(), &yuva_info));
    EXPECT_EQ(SkYUVAInfo::Subsampling::k420,
              yuva_info.yuvaInfo().subsampling());
    EXPECT_EQ(SkYUVColorSpace::kJPEG_Full_SkYUVColorSpace,
              yuva_info.yuvaInfo().yuvColorSpace());
    SkYUVAPixmaps pixmaps = SkYUVAPixmaps::Allocate(yuva_info);
    ASSERT_TRUE(generator->GetYUVAPlanes(
        pixmaps, 0u, 0u, PaintImage::kDefaultGeneratorClientId));
    VerifyFullRangeYuvMatchesRgb(
        pixmaps.plane(0).addr8(), pixmaps.plane(0).rowBytes(),
        pixmaps.plane(1).addr8(), pixmaps.plane(1).rowBytes(),
        pixmaps.plane(2).addr8(), pixmaps.plane(2).rowBytes(), dim,
        [&rgb, width = dim.width()](int x, int y) {
          const size_t idx = (static_cast<size_t>(y) * width + x) * 3u;
          return SkColorSetRGB(rgb[idx + 0], rgb[idx + 1], rgb[idx + 2]);
        },
        /*max_channel_diff=*/4);
  }

  // 2) Opaque grayscale (8-bit and 4-bit color_type=0) and palettized
  //    (color_type=3, no tRNS) PNGs expanded to 3-byte RGB by libpng.
  Vector<uint8_t> gray_pixels(8 * 6);
  for (int y = 0; y < 6; ++y) {
    for (int x = 0; x < 8; ++x) {
      gray_pixels[y * 8 + x] = ((x / 2 + y / 2) % 2) ? 220 : 40;
    }
  }
  VerifyPngDecodeToYuvMatchesRgba(
      EncodeTestPng(8, 6, PNG_COLOR_TYPE_GRAY, /*interlaced=*/false,
                    gray_pixels),
      /*max_channel_diff=*/4);

  // 4-bit opaque grayscale (2 pixels packed per byte, 2x2-aligned blocks).
  Vector<uint8_t> gray4_pixels(4 * 6);
  for (int y = 0; y < 6; ++y) {
    for (int pair = 0; pair < 4; ++pair) {
      gray4_pixels[y * 4 + pair] = ((pair + y / 2) % 2) ? 0xEE : 0x22;
    }
  }
  VerifyPngDecodeToYuvMatchesRgba(
      EncodeTestPng(8, 6, PNG_COLOR_TYPE_GRAY, /*interlaced=*/false,
                    gray4_pixels, /*palette=*/{}, /*bit_depth=*/4),
      /*max_channel_diff=*/4);

  Vector<png_color> palette = {{240, 20, 20}, {20, 220, 30}, {20, 40, 240}};
  Vector<uint8_t> palette_pixels(8 * 6);
  for (int y = 0; y < 6; ++y) {
    for (int x = 0; x < 8; ++x) {
      palette_pixels[y * 8 + x] = static_cast<uint8_t>((x / 2 + y / 2) % 3);
    }
  }
  VerifyPngDecodeToYuvMatchesRgba(
      EncodeTestPng(8, 6, PNG_COLOR_TYPE_PALETTE, /*interlaced=*/false,
                    palette_pixels, palette),
      /*max_channel_diff=*/4);

  // 3) Real repo odd-dimension opaque PNG fixture (111x29).
  scoped_refptr<SharedBuffer> simple_png =
      ReadFileToSharedBuffer("/images/resources/png-simple.png");
  ASSERT_TRUE(simple_png);
  auto simple_decoder = std::make_unique<PNGImageDecoder>(
      ImageDecoder::kAlphaPremultiplied, ImageDecoder::kDefaultBitDepth,
      ColorBehavior::kTag, ImageDecoder::kNoDecodedImageByteLimit);
  simple_decoder->SetData(simple_png.get(), /*all_data_received=*/true);
  ASSERT_TRUE(simple_decoder->CanDecodeToYUV());
  EXPECT_EQ(gfx::Size(111, 29),
            simple_decoder->DecodedYUVSize(cc::YUVIndex::kY));
  EXPECT_EQ(gfx::Size(56, 15),
            simple_decoder->DecodedYUVSize(cc::YUVIndex::kU));
}

// User journey: Translucent UI icons (RGBA or tRNS), interlaced Adam7 PNGs,
// animated APNGs, 16-bit half-float PNGs, 1x1 PNGs, and PNGs requiring an ICC
// color transform must remain on the RGBA path so alpha, animation, and color
// fidelity are preserved; truncated opaque PNGs must fail YUV decode cleanly.
TEST(PNGImageDecoderYuvTest, ExcludesUnsupportedPngsAndFailsTruncated) {
  base::test::ScopedFeatureList feature_list;
  feature_list.InitAndEnableFeatureWithParameters(
      features::kCobaltOpaquePngDecodeToYuv,
      {{"CobaltOpaquePngDecodeToYuv_min_area", "0"}});

  auto check_cannot_yuv = [](scoped_refptr<SharedBuffer> data,
                             ColorBehavior color_behavior,
                             ImageDecoder::HighBitDepthDecodingOption hbd)
      -> std::unique_ptr<PNGImageDecoder> {
    EXPECT_TRUE(data);
    if (!data) {
      return nullptr;
    }
    auto decoder = std::make_unique<PNGImageDecoder>(
        ImageDecoder::kAlphaPremultiplied, hbd, color_behavior,
        ImageDecoder::kNoDecodedImageByteLimit);
    decoder->SetData(data.get(), /*all_data_received=*/true);
    EXPECT_TRUE(decoder->IsSizeAvailable());
    EXPECT_FALSE(decoder->Failed());
    EXPECT_FALSE(decoder->CanDecodeToYUV());
    EXPECT_EQ(cc::YUVSubsampling::kUnknown, decoder->GetYUVSubsampling());
    return decoder;
  };

  // Transparent RGBA (color_type=6).
  check_cannot_yuv(
      ReadFileToSharedBuffer(
          "/images/resources/png-16bit/2x2_8bit_sRGB_transparent.png"),
      ColorBehavior::kTag, ImageDecoder::kDefaultBitDepth);

  // Spec-valid palettized PLTE+tRNS (color_type=3) and grayscale+alpha
  // (color_type=4), plus color_type=2 with tRNS chunk (all add alpha).
  Vector<png_color> trns_palette = {{200, 10, 10}, {10, 200, 10}};
  Vector<uint8_t> trns_alpha = {255, 128};
  Vector<uint8_t> trns_pixels = {0, 1, 1, 0};
  check_cannot_yuv(EncodeTestPng(2, 2, PNG_COLOR_TYPE_PALETTE,
                                 /*interlaced=*/false, trns_pixels,
                                 trns_palette, /*bit_depth=*/8, trns_alpha),
                   ColorBehavior::kTag, ImageDecoder::kDefaultBitDepth);
  Vector<uint8_t> gray_alpha_pixels = {200, 255, 100, 128, 50, 255, 25, 0};
  check_cannot_yuv(EncodeTestPng(2, 2, PNG_COLOR_TYPE_GRAY_ALPHA,
                                 /*interlaced=*/false, gray_alpha_pixels),
                   ColorBehavior::kTag, ImageDecoder::kDefaultBitDepth);
  check_cannot_yuv(
      ReadFileToSharedBuffer("/images/resources/circle-trns-before-plte.png"),
      ColorBehavior::kTag, ImageDecoder::kDefaultBitDepth);

  // Opaque APNGs (no tRNS, so rejection is governed by APNG state rather than
  // alpha): both 1-frame RGB (apng00.png) and 10-frame grayscale (apng01.png).
  check_cannot_yuv(ReadFileToSharedBuffer("/images/resources/apng00.png"),
                   ColorBehavior::kTag, ImageDecoder::kDefaultBitDepth);
  auto opaque_apng =
      check_cannot_yuv(ReadFileToSharedBuffer("/images/resources/apng01.png"),
                       ColorBehavior::kTag, ImageDecoder::kDefaultBitDepth);
  ASSERT_TRUE(opaque_apng);
  EXPECT_EQ(10u, opaque_apng->FrameCount());
  EXPECT_FALSE(opaque_apng->Failed());

  // Opaque 8-bit RGB PNG with a non-trivial ICC profile: excluded under
  // kTransformToSRGB (where ColorTransform() is active) and eligible under
  // kTag.
  scoped_refptr<SharedBuffer> display_p3_png = ReadFileToSharedBuffer(
      "/images/resources/png-16bit/2x2_8bit_DisplayP3_opaque.png");
  auto transformed_decoder =
      check_cannot_yuv(display_p3_png, ColorBehavior::kTransformToSRGB,
                       ImageDecoder::kDefaultBitDepth);
  ASSERT_TRUE(transformed_decoder);
  EXPECT_NE(nullptr, transformed_decoder->ColorTransform());
  {
    auto tagged_decoder = std::make_unique<PNGImageDecoder>(
        ImageDecoder::kAlphaPremultiplied, ImageDecoder::kDefaultBitDepth,
        ColorBehavior::kTag, ImageDecoder::kNoDecodedImageByteLimit);
    tagged_decoder->SetData(display_p3_png.get(), /*all_data_received=*/true);
    ASSERT_TRUE(tagged_decoder->IsSizeAvailable());
    EXPECT_FALSE(tagged_decoder->Failed());
    EXPECT_TRUE(tagged_decoder->CanDecodeToYUV());
  }

  // High-bit-depth PNGs (both half-float and kDefaultBitDepth, matching
  // DeferredImageDecoder).
  check_cannot_yuv(ReadFileToSharedBuffer(
                       "/images/resources/png-16bit/2x2_16bit_sRGB_opaque.png"),
                   ColorBehavior::kTag, ImageDecoder::kHighBitDepthToHalfFloat);
  check_cannot_yuv(ReadFileToSharedBuffer(
                       "/images/resources/png-16bit/2x2_16bit_sRGB_opaque.png"),
                   ColorBehavior::kTag, ImageDecoder::kDefaultBitDepth);

  // 8-bit opaque HDR PNG with cLLI/mDCV metadata (cicp_pq.png), plus copies
  // stripped of cLLI/mDCV so rejection exercises the PQ/HLG transfer-function
  // guard rather than hdr_metadata_, and a no-cICP positive control.
  check_cannot_yuv(ReadFileToSharedBuffer("/images/resources/cicp_pq.png"),
                   ColorBehavior::kTag, ImageDecoder::kDefaultBitDepth);
  Vector<char> cicp_pq_bytes = ReadFile("/images/resources/cicp_pq.png");
  ASSERT_FALSE(cicp_pq_bytes.empty());
  {
    auto pq_only = check_cannot_yuv(
        RewritePngWithoutHdrMetadata(cicp_pq_bytes, /*keep_cicp=*/true),
        ColorBehavior::kTag, ImageDecoder::kDefaultBitDepth);
    ASSERT_TRUE(pq_only);
    EXPECT_FALSE(pq_only->GetHDRMetadata().has_value());
    EXPECT_EQ(nullptr, pq_only->ColorTransform());
    sk_sp<SkColorSpace> cs = pq_only->ColorSpaceForSkImages();
    ASSERT_TRUE(cs);
    skcms_TransferFunction tf;
    cs->transferFn(&tf);
    EXPECT_TRUE(skcms_TransferFunction_isPQish(&tf));
    EXPECT_FALSE(skcms_TransferFunction_isSRGBish(&tf));

    // Patch cICP transfer characteristics from PQ (16) to HLG (18).
    // CRC-32 of "cICP" + {9, 18, 0, 1} = 0x4ea7f790.
    constexpr uint32_t kHlgCicpCrc = 0x4ea7f790u;
    auto hlg_only =
        check_cannot_yuv(RewritePngWithoutHdrMetadata(
                             cicp_pq_bytes, /*keep_cicp=*/true,
                             std::pair<uint8_t, uint32_t>(18u, kHlgCicpCrc)),
                         ColorBehavior::kTag, ImageDecoder::kDefaultBitDepth);
    ASSERT_TRUE(hlg_only);
    EXPECT_FALSE(hlg_only->GetHDRMetadata().has_value());
    EXPECT_EQ(nullptr, hlg_only->ColorTransform());
    sk_sp<SkColorSpace> hlg_cs = hlg_only->ColorSpaceForSkImages();
    ASSERT_TRUE(hlg_cs);
    skcms_TransferFunction hlg_tf;
    hlg_cs->transferFn(&hlg_tf);
    EXPECT_TRUE(skcms_TransferFunction_isHLGish(&hlg_tf));
    EXPECT_FALSE(skcms_TransferFunction_isSRGBish(&hlg_tf));

    // Stripping cICP as well confirms cICP alone drove the rejection above.
    scoped_refptr<SharedBuffer> sdr_control =
        RewritePngWithoutHdrMetadata(cicp_pq_bytes, /*keep_cicp=*/false);
    auto control_decoder = std::make_unique<PNGImageDecoder>(
        ImageDecoder::kAlphaPremultiplied, ImageDecoder::kDefaultBitDepth,
        ColorBehavior::kTag, ImageDecoder::kNoDecodedImageByteLimit);
    control_decoder->SetData(sdr_control.get(), /*all_data_received=*/true);
    ASSERT_TRUE(control_decoder->IsSizeAvailable());
    EXPECT_FALSE(control_decoder->Failed());
    EXPECT_TRUE(control_decoder->CanDecodeToYUV());
  }

  // Interlaced Adam7 opaque 8-bit PNG.
  Vector<uint8_t> rgb_8x8(8 * 8 * 3, 200);
  check_cannot_yuv(EncodeTestRgbPng(8, 8, /*interlaced=*/true, rgb_8x8),
                   ColorBehavior::kTag, ImageDecoder::kDefaultBitDepth);

  // 1x1, 1x8, and 8x1 opaque PNGs (below 2x2 minimum).
  Vector<uint8_t> rgb_1x1(3, 128);
  check_cannot_yuv(EncodeTestRgbPng(1, 1, /*interlaced=*/false, rgb_1x1),
                   ColorBehavior::kTag, ImageDecoder::kDefaultBitDepth);
  Vector<uint8_t> rgb_1x8(8 * 3, 128);
  check_cannot_yuv(EncodeTestRgbPng(1, 8, /*interlaced=*/false, rgb_1x8),
                   ColorBehavior::kTag, ImageDecoder::kDefaultBitDepth);
  check_cannot_yuv(EncodeTestRgbPng(8, 1, /*interlaced=*/false, rgb_1x8),
                   ColorBehavior::kTag, ImageDecoder::kDefaultBitDepth);

  // Truncated opaque PNG: header parses, DecodeToYUV must detect missing
  // scanlines and call SetFailed() rather than exposing partial planes.
  scoped_refptr<SharedBuffer> full_png =
      ReadFileToSharedBuffer("/images/resources/png-simple.png");
  ASSERT_TRUE(full_png);
  Vector<char> full_bytes = full_png->CopyAs<Vector<char>>();
  ASSERT_GT(full_bytes.size(), 200u);
  scoped_refptr<SharedBuffer> truncated_png =
      SharedBuffer::Create(base::span(full_bytes).first(200u));
  auto trunc_decoder = std::make_unique<PNGImageDecoder>(
      ImageDecoder::kAlphaPremultiplied, ImageDecoder::kDefaultBitDepth,
      ColorBehavior::kTag, ImageDecoder::kNoDecodedImageByteLimit);
  trunc_decoder->SetData(truncated_png.get(), /*all_data_received=*/true);
  ASSERT_TRUE(trunc_decoder->CanDecodeToYUV());
  wtf_size_t row_bytes[3] = {
      trunc_decoder->DecodedYUVWidthBytes(cc::YUVIndex::kY),
      trunc_decoder->DecodedYUVWidthBytes(cc::YUVIndex::kU),
      trunc_decoder->DecodedYUVWidthBytes(cc::YUVIndex::kV),
  };
  const gfx::Size y_size = trunc_decoder->DecodedYUVSize(cc::YUVIndex::kY);
  const gfx::Size u_size = trunc_decoder->DecodedYUVSize(cc::YUVIndex::kU);
  const gfx::Size v_size = trunc_decoder->DecodedYUVSize(cc::YUVIndex::kV);
  const size_t y_bytes = static_cast<size_t>(row_bytes[0]) * y_size.height();
  const size_t u_bytes = static_cast<size_t>(row_bytes[1]) * u_size.height();
  const size_t v_bytes = static_cast<size_t>(row_bytes[2]) * v_size.height();
  auto storage = std::make_unique<uint8_t[]>(y_bytes + u_bytes + v_bytes);
  void* planes[3] = {storage.get(), storage.get() + y_bytes,
                     storage.get() + y_bytes + u_bytes};
  trunc_decoder->SetImagePlanes(
      std::make_unique<ImagePlanes>(planes, row_bytes, kGray_8_SkColorType));
  trunc_decoder->DecodeToYUV();
  EXPECT_FALSE(trunc_decoder->HasDisplayableYUVData());
  EXPECT_TRUE(trunc_decoder->Failed());
}

// User journey: Lifecycle edge cases on CobaltOpaquePngDecodeToYuv must stay
// crash-free and spec-compliant: progressive RGBA decoding started before EOF
// must not flip to YUV, SetImagePlanes() followed by RGBA Decode() must not
// crash, and corrupt trailing APNG frames must still report IsSizeAvailable().
TEST(PNGImageDecoderYuvTest, LifecycleSafetyAndApngHeaderSemantics) {
  base::test::ScopedFeatureList feature_list;
  feature_list.InitAndEnableFeatureWithParameters(
      features::kCobaltOpaquePngDecodeToYuv,
      {{"CobaltOpaquePngDecodeToYuv_min_area", "0"}});

  scoped_refptr<SharedBuffer> simple_png =
      ReadFileToSharedBuffer("/images/resources/png-simple.png");
  ASSERT_TRUE(simple_png);

  // 1) Starting RGBA decode on a partial chunk vetoes switching to YUV on EOF.
  Vector<char> raw = simple_png->CopyAs<Vector<char>>();
  ASSERT_GT(raw.size(), 200u);
  scoped_refptr<SharedBuffer> partial =
      SharedBuffer::Create(base::span(raw).first(200u));
  auto progressive = std::make_unique<PNGImageDecoder>(
      ImageDecoder::kAlphaPremultiplied, ImageDecoder::kDefaultBitDepth,
      ColorBehavior::kTag, ImageDecoder::kNoDecodedImageByteLimit);
  progressive->SetData(partial.get(), /*all_data_received=*/false);
  ASSERT_TRUE(progressive->DecodeFrameBufferAtIndex(0));
  progressive->SetData(simple_png.get(), /*all_data_received=*/true);
  EXPECT_FALSE(progressive->CanDecodeToYUV());
  EXPECT_EQ(cc::YUVSubsampling::kUnknown, progressive->GetYUVSubsampling());

  // 2) Calling SetImagePlanes() and then RGBA DecodeFrameBufferAtIndex(0) must
  //    not enter the YUV RowAvailable callback or dereference null buffers.
  auto rgba_after_planes = std::make_unique<PNGImageDecoder>(
      ImageDecoder::kAlphaPremultiplied, ImageDecoder::kDefaultBitDepth,
      ColorBehavior::kTag, ImageDecoder::kNoDecodedImageByteLimit);
  rgba_after_planes->SetData(simple_png.get(), /*all_data_received=*/true);
  ASSERT_TRUE(rgba_after_planes->CanDecodeToYUV());
  wtf_size_t dummy_row_bytes[3] = {128, 64, 64};
  uint8_t dummy_buf[1] = {0};
  void* dummy_planes[3] = {dummy_buf, dummy_buf, dummy_buf};
  rgba_after_planes->SetImagePlanes(std::make_unique<ImagePlanes>(
      dummy_planes, dummy_row_bytes, kGray_8_SkColorType));
  ImageFrame* frame = rgba_after_planes->DecodeFrameBufferAtIndex(0);
  ASSERT_TRUE(frame);
  EXPECT_EQ(ImageFrame::kFrameComplete, frame->GetStatus());
  EXPECT_FALSE(rgba_after_planes->CanDecodeToYUV());

  // 3) Corrupt trailing APNG fcTL must not break IsSizeAvailable() in SetData
  //    (matching AnimatedPNGTests.VerifyFrameOutsideImageSizeFails).
  Vector<char> apng_data =
      ReadFile("/images/resources/png-animated-idat-part-of-animation.png");
  ASSERT_FALSE(apng_data.empty());
  // Match VerifyFrameOutsideImageSizeFails: move frame 2 offset outside 5x5
  // bounds and update the chunk CRC.
  constexpr size_t kOffsetThirdFctl = 241u;
  constexpr size_t kFctlSize = 38u;
  ASSERT_GT(apng_data.size(), kOffsetThirdFctl + kFctlSize);
  scoped_refptr<SharedBuffer> corrupt_apng =
      SharedBuffer::Create(base::span(apng_data).first(kOffsetThirdFctl));
  png_byte fctl[kFctlSize];
  memcpy(fctl, apng_data.data() + kOffsetThirdFctl, kFctlSize);
  WriteUint32(4, fctl + 20u);
  WriteUint32(4, fctl + 24u);
  WriteUint32(3700322018, fctl + 34u);
  corrupt_apng->Append(fctl);
  corrupt_apng->Append(
      base::span(apng_data).subspan(kOffsetThirdFctl + kFctlSize));
  auto apng_decoder = std::make_unique<PNGImageDecoder>(
      ImageDecoder::kAlphaPremultiplied, ImageDecoder::kDefaultBitDepth,
      ColorBehavior::kTag, ImageDecoder::kNoDecodedImageByteLimit);
  apng_decoder->SetData(corrupt_apng, /*all_data_received=*/true);
  EXPECT_TRUE(apng_decoder->IsSizeAvailable());
  EXPECT_FALSE(apng_decoder->CanDecodeToYUV());
  EXPECT_EQ(0u, apng_decoder->FrameCount());
  EXPECT_TRUE(apng_decoder->Failed());

  // 4) Re-entering DecodeToYUV() on the same decoder after a successful YUV
  //    decode must fail cleanly via has_started_decoding_, while the first
  //    decode preserves CanDecodeToYUV() and YUV metadata.
  auto repeat_yuv = std::make_unique<PNGImageDecoder>(
      ImageDecoder::kAlphaPremultiplied, ImageDecoder::kDefaultBitDepth,
      ColorBehavior::kTag, ImageDecoder::kNoDecodedImageByteLimit);
  repeat_yuv->SetData(simple_png.get(), /*all_data_received=*/true);
  ASSERT_TRUE(repeat_yuv->CanDecodeToYUV());
  wtf_size_t simple_strides[3] = {
      repeat_yuv->DecodedYUVWidthBytes(cc::YUVIndex::kY),
      repeat_yuv->DecodedYUVWidthBytes(cc::YUVIndex::kU),
      repeat_yuv->DecodedYUVWidthBytes(cc::YUVIndex::kV),
  };
  const size_t y_size_bytes =
      static_cast<size_t>(simple_strides[0]) *
      repeat_yuv->DecodedYUVSize(cc::YUVIndex::kY).height();
  const size_t u_size_bytes =
      static_cast<size_t>(simple_strides[1]) *
      repeat_yuv->DecodedYUVSize(cc::YUVIndex::kU).height();
  const size_t v_size_bytes =
      static_cast<size_t>(simple_strides[2]) *
      repeat_yuv->DecodedYUVSize(cc::YUVIndex::kV).height();
  auto simple_storage =
      std::make_unique<uint8_t[]>(y_size_bytes + u_size_bytes + v_size_bytes);
  void* simple_planes[3] = {
      simple_storage.get(),
      simple_storage.get() + y_size_bytes,
      simple_storage.get() + y_size_bytes + u_size_bytes,
  };
  repeat_yuv->SetImagePlanes(std::make_unique<ImagePlanes>(
      simple_planes, simple_strides, kGray_8_SkColorType));
  repeat_yuv->DecodeToYUV();
  ASSERT_FALSE(repeat_yuv->Failed());
  EXPECT_TRUE(repeat_yuv->CanDecodeToYUV());
  EXPECT_TRUE(repeat_yuv->HasDisplayableYUVData());
  EXPECT_EQ(cc::YUVSubsampling::k420, repeat_yuv->GetYUVSubsampling());
  repeat_yuv->DecodeToYUV();
  EXPECT_TRUE(repeat_yuv->Failed());
  EXPECT_FALSE(repeat_yuv->CanDecodeToYUV());
  EXPECT_FALSE(repeat_yuv->HasDisplayableYUVData());

  // 5) Invalid caller ImagePlanes descriptors (unsupported color type,
  //    undersized stride, or null plane pointer) must fail DecodeToYUV()
  //    cleanly without writing out of bounds.
  auto check_invalid_planes = [&](void*(&bad_planes)[3],
                                  const wtf_size_t(&strides)[3],
                                  SkColorType color_type) {
    auto decoder = std::make_unique<PNGImageDecoder>(
        ImageDecoder::kAlphaPremultiplied, ImageDecoder::kDefaultBitDepth,
        ColorBehavior::kTag, ImageDecoder::kNoDecodedImageByteLimit);
    decoder->SetData(simple_png.get(), /*all_data_received=*/true);
    ASSERT_TRUE(decoder->CanDecodeToYUV());
    decoder->SetImagePlanes(
        std::make_unique<ImagePlanes>(bad_planes, strides, color_type));
    decoder->DecodeToYUV();
    EXPECT_TRUE(decoder->Failed());
    EXPECT_FALSE(decoder->HasDisplayableYUVData());
  };
  check_invalid_planes(simple_planes, simple_strides, kA16_unorm_SkColorType);
  wtf_size_t tiny_strides[3] = {1, 1, 1};
  check_invalid_planes(simple_planes, tiny_strides, kGray_8_SkColorType);
  void* null_u_planes[3] = {simple_planes[0], nullptr, simple_planes[2]};
  check_invalid_planes(null_u_planes, simple_strides, kGray_8_SkColorType);
}

// User journey: Small opaque PNG UI icons remain on the lossless RGBA path to
// avoid 4:2:0 chroma subsampling artifacts for negligible memory savings, while
// larger artwork (at or above CobaltOpaquePngDecodeToYuv_min_area, default
// 64x64) decodes to YUV and can be tuned via the
// CobaltOpaquePngDecodeToYuv_min_area feature parameter.
TEST(PNGImageDecoderYuvTest, MinAreaThresholdAndParamOverride) {
  auto can_decode_size = [](int width, int height) {
    Vector<uint8_t> rgb(width * height * 3, 128);
    scoped_refptr<SharedBuffer> png =
        EncodeTestRgbPng(width, height, /*interlaced=*/false, rgb);
    EXPECT_TRUE(png);
    auto decoder = std::make_unique<PNGImageDecoder>(
        ImageDecoder::kAlphaPremultiplied, ImageDecoder::kDefaultBitDepth,
        ColorBehavior::kTag, ImageDecoder::kNoDecodedImageByteLimit);
    decoder->SetData(png.get(), /*all_data_received=*/true);
    EXPECT_TRUE(decoder->IsSizeAvailable());
    EXPECT_FALSE(decoder->Failed());
    return decoder->CanDecodeToYUV();
  };

  // Default CobaltOpaquePngDecodeToYuv_min_area is 64x64 (4096 pixels).
  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndEnableFeature(features::kCobaltOpaquePngDecodeToYuv);
    EXPECT_FALSE(can_decode_size(63, 64));
    EXPECT_FALSE(can_decode_size(64, 63));
    EXPECT_TRUE(can_decode_size(64, 64));
    EXPECT_TRUE(can_decode_size(128, 32));

    // png-simple.png is 111x29 (3219 pixels), below the default threshold.
    scoped_refptr<SharedBuffer> simple_png =
        ReadFileToSharedBuffer("/images/resources/png-simple.png");
    ASSERT_TRUE(simple_png);
    auto decoder = std::make_unique<PNGImageDecoder>(
        ImageDecoder::kAlphaPremultiplied, ImageDecoder::kDefaultBitDepth,
        ColorBehavior::kTag, ImageDecoder::kNoDecodedImageByteLimit);
    decoder->SetData(simple_png.get(), /*all_data_received=*/true);
    ASSERT_TRUE(decoder->IsSizeAvailable());
    EXPECT_FALSE(decoder->CanDecodeToYUV());
  }

  // Finch CobaltOpaquePngDecodeToYuv_min_area override lowers the eligibility
  // threshold.
  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndEnableFeatureWithParameters(
        features::kCobaltOpaquePngDecodeToYuv,
        {{"CobaltOpaquePngDecodeToYuv_min_area", "256"}});
    EXPECT_FALSE(can_decode_size(15, 16));
    EXPECT_TRUE(can_decode_size(16, 16));
  }

  // Negative/zero CobaltOpaquePngDecodeToYuv_min_area still respects the 2x2
  // minimum dimension guard.
  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndEnableFeatureWithParameters(
        features::kCobaltOpaquePngDecodeToYuv,
        {{"CobaltOpaquePngDecodeToYuv_min_area", "-1"}});
    EXPECT_FALSE(can_decode_size(1, 8));
    EXPECT_TRUE(can_decode_size(2, 2));
  }
}

// User journey: Static opaque PNGs whose trailing IEND chunk is omitted still
// render via the YUV path once all image rows are decoded (matching the RGBA
// path), while corrupt IDAT CRCs after the final row still fail cleanly.
TEST(PNGImageDecoderYuvTest, MissingIendStillDecodesToYuv) {
  base::test::ScopedFeatureList feature_list;
  feature_list.InitWithFeaturesAndParameters(
      {{features::kCobaltOpaquePngDecodeToYuv,
        {{"CobaltOpaquePngDecodeToYuv_min_area", "0"}}}},
      {skia::kRustyPngFeature});
  base::test::TaskEnvironment task_environment;

  constexpr uint8_t kIendChunk[12] = {0x00, 0x00, 0x00, 0x00, 'I',  'E',
                                      'N',  'D',  0xAE, 0x42, 0x60, 0x82};

  for (const gfx::Size& dim : {gfx::Size(16, 10), gfx::Size(15, 9)}) {
    Vector<uint8_t> rgb(dim.width() * dim.height() * 3);
    for (int y = 0; y < dim.height(); ++y) {
      for (int x = 0; x < dim.width(); ++x) {
        const bool red = ((x / 4) + (y / 4)) % 2 == 0;
        const size_t idx = (y * dim.width() + x) * 3;
        rgb[idx + 0] = red ? 220 : 30;
        rgb[idx + 1] = 80;
        rgb[idx + 2] = red ? 30 : 220;
      }
    }
    scoped_refptr<SharedBuffer> full_png =
        EncodeTestRgbPng(dim.width(), dim.height(), /*interlaced=*/false, rgb);
    ASSERT_TRUE(full_png);
    Vector<char> raw = full_png->CopyAs<Vector<char>>();
    ASSERT_GT(raw.size(), sizeof(kIendChunk) + 4u);
    ASSERT_EQ(0, memcmp(raw.data() + raw.size() - sizeof(kIendChunk),
                        kIendChunk, sizeof(kIendChunk)));

    Vector<char> stripped_bytes;
    stripped_bytes.AppendSpan(
        base::span(raw).first(raw.size() - sizeof(kIendChunk)));
    scoped_refptr<SharedBuffer> stripped_png =
        SharedBuffer::Create(base::span(stripped_bytes));

    auto decoder = std::make_unique<PNGImageDecoder>(
        ImageDecoder::kAlphaPremultiplied, ImageDecoder::kDefaultBitDepth,
        ColorBehavior::kTag, ImageDecoder::kNoDecodedImageByteLimit);
    decoder->SetData(stripped_png.get(), /*all_data_received=*/true);
    ASSERT_TRUE(decoder->CanDecodeToYUV());
    wtf_size_t row_bytes[3] = {
        decoder->DecodedYUVWidthBytes(cc::YUVIndex::kY),
        decoder->DecodedYUVWidthBytes(cc::YUVIndex::kU),
        decoder->DecodedYUVWidthBytes(cc::YUVIndex::kV),
    };
    const size_t y_bytes = static_cast<size_t>(row_bytes[0]) *
                           decoder->DecodedYUVSize(cc::YUVIndex::kY).height();
    const size_t u_bytes = static_cast<size_t>(row_bytes[1]) *
                           decoder->DecodedYUVSize(cc::YUVIndex::kU).height();
    const size_t v_bytes = static_cast<size_t>(row_bytes[2]) *
                           decoder->DecodedYUVSize(cc::YUVIndex::kV).height();
    auto storage = std::make_unique<uint8_t[]>(y_bytes + u_bytes + v_bytes);
    void* planes[3] = {storage.get(), storage.get() + y_bytes,
                       storage.get() + y_bytes + u_bytes};
    decoder->SetImagePlanes(
        std::make_unique<ImagePlanes>(planes, row_bytes, kGray_8_SkColorType));
    decoder->DecodeToYUV();
    ASSERT_FALSE(decoder->Failed());
    ASSERT_TRUE(decoder->HasDisplayableYUVData());
    auto expected_color = [&rgb, width = dim.width()](int x, int y) {
      const size_t idx = (static_cast<size_t>(y) * width + x) * 3u;
      return SkColorSetRGB(rgb[idx + 0], rgb[idx + 1], rgb[idx + 2]);
    };
    VerifyFullRangeYuvMatchesRgb(
        static_cast<const uint8_t*>(planes[0]), row_bytes[0],
        static_cast<const uint8_t*>(planes[1]), row_bytes[1],
        static_cast<const uint8_t*>(planes[2]), row_bytes[2], dim,
        expected_color, /*max_channel_diff=*/4);

    // End-to-end DeferredImageDecoder -> ImageFrameGenerator::DecodeToYUV.
    auto deferred = DeferredImageDecoder::Create(
        stripped_png, /*data_complete=*/true, ImageDecoder::kAlphaPremultiplied,
        ColorBehavior::kTag);
    ASSERT_TRUE(deferred);
    sk_sp<PaintImageGenerator> generator = deferred->CreateGenerator();
    ASSERT_TRUE(generator);
    SkYUVAPixmapInfo yuva_info;
    ASSERT_TRUE(generator->QueryYUVA(
        SkYUVAPixmapInfo::SupportedDataTypes::All(), &yuva_info));
    SkYUVAPixmaps pixmaps = SkYUVAPixmaps::Allocate(yuva_info);
    ASSERT_TRUE(generator->GetYUVAPlanes(
        pixmaps, 0u, 0u, PaintImage::kDefaultGeneratorClientId));
    VerifyFullRangeYuvMatchesRgb(
        pixmaps.plane(0).addr8(), pixmaps.plane(0).rowBytes(),
        pixmaps.plane(1).addr8(), pixmaps.plane(1).rowBytes(),
        pixmaps.plane(2).addr8(), pixmaps.plane(2).rowBytes(), dim,
        expected_color, /*max_channel_diff=*/4);

    // Corrupting the trailing IDAT CRC byte after all rows still fails cleanly.
    if (dim.width() == 16) {
      Vector<char> bad_crc_bytes = stripped_bytes;
      bad_crc_bytes.back() ^= 0x01;
      scoped_refptr<SharedBuffer> bad_crc_png =
          SharedBuffer::Create(base::span(bad_crc_bytes));
      auto bad_decoder = std::make_unique<PNGImageDecoder>(
          ImageDecoder::kAlphaPremultiplied, ImageDecoder::kDefaultBitDepth,
          ColorBehavior::kTag, ImageDecoder::kNoDecodedImageByteLimit);
      bad_decoder->SetData(bad_crc_png.get(), /*all_data_received=*/true);
      ASSERT_TRUE(bad_decoder->CanDecodeToYUV());
      bad_decoder->SetImagePlanes(std::make_unique<ImagePlanes>(
          planes, row_bytes, kGray_8_SkColorType));
      bad_decoder->DecodeToYUV();
      EXPECT_TRUE(bad_decoder->Failed());
      EXPECT_FALSE(bad_decoder->HasDisplayableYUVData());
    }
  }
}
#endif  // BUILDFLAG(IS_COBALT)

}  // namespace
}  // namespace blink
