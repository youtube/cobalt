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

#include "cobalt/shell/browser/native_splash_video_player.h"

#include "build/build_config.h"

#if BUILDFLAG(USE_STARBOARD_MEDIA)

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "base/containers/span.h"
#include "base/functional/bind.h"
#include "base/synchronization/waitable_event.h"
#include "base/test/bind.h"
#include "base/test/task_environment.h"
#include "base/threading/thread_restrictions.h"
#include "cobalt/shell/browser/h5vcc_scheme_url_loader_factory.h"
#include "media/base/starboard/sbmedia_interface.h"
#include "media/formats/webm/webm_constants.h"
#include "media/starboard/mock_sbplayer_interface.h"
#include "media/starboard/sbplayer_interface.h"
#include "starboard/media.h"
#include "starboard/player.h"
#include "starboard/window.h"
#include "testing/gmock/include/gmock/gmock.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "ui/gfx/geometry/rect.h"

namespace content {
namespace {

using ::testing::_;
using ::testing::AnyNumber;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::InSequence;
using ::testing::Return;
using ::testing::SaveArg;
using Bytes = std::vector<uint8_t>;
using Error = NativeSplashVideoPlayer::Error;

constexpr gfx::Rect kBounds(0, 0, 1920, 1080);
// The app's SbWindow, as a handle.
constexpr uint64_t kSbWindowHandle = 0x5b;

// Three VP9 profile 0 frames (key frame followed by two inter frames) with
// distinct bytes and lengths for verifying sample writing.
constexpr uint8_t kFrame0[] = {0x82, 0x01, 0x02, 0x03};
constexpr uint8_t kFrame1[] = {0x86, 0x04, 0x05};
constexpr uint8_t kFrame2[] = {0x86, 0x06, 0x07, 0x08, 0x09};
constexpr int kTestVideoWidth = 640;
constexpr int kTestVideoHeight = 360;

SbWindow AppWindow() {
  return reinterpret_cast<SbWindow>(kSbWindowHandle);
}

// A copy of an SbPlayerSampleInfo passed to WriteSamples(), whose backing
// array only lives for the duration of the call.
struct WrittenSample {
  SbMediaType type = kSbMediaTypeVideo;
  const uint8_t* buffer = nullptr;
  Bytes data;
  int64_t timestamp = 0;
  bool is_key_frame = false;
  SbMediaVideoCodec codec = kSbMediaVideoCodecNone;
  int frame_width = 0;
  int frame_height = 0;
  const SbDrmSampleInfo* drm_info = nullptr;
  const SbPlayerSampleSideData* side_data = nullptr;
  int side_data_count = 0;
};

Bytes Concat(std::initializer_list<Bytes> parts) {
  Bytes out;
  for (const Bytes& part : parts) {
    out.insert(out.end(), part.begin(), part.end());
  }
  return out;
}

// An EBML element: its ID, its size as an 8-byte variable-length integer, and
// `payload`.
Bytes Element(int64_t id, const Bytes& payload) {
  Bytes out;
  const int id_length =
      id > 0xFFFFFF ? 4 : (id > 0xFFFF ? 3 : (id > 0xFF ? 2 : 1));
  for (int i = id_length - 1; i >= 0; --i) {
    out.push_back(static_cast<uint8_t>(id >> (8 * i)));
  }
  out.push_back(0x01);
  const uint64_t size = payload.size();
  for (int i = 6; i >= 0; --i) {
    out.push_back(static_cast<uint8_t>(size >> (8 * i)));
  }
  out.insert(out.end(), payload.begin(), payload.end());
  return out;
}

Bytes UInt(int64_t id, uint64_t value) {
  Bytes payload;
  do {
    payload.insert(payload.begin(), static_cast<uint8_t>(value));
    value >>= 8;
  } while (value);
  return Element(id, payload);
}

Bytes StringElement(int64_t id, const std::string& value) {
  return Element(id, Bytes(value.begin(), value.end()));
}

Bytes SimpleBlock(int16_t relative_timecode,
                  bool is_key_frame,
                  base::span<const uint8_t> frame) {
  Bytes data = {0x81, static_cast<uint8_t>(relative_timecode >> 8),
                static_cast<uint8_t>(relative_timecode),
                static_cast<uint8_t>(is_key_frame ? 0x80 : 0x00)};
  data.insert(data.end(), frame.begin(), frame.end());
  return Element(media::kWebMIdSimpleBlock, data);
}

// Builds a minimal valid 640x360 VP9 WebM containing kFrame0 (0 ms, key),
// kFrame1 (33 ms, inter), and kFrame2 (66 ms, inter).
std::string ThreeFrameWebM() {
  const Bytes info =
      Element(media::kWebMIdInfo, UInt(media::kWebMIdTimecodeScale, 1'000'000));
  const Bytes tracks =
      Element(media::kWebMIdTracks,
              Element(media::kWebMIdTrackEntry,
                      Concat({UInt(media::kWebMIdTrackNumber, 1),
                              UInt(media::kWebMIdTrackType, 1),
                              StringElement(media::kWebMIdCodecID, "V_VP9"),
                              Element(media::kWebMIdVideo,
                                      Concat({UInt(media::kWebMIdPixelWidth,
                                                   kTestVideoWidth),
                                              UInt(media::kWebMIdPixelHeight,
                                                   kTestVideoHeight)}))})));
  const Bytes cluster =
      Element(media::kWebMIdCluster,
              Concat({UInt(media::kWebMIdTimecode, 0),
                      SimpleBlock(0, /*is_key_frame=*/true, kFrame0),
                      SimpleBlock(33, /*is_key_frame=*/false, kFrame1),
                      SimpleBlock(66, /*is_key_frame=*/false, kFrame2)}));
  const Bytes webm =
      Concat({Element(media::kWebMIdEBMLHeader, {}),
              Element(media::kWebMIdSegment, Concat({info, tracks, cluster}))});
  return std::string(webm.begin(), webm.end());
}

// An SbPlayer that the mock created, and the callbacks that Starboard would
// call it back with.
struct CreatedPlayer {
  void RequestData(
      int ticket,
      SbMediaType type = kSbMediaTypeVideo,
      SbPlayerDecoderState state = kSbPlayerDecoderStateNeedsData) const {
    decoder_status_func(player, context, type, state, ticket);
  }

