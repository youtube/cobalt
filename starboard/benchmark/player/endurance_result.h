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

#ifndef STARBOARD_BENCHMARK_PLAYER_ENDURANCE_RESULT_H_
#define STARBOARD_BENCHMARK_PLAYER_ENDURANCE_RESULT_H_

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

namespace starboard {

// The values of the `status` column of the CSV file: how an iteration ended.
// Tools that read the file know these names, so changing one changes the
// contract with them.
inline constexpr char kStatusOk[] = "ok";
// The player reported an error although every step of the iteration succeeded.
inline constexpr char kStatusError[] = "error";
// The step that failed.
inline constexpr char kStatusOutputModeNotSupported[] =
    "output_mode_not_supported";
inline constexpr char kStatusCreateFailed[] = "create_failed";
inline constexpr char kStatusInitializeFailed[] = "initialize_failed";
inline constexpr char kStatusPresentingFailed[] = "presenting_failed";
// Follows the name of a step that did not return in time, as in
// `create_hung`.
inline constexpr char kStatusHungSuffix[] = "_hung";

// Returns the status of an iteration whose steps ended with |step_status|.
// A step that hung overrides everything else, and a player error turns `ok`
// into `error`.
std::string ResolveIterationStatus(std::string_view step_status,
                                   bool has_player_error,
                                   std::optional<std::string_view> hung_step);

// What the test measured in one iteration, which is one row of the CSV file.
// A duration or a number that is not set was not measured, for example
// because the iteration failed before that step, and gives an empty field.
struct IterationResult {
  using Duration = std::chrono::steady_clock::duration;
  using WallTime = std::chrono::system_clock::time_point;

  int iteration = 0;
  WallTime start_time;
  std::optional<WallTime> end_time;
  std::string video;
  // From the end of the previous iteration, which is the return of its
  // SbPlayerDestroy() if it had a player, to the start of this
  // SbPlayerCreate().
  std::optional<Duration> gap;
  // How long SbPlayerCreate() took.
  std::optional<Duration> create;
  // From the start of SbPlayerCreate() to the player status callbacks.
  std::optional<Duration> create_to_initialized;
  std::optional<Duration> create_to_presenting;
  // How long SbPlayerDestroy() took.
  std::optional<Duration> destroy;
  // One of the status names above. Written to the file as it is.
  std::string status = kStatusOk;
  // The first error the player reported, if any. An error that has no code
  // only has a message.
  std::optional<int> error_code;
  std::string error_message;
  // Wall time and CPU time of the whole process from before SbPlayerCreate()
  // until the player was seen to present.
  std::optional<Duration> startup_wall;
  std::optional<Duration> startup_cpu;
  // Resident set size of the process after the player was destroyed, and its
  // highest value since the process started.
  std::optional<int64_t> rss_kb;
  std::optional<int64_t> rss_peak_kb;
};

// The header line of the CSV file and the line for |result|, without a line
// end. Both come from one list of columns, so they cannot get out of step.
std::string FormatCsvHeader();
std::string FormatCsvRow(const IterationResult& result);

// Writes lines to the results file, flushing after each, so that the rows
// written so far survive a crash of the test. Thread-safe.
class CsvWriter {
 public:
  // Creates the file, replacing one that exists. Check is_open() afterwards.
  explicit CsvWriter(const std::string& path);

  bool is_open() const { return file_ != nullptr; }

  // Writes |line| and a line end. Does nothing once a write has failed.
  void WriteLine(std::string_view line);

  // True if a line could not be written in full, for example because the
  // storage is full. The file then lacks that line and all later ones.
  bool write_failed() const;

 private:
  struct FileCloser {
    void operator()(FILE* file) const { std::fclose(file); }
  };

  mutable std::mutex mutex_;
  const std::unique_ptr<FILE, FileCloser> file_;
  bool write_failed_ = false;
};

}  // namespace starboard

#endif  // STARBOARD_BENCHMARK_PLAYER_ENDURANCE_RESULT_H_
