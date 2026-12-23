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

#include "starboard/benchmark/player/endurance_options.h"

#include <charconv>
#include <chrono>
#include <cstddef>
#include <map>
#include <optional>
#include <system_error>
#include <utility>

namespace starboard {
namespace {

constexpr std::string_view kFlagStart = "--endurance";
constexpr std::string_view kFlagPrefix = "--endurance_";
constexpr std::string_view kNoAudio = "none";
constexpr std::string_view kPunchOut = "punch_out";
constexpr std::string_view kDecodeToTexture = "decode_to_texture";

std::string FlagName(std::string_view name) {
  return std::string(kFlagPrefix) + std::string(name);
}

// Collects the --endurance_<name>=<value> arguments of |args| by name.
Result<std::map<std::string, std::string>> CollectFlags(
    const std::vector<std::string>& args) {
  std::map<std::string, std::string> flags;
  for (const std::string& arg : args) {
    const std::string_view argument(arg);
    // Anything that starts like an endurance flag has to be a well-formed
    // one, so that a typing mistake is not silently ignored.
    if (argument.substr(0, kFlagStart.size()) != kFlagStart) {
      continue;
    }
    const bool has_prefix =
        argument.substr(0, kFlagPrefix.size()) == kFlagPrefix;
    const size_t equals = has_prefix ? argument.find('=', kFlagPrefix.size())
                                     : std::string_view::npos;
    if (equals == std::string_view::npos || equals == kFlagPrefix.size()) {
      return Failure("Malformed flag '" + arg + "' (expected " +
                     FlagName("<name>=<value>") + ")");
    }
    std::string name(
        argument.substr(kFlagPrefix.size(), equals - kFlagPrefix.size()));
    if (flags.count(name) > 0) {
      return Failure("Duplicate flag '" + FlagName(name) + "'");
    }
    flags.emplace(std::move(name), std::string(argument.substr(equals + 1)));
  }
  return flags;
}

// Returns the integer that all of |value| spells, if it is at least
// |min_value|.
std::optional<int> ParseInt(std::string_view value, int min_value) {
  int result;
  const char* end = value.data() + value.size();
  auto [ptr, error] = std::from_chars(value.data(), end, result);
  if (error != std::errc() || ptr != end || result < min_value) {
    return std::nullopt;
  }
  return result;
}

// An option that is an integer: its flag without the prefix, the least
// value it takes, and how the value is stored.
struct IntFlag {
  const char* name;
  int min_value;
  void (*set)(EnduranceOptions* options, int value);
};

constexpr IntFlag kIntFlags[] = {
    {"iterations", /*min_value=*/1,
     [](EnduranceOptions* options, int value) { options->iterations = value; }},
    {"gap_ms", /*min_value=*/0,
     [](EnduranceOptions* options, int value) {
       options->gap = std::chrono::milliseconds(value);
     }},
    {"hang_timeout_ms", /*min_value=*/1,
     [](EnduranceOptions* options, int value) {
       options->hang_timeout = std::chrono::milliseconds(value);
     }},
};

// Splits a comma-separated list of .dmp file names. Fails if the list or an
// entry is empty, or if an entry contains whitespace.
Result<std::vector<std::string>> ParseVideoFiles(std::string_view value) {
  std::vector<std::string> files;
  size_t start = 0;
  while (start <= value.size()) {
    size_t end = value.find(',', start);
    if (end == std::string_view::npos) {
      end = value.size();
    }
    const std::string_view entry = value.substr(start, end - start);
    if (entry.empty() ||
        entry.find_first_of(" \t\r\n") != std::string_view::npos) {
      return Failure(FlagName("video") + " has invalid entry '" +
                     std::string(entry) + "' in '" + std::string(value) + "'");
    }
    files.emplace_back(entry);
    start = end + 1;
  }
  return files;
}

}  // namespace

Result<EnduranceOptions> ParseEnduranceOptions(
    const std::vector<std::string>& args) {
  Result<std::map<std::string, std::string>> collected = CollectFlags(args);
  if (!collected) {
    return Unexpected(std::move(collected.error()));
  }
  std::map<std::string, std::string>& flags = collected.value();
  // Removes the flag, so that what is left at the end is unknown.
  auto take_flag = [&flags](const char* name) -> std::optional<std::string> {
    auto it = flags.find(name);
    if (it == flags.end()) {
      return std::nullopt;
    }
    std::string value = std::move(it->second);
    flags.erase(it);
    return value;
  };

  EnduranceOptions options;
  for (const IntFlag& flag : kIntFlags) {
    const std::optional<std::string> value = take_flag(flag.name);
    if (!value) {
      continue;
    }
    const std::optional<int> parsed = ParseInt(*value, flag.min_value);
    if (!parsed) {
      return Failure(FlagName(flag.name) + " must be an integer of at least " +
                     std::to_string(flag.min_value));
    }
    flag.set(&options, *parsed);
  }
  if (auto value = take_flag("video")) {
    Result<std::vector<std::string>> video_files = ParseVideoFiles(*value);
    if (!video_files) {
      return Unexpected(std::move(video_files.error()));
    }
    options.video_files = std::move(video_files.value());
  }
  if (auto value = take_flag("audio")) {
    // An empty value also means no audio. "none" exists because some test
    // launchers drop the "=" of a flag that has an empty value.
    options.audio_file = *value == kNoAudio ? std::string() : std::move(*value);
  }
  if (auto value = take_flag("output_mode")) {
    if (*value == kPunchOut) {
      options.output_mode = kSbPlayerOutputModePunchOut;
    } else if (*value == kDecodeToTexture) {
      options.output_mode = kSbPlayerOutputModeDecodeToTexture;
    } else {
      return Failure(FlagName("output_mode") + " must be " +
                     std::string(kPunchOut) + " or " +
                     std::string(kDecodeToTexture));
    }
  }
  if (auto value = take_flag("csv")) {
    options.csv_path = std::move(*value);
  }

  if (!flags.empty()) {
    return Failure("Unknown flag '" + FlagName(flags.begin()->first) + "'");
  }
  if (options.csv_path.empty() || options.csv_path[0] != '/') {
    return Failure(FlagName("csv") + "=<absolute path> is required");
  }
  return options;
}

std::string_view OutputModeName(SbPlayerOutputMode output_mode) {
  switch (output_mode) {
    case kSbPlayerOutputModePunchOut:
      return kPunchOut;
    case kSbPlayerOutputModeDecodeToTexture:
      return kDecodeToTexture;
    case kSbPlayerOutputModeInvalid:
      break;
  }
  return "invalid";
}

}  // namespace starboard
