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

#ifndef STARBOARD_BENCHMARK_PLAYER_ENDURANCE_PLAYER_DRIVER_H_
#define STARBOARD_BENCHMARK_PLAYER_ENDURANCE_PLAYER_DRIVER_H_

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

#include "starboard/common/result.h"
#include "starboard/media.h"
#include "starboard/player.h"
#include "starboard/shared/starboard/player/video_dmp_reader.h"
#include "starboard/shared/starboard/thread_checker.h"
#include "starboard/testing/fake_graphics_context_provider.h"

namespace starboard {

// Drives one SbPlayer at a time for the endurance test: creates it from .dmp
// files, waits for it to initialize, feeds it samples until it presents, and
// destroys it. All waits on player callbacks are bounded and report failures
// through their return values. A missing .dmp file is reported the same way,
// while a corrupt one still fails fast via the SB_CHECKs of VideoDmpReader.
//
// Lifetime and ownership: owns its FakeGraphicsContextProvider, the SbPlayer
// it created, and every .dmp file it loaded. The player is destroyed by
// DestroyPlayer() or on destruction; the loaded files are kept until
// destruction, so that creating the next player does not read files.
//
// Threading model: thread-affine. All public methods must be called on the
// construction thread (enforced by |thread_checker_|). The SbPlayer callbacks
// may arrive on any thread and synchronize through |mutex_|.
//
// TODO(b/541298090): Much of this duplicates SbPlayerTestFixture and the
// helpers in starboard/nplb/player_test_util.* and
// starboard/nplb/player_creation_param_helpers.*. Move the shared parts into a
// library under starboard/testing/ that both nplb and the player tests use.
class EndurancePlayerDriver {
 public:
  // Monotonic clock used for the timestamps and the bounded waits.
  using Clock = std::chrono::steady_clock;

  enum class CreateResult {
    kOk,
    // The platform does not support the output mode for these files.
    kOutputModeNotSupported,
    // SbPlayerCreate() returned an invalid player.
    kCreateFailed,
  };

  enum class FeedResult {
    kPresenting,
    // The player reported an error through its error callback.
    kError,
    // For the timeout, the player neither asked for samples nor presented.
    kStalled,
  };

  // Default upper bound for the waits on player callbacks. Hitting it means
  // that the player has stalled, so the caller should report an error rather
  // than hang.
  static constexpr Clock::duration kDefaultTimeout = std::chrono::seconds(5);

  // When the startup steps of the current player happened. A step that has
  // not happened is not set. |initialized| and |presenting| are taken inside
  // the player status callback.
  struct StartupTimes {
    std::optional<Clock::time_point> create_start;
    std::optional<Clock::time_point> created;
    std::optional<Clock::time_point> initialized;
    std::optional<Clock::time_point> presenting;
  };

  // The first error the player reported through its error callback.
  struct PlayerError {
    SbPlayerError error;
    std::string message;
  };

  EndurancePlayerDriver();
  ~EndurancePlayerDriver();

  EndurancePlayerDriver(const EndurancePlayerDriver&) = delete;
  EndurancePlayerDriver& operator=(const EndurancePlayerDriver&) = delete;

  // Loads the audio and video .dmp files into memory, unless they are loaded
  // already. An empty name means no stream of that type. Fails if a file
  // cannot be found or has no samples of its type.
  Result<void> LoadDmpFiles(std::string_view audio_file,
                            std::string_view video_file);

  // Creates a player for the given files, which LoadDmpFiles() must have
  // loaded (an empty name means no stream of that type). Does not wait for
  // the player to initialize. Must not be called while a player exists.
  CreateResult CreatePlayer(std::string_view audio_file,
                            std::string_view video_file,
                            SbPlayerOutputMode output_mode);

  // Waits for the player created by CreatePlayer() to report
  // kSbPlayerStateInitialized, then seeks it to the start and sets the
  // playback rate to 1.0, so that it asks for samples. Returns false if the
  // player reports an error or |timeout| expires first, or if the playback
  // rate cannot be set.
  bool WaitUntilInitializedAndSeekToStart(
      Clock::duration timeout = kDefaultTimeout);

  // Writes samples as the player asks for them, and the end of each stream
  // after its last sample, until the player reports kSbPlayerStatePresenting.
  // |timeout| bounds how long the player may go without asking for samples,
  // not the whole call.
  FeedResult FeedUntilPresenting(Clock::duration timeout = kDefaultTimeout);

  // Destroys the player, if there is one.
  void DestroyPlayer();

  // The times and the first error of the last player that CreatePlayer() was
  // called for. They stay readable after DestroyPlayer().
  StartupTimes GetStartupTimes();
  std::optional<PlayerError> GetPlayerError();

 private:
  struct LoadedDmp {
    std::unique_ptr<VideoDmpReader> reader;
    // Kept here because the SbPlayerCreationParam only points to it.
    std::string mime;
  };

  static void DeallocateSampleCallback(SbPlayer player,
                                       void* context,
                                       const void* sample_buffer);
  static void DecoderStatusCallback(SbPlayer player,
                                    void* context,
                                    SbMediaType type,
                                    SbPlayerDecoderState state,
                                    int ticket);
  static void PlayerStatusCallback(SbPlayer player,
                                   void* context,
                                   SbPlayerState state,
                                   int ticket);
  static void PlayerErrorCallback(SbPlayer player,
                                  void* context,
                                  SbPlayerError error,
                                  const char* message);

  Result<LoadedDmp*> LoadDmp(std::string_view file, SbMediaType type);
  SbPlayerCreationParam GetCreationParam(SbPlayerOutputMode output_mode);
  void ResetStateForNewPlayer();
  void SeekToStart();
  void WriteSamples(SbMediaType type);
  void PumpDecodeTarget();

  ThreadChecker thread_checker_;

  FakeGraphicsContextProvider graphics_context_provider_;

  // The members down to |video_end_of_stream_written_| are only accessed on
  // the thread of |thread_checker_|.
  SbPlayer player_ = kSbPlayerInvalid;
  SbPlayerOutputMode output_mode_ = kSbPlayerOutputModeInvalid;
  std::optional<Clock::time_point> create_start_time_;
  std::optional<Clock::time_point> created_time_;

  // The loaded files by name, for each stream type. A file that has both
  // audio and video is loaded once for each type it is used as.
  std::map<std::string, LoadedDmp, std::less<>> loaded_audio_dmps_;
  std::map<std::string, LoadedDmp, std::less<>> loaded_video_dmps_;

  // The files of the current player; null if it has no stream of that type.
  // They point into the maps above.
  LoadedDmp* audio_dmp_ = nullptr;
  LoadedDmp* video_dmp_ = nullptr;

  size_t next_audio_sample_index_ = 0;
  size_t next_video_sample_index_ = 0;
  bool audio_end_of_stream_written_ = false;
  bool video_end_of_stream_written_ = false;

  // Guards the members below, which the player callbacks write. Every change
  // is signalled through |condition_variable_|.
  std::mutex mutex_;
  std::condition_variable condition_variable_;

  // The ticket of the last seek. Callbacks that carry another ticket belong
  // to an earlier seek and are ignored.
  int ticket_ = SB_PLAYER_INITIAL_TICKET;
  std::optional<Clock::time_point> initialized_time_;
  std::optional<Clock::time_point> presenting_time_;
  std::optional<PlayerError> player_error_;
  bool audio_needs_data_ = false;
  bool video_needs_data_ = false;
};

}  // namespace starboard

#endif  // STARBOARD_BENCHMARK_PLAYER_ENDURANCE_PLAYER_DRIVER_H_