  void ReportState(SbPlayerState state, int ticket) const {
    player_status_func(player, context, state, ticket);
  }

  void ReportError() const {
    player_error_func(player, context, kSbPlayerErrorDecode, "Decode error");
  }

  SbPlayer player = kSbPlayerInvalid;
  SbPlayerDecoderStatusFunc decoder_status_func = nullptr;
  SbPlayerStatusFunc player_status_func = nullptr;
  SbPlayerErrorFunc player_error_func = nullptr;
  void* context = nullptr;
};

// An action of SbPlayerInterface::Create() that creates a player, which the
// mock's Destroy() deletes, as `created`.
auto CreatesPlayer(CreatedPlayer* created) {
  return [created](SbWindow, const SbPlayerCreationParam*,
                   SbPlayerDeallocateSampleFunc,
                   SbPlayerDecoderStatusFunc decoder_status_func,
                   SbPlayerStatusFunc player_status_func,
                   SbPlayerErrorFunc player_error_func, void* context,
                   SbDecodeTargetGraphicsContextProvider*) {
    created->player = reinterpret_cast<SbPlayer>(new media::MockSbPlayer());
    created->decoder_status_func = decoder_status_func;
    created->player_status_func = player_status_func;
    created->player_error_func = player_error_func;
    created->context = context;
    return created->player;
  };
}

// A video that the WebApp may cache: any valid one.
std::string CachedVideo() {
  const base::span<const uint8_t> webm =
      H5vccSchemeURLLoaderFactory::GetBuiltInResource("music_splash.webm");
  return std::string(webm.begin(), webm.end());
}

class MockSbMediaInterface : public media::SbMediaInterface {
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

class ScopedSbMediaInterfaceForTesting {
 public:
  explicit ScopedSbMediaInterfaceForTesting(
      media::SbMediaInterface* interface) {
    media::SetSbMediaInterfaceForTesting(interface);
  }
  ScopedSbMediaInterfaceForTesting(const ScopedSbMediaInterfaceForTesting&) =
      delete;
  ScopedSbMediaInterfaceForTesting& operator=(
      const ScopedSbMediaInterfaceForTesting&) = delete;
  ~ScopedSbMediaInterfaceForTesting() {
    media::SetSbMediaInterfaceForTesting(nullptr);
  }
};

class NativeSplashVideoPlayerTest : public testing::Test {
 protected:
  NativeSplashVideoPlayerTest() {
    ON_CALL(sbmedia_, CanPlayMimeAndKeySystem(_, _))
        .WillByDefault(Return(kSbMediaSupportTypeProbably));
    EXPECT_CALL(sbplayer_, Seek(_, _, _))
        .Times(AnyNumber())
        .WillRepeatedly(SaveArg<2>(&ticket_));

    // The tests that play the cached video expect the platform to play it.
    callbacks_.on_cached_video_rejected = base::BindOnce(
        [] { ADD_FAILURE() << "The cached video was rejected."; });
  }

