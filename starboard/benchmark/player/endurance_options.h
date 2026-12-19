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

#ifndef STARBOARD_BENCHMARK_PLAYER_ENDURANCE_OPTIONS_H_
#define STARBOARD_BENCHMARK_PLAYER_ENDURANCE_OPTIONS_H_

#include <chrono>
#include <string>
#include <string_view>
#include <vector>

#include "starboard/common/result.h"
#include "starboard/player.h"

namespace starboard {

// The options of the endurance test. Each is set by a flag
// --endurance_<name>=<value> on the test command line; the prefix keeps them
// apart from the flags of the test runner.
struct EnduranceOptions {
  // --endurance_iterations: how many players to create and destroy.
  int iterations = 20;
  // --endurance_gap_ms: the pause between destroying a player and creating the
  // next one.
  std::chrono::milliseconds gap{0};
  // --endurance_hang_timeout_ms: how long a step of an iteration may take
  // before it is reported as hung.
  std::chrono::milliseconds hang_timeout = std::chrono::seconds(30);
  // --endurance_video: a comma-separated list of .dmp files. Iteration i uses
  // entry i modulo the length of the list.
  std::vector<std::string> video_files = {"vertical_1080p_24_fps_399_av1.dmp"};
  // --endurance_audio: a .dmp file. "none" or an empty value creates players
  // without audio, and leaves this empty.
  std::string audio_file = "beneath_the_canopy_aac_stereo.dmp";
  // --endurance_output_mode: punch_out or decode_to_texture.
  SbPlayerOutputMode output_mode = kSbPlayerOutputModePunchOut;
  // --endurance_csv: where the results are written. Required, and it must be
  // absolute, because the working directory of a test app is not writable.
  std::string csv_path;
};

// Reads the options from |args|, the command line of the test. Arguments that
// do not start with "--endurance" are ignored. Fails with a message that names
// the flag if one is malformed, unknown, given twice or out of range, or if
// --endurance_csv is missing.
Result<EnduranceOptions> ParseEnduranceOptions(
    const std::vector<std::string>& args);

// The name of |output_mode| as --endurance_output_mode takes it, or "invalid"
// for kSbPlayerOutputModeInvalid, which the flag cannot select.
std::string_view OutputModeName(SbPlayerOutputMode output_mode);

}  // namespace starboard

#endif  // STARBOARD_BENCHMARK_PLAYER_ENDURANCE_OPTIONS_H_