  ~NativeSplashVideoPlayerTest() override {
    // The SbPlayer is destroyed on the player's thread, before the mocks.
    player_.reset();
    task_environment_.RunUntilIdle();
  }

  // Plays `cached_webm`, or the built-in video if it's empty, with
  // `callbacks_`, until its SbPlayer is created.
  void CreatePlayer(std::string cached_webm,
                    const gfx::Rect& bounds = kBounds) {
    player_ = NativeSplashVideoPlayer::CreateForSplashScreen(
        /*topic=*/"", std::move(cached_webm), kSbWindowHandle, bounds,
        std::move(callbacks_));
    ASSERT_TRUE(player_);
    task_environment_.RunUntilIdle();
  }

  base::test::TaskEnvironment task_environment_;
  testing::NiceMock<MockSbMediaInterface> sbmedia_;
  ScopedSbMediaInterfaceForTesting scoped_sbmedia_{&sbmedia_};
  testing::NiceMock<media::MockSbPlayerInterface> sbplayer_;
  media::ScopedSbPlayerInterfaceForTesting scoped_sbplayer_{&sbplayer_};
  NativeSplashVideoPlayer::Callbacks callbacks_;
  std::unique_ptr<NativeSplashVideoPlayer> player_;
  // Of the last seek, i.e., of the current player.
  int ticket_ = 0;
};

// The SbPlayer shows the video in the app's window, which the SbPlayers of
// some platforms need.
TEST_F(NativeSplashVideoPlayerTest, SbPlayerShowsTheVideoInTheAppWindow) {
  CreatedPlayer created;
  EXPECT_CALL(sbplayer_, Create(AppWindow(), _, _, _, _, _, _, _))
      .WillOnce(CreatesPlayer(&created));

  ASSERT_NO_FATAL_FAILURE(CreatePlayer(/*cached_webm=*/""));
  EXPECT_NE(created.player, kSbPlayerInvalid);
}

// SbPlayerCreate() may report its error before it returns, e.g., Android's
// when the video surface isn't available: it's reported once, as
// kCreateFailed, and the built-in video isn't tried.
TEST_F(NativeSplashVideoPlayerTest, CreateErrorIsReportedOnceWithoutRetrying) {
  EXPECT_CALL(sbplayer_, Create(_, _, _, _, _, _, _, _))
      .WillOnce([](SbWindow, const SbPlayerCreationParam*,
                   SbPlayerDeallocateSampleFunc, SbPlayerDecoderStatusFunc,
                   SbPlayerStatusFunc, SbPlayerErrorFunc player_error_func,
                   void* context, SbDecodeTargetGraphicsContextProvider*) {
        player_error_func(kSbPlayerInvalid, context, kSbPlayerErrorDecode,
                          "Video surface is not available now");
        return kSbPlayerInvalid;
      });
  std::optional<Error> error;
  callbacks_.on_error =
      base::BindLambdaForTesting([&](Error reported) { error = reported; });
  callbacks_.on_cached_video_failed =
      base::BindOnce([] { ADD_FAILURE() << "The built-in video was tried."; });

  ASSERT_NO_FATAL_FAILURE(CreatePlayer(CachedVideo()));
  EXPECT_EQ(error, Error::kCreateFailed);
}

// The video that the WebApp cached fails before its first frame: the built-in
// video plays instead, without an error.
TEST_F(NativeSplashVideoPlayerTest, CachedVideoErrorPlaysTheBuiltInVideo) {
  CreatedPlayer cached;
  CreatedPlayer built_in;
  EXPECT_CALL(sbplayer_, Create(_, _, _, _, _, _, _, _))
      .WillOnce(CreatesPlayer(&cached))
      .WillOnce(CreatesPlayer(&built_in));
  bool cached_video_failed = false;
  callbacks_.on_cached_video_failed =
      base::BindLambdaForTesting([&] { cached_video_failed = true; });
  callbacks_.on_error = base::BindOnce([](Error error) {
    ADD_FAILURE() << "Error " << static_cast<int>(error);
  });

  ASSERT_NO_FATAL_FAILURE(CreatePlayer(CachedVideo()));
  cached.ReportError();
  task_environment_.RunUntilIdle();
  EXPECT_TRUE(cached_video_failed);
  EXPECT_NE(built_in.player, kSbPlayerInvalid);
}

// After the first frame, which stays on screen, an error is reported as such,
// even for the cached video, which isn't retried.
TEST_F(NativeSplashVideoPlayerTest, ErrorAfterFirstFrameIsReportedAsSuch) {
  CreatedPlayer created;
  EXPECT_CALL(sbplayer_, Create(_, _, _, _, _, _, _, _))
      .WillOnce(CreatesPlayer(&created));
  bool first_frame = false;
  std::optional<Error> error;
  callbacks_.on_first_frame =
      base::BindLambdaForTesting([&] { first_frame = true; });
  callbacks_.on_error =
      base::BindLambdaForTesting([&](Error reported) { error = reported; });
  callbacks_.on_cached_video_failed =
      base::BindOnce([] { ADD_FAILURE() << "The built-in video was tried."; });

  ASSERT_NO_FATAL_FAILURE(CreatePlayer(CachedVideo()));
  created.ReportState(kSbPlayerStatePresenting, ticket_);
  task_environment_.RunUntilIdle();
  EXPECT_TRUE(first_frame);

  created.ReportError();
  task_environment_.RunUntilIdle();
  EXPECT_EQ(error, Error::kPlaybackErrorAfterFirstFrame);
}

// Without a cached video, an error before the first frame is a playback error.
TEST_F(NativeSplashVideoPlayerTest, BuiltInVideoErrorIsAPlaybackError) {
  CreatedPlayer created;
  EXPECT_CALL(sbplayer_, Create(_, _, _, _, _, _, _, _))
      .WillOnce(CreatesPlayer(&created));
  std::optional<Error> error;
  callbacks_.on_error =
      base::BindLambdaForTesting([&](Error reported) { error = reported; });

  ASSERT_NO_FATAL_FAILURE(CreatePlayer(/*cached_webm=*/""));
  created.ReportError();
  task_environment_.RunUntilIdle();
  EXPECT_EQ(error, Error::kPlaybackError);
}

// The player is destroyed while its thread starts it, e.g., when the app is
// concealed as the splash screen starts: no SbPlayer is created afterwards.
TEST_F(NativeSplashVideoPlayerTest, NoPlayerIsCreatedOnceDestroyed) {
  base::WaitableEvent starting;
  base::WaitableEvent destroyed;
  EXPECT_CALL(sbplayer_, GetPreferredOutputMode(_))
      .WillOnce([&](const SbPlayerCreationParam*) {
        starting.Signal();
        base::ScopedAllowBaseSyncPrimitivesForTesting allow_wait;
        destroyed.Wait();
        return kSbPlayerOutputModePunchOut;
      });
  EXPECT_CALL(sbplayer_, Create(_, _, _, _, _, _, _, _)).Times(0);

  player_ = NativeSplashVideoPlayer::CreateForSplashScreen(
      /*topic=*/"", /*cached_webm=*/"", kSbWindowHandle, kBounds,
      std::move(callbacks_));
  ASSERT_TRUE(player_);
  {
    base::ScopedAllowBaseSyncPrimitivesForTesting allow_wait;
    starting.Wait();
  }
  player_.reset();
  // E.g., the conceal waits for the player's thread, which still starts it.
  bool sbplayers_destroyed = false;
  NativeSplashVideoPlayer::WhenSbPlayersDestroyed(
      base::BindLambdaForTesting([&] { sbplayers_destroyed = true; }));
  EXPECT_FALSE(sbplayers_destroyed);

  destroyed.Signal();
  task_environment_.RunUntilIdle();
  EXPECT_TRUE(sbplayers_destroyed);
}

// A destroyed player's SbPlayer is destroyed asynchronously, on the player's
// thread: WhenSbPlayersDestroyed() waits for it, e.g., for the conceal.
TEST_F(NativeSplashVideoPlayerTest, WhenSbPlayersDestroyedWaitsForTheSbPlayer) {
  CreatedPlayer created;
  EXPECT_CALL(sbplayer_, Create(_, _, _, _, _, _, _, _))
      .WillOnce(CreatesPlayer(&created));
  std::atomic<bool> sbplayer_destroyed{false};
  EXPECT_CALL(sbplayer_, Destroy(_)).WillOnce([&](SbPlayer player) {
    delete reinterpret_cast<media::MockSbPlayer*>(player);
    sbplayer_destroyed = true;
  });
  ASSERT_NO_FATAL_FAILURE(CreatePlayer(/*cached_webm=*/""));

  player_.reset();
  bool sbplayers_destroyed = false;
  NativeSplashVideoPlayer::WhenSbPlayersDestroyed(
      base::BindLambdaForTesting([&] {
        EXPECT_TRUE(sbplayer_destroyed);
        sbplayers_destroyed = true;
      }));
  EXPECT_FALSE(sbplayers_destroyed);

  task_environment_.RunUntilIdle();
  EXPECT_TRUE(sbplayers_destroyed);
}

TEST_F(NativeSplashVideoPlayerTest, WhenSbPlayersDestroyedRunsWithoutPlayers) {
  bool sbplayers_destroyed = false;
  NativeSplashVideoPlayer::WhenSbPlayersDestroyed(
      base::BindLambdaForTesting([&] { sbplayers_destroyed = true; }));
  EXPECT_TRUE(sbplayers_destroyed);
}

// Each kSbPlayerDecoderStateNeedsData writes up to
// GetMaximumNumberOfSamplesPerWrite() frames in order with in-place buffers,
// followed by a single end of stream once all frames are written.
TEST_F(NativeSplashVideoPlayerTest,
       WritesSamplesInBatchesThenSingleEndOfStream) {
  const std::string webm = ThreeFrameWebM();
  const size_t offset0 = webm.find(
      std::string(reinterpret_cast<const char*>(kFrame0), sizeof(kFrame0)));
  const size_t offset1 = webm.find(
      std::string(reinterpret_cast<const char*>(kFrame1), sizeof(kFrame1)));
  const size_t offset2 = webm.find(
      std::string(reinterpret_cast<const char*>(kFrame2), sizeof(kFrame2)));
  ASSERT_NE(offset0, std::string::npos);
  ASSERT_NE(offset1, std::string::npos);
  ASSERT_NE(offset2, std::string::npos);

  CreatedPlayer created;
  EXPECT_CALL(sbplayer_, Create(_, _, _, _, _, _, _, _))
      .WillOnce(CreatesPlayer(&created));
  EXPECT_CALL(sbplayer_,
              GetMaximumNumberOfSamplesPerWrite(_, kSbMediaTypeVideo))
      .WillRepeatedly(Return(2));

  std::vector<std::vector<WrittenSample>> batches;
  EXPECT_CALL(sbplayer_, WriteSamples(_, kSbMediaTypeVideo, _, _))
      .Times(2)
      .WillRepeatedly([&](SbPlayer player, SbMediaType type,
                          const SbPlayerSampleInfo* infos, int count) {
        EXPECT_EQ(player, created.player);
        std::vector<WrittenSample> batch;
        for (int i = 0; i < count; ++i) {
          const SbPlayerSampleInfo& info = infos[i];
          const auto* bytes = static_cast<const uint8_t*>(info.buffer);
          WrittenSample sample;
          sample.type = info.type;
          sample.buffer = bytes;
          if (bytes && info.buffer_size > 0) {
            sample.data.assign(bytes, bytes + info.buffer_size);
          }
          sample.timestamp = info.timestamp;
          sample.is_key_frame = info.video_sample_info.is_key_frame;
          sample.codec = info.video_sample_info.stream_info.codec;
          sample.frame_width = info.video_sample_info.stream_info.frame_width;
          sample.frame_height = info.video_sample_info.stream_info.frame_height;
          sample.drm_info = info.drm_info;
          sample.side_data = info.side_data;
          sample.side_data_count = info.side_data_count;
          batch.push_back(std::move(sample));
        }
        batches.push_back(std::move(batch));
      });
  int end_of_stream_calls = 0;
  EXPECT_CALL(sbplayer_, WriteEndOfStream(_, kSbMediaTypeVideo))
      .Times(1)
      .WillOnce([&](SbPlayer player, SbMediaType) {
        EXPECT_EQ(player, created.player);
        ++end_of_stream_calls;
      });

  ASSERT_NO_FATAL_FAILURE(CreatePlayer(webm));
  ASSERT_NE(created.decoder_status_func, nullptr);

  // First request writes the first 2 frames (capped by max_samples_per_write).
  created.RequestData(ticket_);
  task_environment_.RunUntilIdle();
  ASSERT_EQ(batches.size(), 1u);
  ASSERT_EQ(batches[0].size(), 2u);
  EXPECT_EQ(end_of_stream_calls, 0);

  // Second request writes the remaining 1 frame.
  created.RequestData(ticket_);
  task_environment_.RunUntilIdle();
  ASSERT_EQ(batches.size(), 2u);
  ASSERT_EQ(batches[1].size(), 1u);
  EXPECT_EQ(end_of_stream_calls, 0);

  // Third request writes end of stream; a fourth request is ignored.
  created.RequestData(ticket_);
  task_environment_.RunUntilIdle();
  EXPECT_EQ(end_of_stream_calls, 1);

  created.RequestData(ticket_);
  task_environment_.RunUntilIdle();
  EXPECT_EQ(batches.size(), 2u);
  EXPECT_EQ(end_of_stream_calls, 1);

  // Verify sample metadata, bytes, and in-place buffer offsets.
  const WrittenSample& s0 = batches[0][0];
  EXPECT_EQ(s0.type, kSbMediaTypeVideo);
  EXPECT_THAT(s0.data, ElementsAre(0x82, 0x01, 0x02, 0x03));
  EXPECT_EQ(s0.timestamp, 0);
  EXPECT_TRUE(s0.is_key_frame);
  EXPECT_EQ(s0.codec, kSbMediaVideoCodecVp9);
  EXPECT_EQ(s0.frame_width, kTestVideoWidth);
  EXPECT_EQ(s0.frame_height, kTestVideoHeight);
  EXPECT_EQ(s0.drm_info, nullptr);
  EXPECT_EQ(s0.side_data, nullptr);
  EXPECT_EQ(s0.side_data_count, 0);

  const WrittenSample& s1 = batches[0][1];
  EXPECT_EQ(s1.type, kSbMediaTypeVideo);
  EXPECT_THAT(s1.data, ElementsAre(0x86, 0x04, 0x05));
  EXPECT_EQ(s1.timestamp, 33'000);
  EXPECT_FALSE(s1.is_key_frame);
  EXPECT_EQ(s1.codec, kSbMediaVideoCodecVp9);
  EXPECT_EQ(s1.frame_width, kTestVideoWidth);
  EXPECT_EQ(s1.frame_height, kTestVideoHeight);
  EXPECT_EQ(s1.drm_info, nullptr);
  EXPECT_EQ(s1.buffer - s0.buffer, static_cast<ptrdiff_t>(offset1 - offset0));

  const WrittenSample& s2 = batches[1][0];
  EXPECT_EQ(s2.type, kSbMediaTypeVideo);
  EXPECT_THAT(s2.data, ElementsAre(0x86, 0x06, 0x07, 0x08, 0x09));
  EXPECT_EQ(s2.timestamp, 66'000);
  EXPECT_FALSE(s2.is_key_frame);
  EXPECT_EQ(s2.codec, kSbMediaVideoCodecVp9);
  EXPECT_EQ(s2.frame_width, kTestVideoWidth);
  EXPECT_EQ(s2.frame_height, kTestVideoHeight);
  EXPECT_EQ(s2.drm_info, nullptr);
  EXPECT_EQ(s2.buffer - s0.buffer, static_cast<ptrdiff_t>(offset2 - offset0));
}

// Decoder requests with a stale ticket or for audio are ignored.
TEST_F(NativeSplashVideoPlayerTest, IgnoresNonVideoAndStaleTicketNeedsData) {
  CreatedPlayer created;
  EXPECT_CALL(sbplayer_, Create(_, _, _, _, _, _, _, _))
      .WillOnce(CreatesPlayer(&created));
  EXPECT_CALL(sbplayer_, WriteSamples(_, _, _, _)).Times(0);
  EXPECT_CALL(sbplayer_, WriteEndOfStream(_, _)).Times(0);

  ASSERT_NO_FATAL_FAILURE(CreatePlayer(ThreeFrameWebM()));
  created.RequestData(ticket_ - 1);
  created.RequestData(ticket_, kSbMediaTypeAudio);
  task_environment_.RunUntilIdle();
}

// kSbPlayerStateEndOfStream invokes on_ended only for the current ticket.
TEST_F(NativeSplashVideoPlayerTest,
       ReportsEndedOnEndOfStreamAndIgnoresStaleTicket) {
  CreatedPlayer created;
  EXPECT_CALL(sbplayer_, Create(_, _, _, _, _, _, _, _))
      .WillOnce(CreatesPlayer(&created));
  bool ended = false;
  callbacks_.on_ended = base::BindLambdaForTesting([&] { ended = true; });

  ASSERT_NO_FATAL_FAILURE(CreatePlayer(ThreeFrameWebM()));

  created.ReportState(kSbPlayerStateEndOfStream, ticket_ - 1);
  task_environment_.RunUntilIdle();
  EXPECT_FALSE(ended);

  created.ReportState(kSbPlayerStateEndOfStream, ticket_);
  task_environment_.RunUntilIdle();
  EXPECT_TRUE(ended);
}

// SetBounds() letterboxes the video inside the viewport on startup and resize,
// ignoring empty or unchanged bounds.
TEST_F(NativeSplashVideoPlayerTest, LetterboxesInitialAndUpdatedBounds) {
  CreatedPlayer created;
  EXPECT_CALL(sbplayer_, Create(_, _, _, _, _, _, _, _))
      .WillOnce(CreatesPlayer(&created));

  {
    InSequence seq;
    // 640x360 (16:9) inside 1920x1200 -> centered vertically at y=60.
    EXPECT_CALL(sbplayer_, SetBounds(_, /*z_index=*/0, 0, 60, 1920, 1080))
        .WillOnce([&](SbPlayer player, int, int, int, int, int) {
          EXPECT_EQ(player, created.player);
        });
    // 640x360 (16:9) inside 1920x720 -> centered horizontally at x=320.
    EXPECT_CALL(sbplayer_, SetBounds(_, /*z_index=*/0, 320, 0, 1280, 720))
        .WillOnce([&](SbPlayer player, int, int, int, int, int) {
          EXPECT_EQ(player, created.player);
        });
  }

  ASSERT_NO_FATAL_FAILURE(
      CreatePlayer(ThreeFrameWebM(), gfx::Rect(0, 0, 1920, 1200)));

  player_->SetBounds(gfx::Rect());
  player_->SetBounds(gfx::Rect(0, 0, 1920, 1200));
  player_->SetBounds(gfx::Rect(0, 0, 1920, 720));
  task_environment_.RunUntilIdle();
}

// If the platform does not prefer punch-out output, no SbPlayer is created and
// Error::kUnsupported is reported.
TEST_F(NativeSplashVideoPlayerTest,
       ReportsUnsupportedWhenPunchOutNotPreferred) {
  EXPECT_CALL(sbplayer_, GetPreferredOutputMode(_))
      .WillRepeatedly(Return(kSbPlayerOutputModeDecodeToTexture));
  EXPECT_CALL(sbplayer_, Create(_, _, _, _, _, _, _, _)).Times(0);

  std::optional<Error> error;
  callbacks_.on_error =
      base::BindLambdaForTesting([&](Error reported) { error = reported; });

  ASSERT_NO_FATAL_FAILURE(CreatePlayer(/*cached_webm=*/""));
  EXPECT_EQ(error, Error::kUnsupported);
}

// An invalid cached WebM triggers on_cached_video_rejected and falls back to
// playing the built-in video without reporting an error.
TEST_F(NativeSplashVideoPlayerTest,
       InvalidCachedVideoIsRejectedAndPlaysBuiltInVideo) {
  CreatedPlayer created;
  EXPECT_CALL(sbplayer_, Create(_, _, _, _, _, _, _, _))
      .WillOnce(CreatesPlayer(&created));

  bool cached_video_rejected = false;
  callbacks_.on_cached_video_rejected =
      base::BindLambdaForTesting([&] { cached_video_rejected = true; });
  callbacks_.on_error = base::BindOnce([](Error error) {
    ADD_FAILURE() << "Error " << static_cast<int>(error);
  });

  ASSERT_NO_FATAL_FAILURE(CreatePlayer("not a valid webm"));
  EXPECT_TRUE(cached_video_rejected);
  EXPECT_NE(created.player, kSbPlayerInvalid);
}

// If the platform doesn't support VP9, no SbPlayer is created and
// Error::kUnsupported is reported.
TEST_F(NativeSplashVideoPlayerTest, ReportsUnsupportedWhenVp9IsNotSupported) {
  EXPECT_CALL(sbmedia_, CanPlayMimeAndKeySystem(_, _))
      .WillRepeatedly(Return(kSbMediaSupportTypeNotSupported));
  EXPECT_CALL(sbplayer_, Create(_, _, _, _, _, _, _, _)).Times(0);

  std::optional<Error> error;
  callbacks_.on_error =
      base::BindLambdaForTesting([&](Error reported) { error = reported; });

  ASSERT_NO_FATAL_FAILURE(CreatePlayer(/*cached_webm=*/""));
  EXPECT_EQ(error, Error::kUnsupported);
}

// A cached video whose dimensions the platform doesn't play triggers
// on_cached_video_rejected and falls back to the built-in video.
TEST_F(NativeSplashVideoPlayerTest,
       UnsupportedCachedVideoIsRejectedAndPlaysBuiltInVideo) {
  EXPECT_CALL(sbmedia_, CanPlayMimeAndKeySystem(_, _))
      .WillRepeatedly(Return(kSbMediaSupportTypeProbably));
  EXPECT_CALL(sbmedia_,
              CanPlayMimeAndKeySystem(HasSubstr("width=640; height=360"), _))
      .WillOnce(Return(kSbMediaSupportTypeNotSupported));
  CreatedPlayer created;
  EXPECT_CALL(sbplayer_, Create(_, _, _, _, _, _, _, _))
      .WillOnce(CreatesPlayer(&created));

  bool cached_video_rejected = false;
  callbacks_.on_cached_video_rejected =
      base::BindLambdaForTesting([&] { cached_video_rejected = true; });
  callbacks_.on_error = base::BindOnce([](Error error) {
    ADD_FAILURE() << "Error " << static_cast<int>(error);
  });

  ASSERT_NO_FATAL_FAILURE(CreatePlayer(ThreeFrameWebM()));
  EXPECT_TRUE(cached_video_rejected);
  EXPECT_NE(created.player, kSbPlayerInvalid);
}

}  // namespace
}  // namespace content

#endif  // BUILDFLAG(USE_STARBOARD_MEDIA)
