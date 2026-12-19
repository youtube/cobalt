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

// An endurance test of SbPlayer: creates a player, waits until it presents,
// destroys it, and repeats, writing one CSV row per player. It is disabled by
// default and takes its options from --endurance_* flags. See README.md in
// this directory for how to run it.

#include <time.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>

#include "starboard/benchmark/player/endurance_options.h"
#include "starboard/benchmark/player/endurance_player_driver.h"
#include "starboard/benchmark/player/endurance_result.h"
#include "starboard/benchmark/player/endurance_watchdog.h"
#include "starboard/common/log.h"
#include "starboard/common/result.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace starboard {
namespace {

using Clock = EndurancePlayerDriver::Clock;
using WallClock = std::chrono::system_clock;

// The names of the watched steps of an iteration. With "_hung" appended they
// are values of the `status` column.
constexpr std::string_view kStepCreate = "create";
constexpr std::string_view kStepPresenting = "presenting";
constexpr std::string_view kStepDestroy = "destroy";

// Returns the CPU time (user and system) that all threads of this process
// have used so far, or nullopt if the platform cannot tell.
std::optional<Clock::duration> GetProcessCpuTime() {
#if defined(CLOCK_PROCESS_CPUTIME_ID)
  timespec time;
  if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &time) == 0) {
    return std::chrono::duration_cast<Clock::duration>(
        std::chrono::seconds(time.tv_sec) +
        std::chrono::nanoseconds(time.tv_nsec));
  }
#endif
  return std::nullopt;
}

struct MemoryUsage {
  // Resident set size of this process now, and its highest value since the
  // process started, in kB.
  std::optional<int64_t> rss_kb;
  std::optional<int64_t> rss_peak_kb;
};

// Reads VmRSS and VmHWM from /proc/self/status. Both stay unset on platforms
// without that file; Linux and Android have it.
MemoryUsage GetMemoryUsage() {
  MemoryUsage usage;
  std::unique_ptr<FILE, int (*)(FILE*)> file(
      std::fopen("/proc/self/status", "r"), &std::fclose);
  if (!file) {
    return usage;
  }
  char line[256];
  while (std::fgets(line, sizeof(line), file.get())) {
    long long value_kb;  // NOLINT(runtime/int): the type that %lld reads.
    if (std::sscanf(line, "VmRSS: %lld kB", &value_kb) == 1) {
      usage.rss_kb = value_kb;
    } else if (std::sscanf(line, "VmHWM: %lld kB", &value_kb) == 1) {
      usage.rss_peak_kb = value_kb;
    }
  }
  return usage;
}

// Runs the iterations of the test: one player each, from SbPlayerCreate() to
// SbPlayerDestroy(). Every blocking step runs under a watchdog, and every
// iteration gives one row in the results file, whether it succeeded or not,
// so that failures can be counted over a long run.
class EnduranceRunner {
 public:
  // |options| must outlive the runner.
  explicit EnduranceRunner(const EnduranceOptions& options)
      : options_(options), watchdog_(options.hang_timeout) {}

  // Loads every clip of the options, so that no iteration reads a file.
  Result<void> LoadClips() {
    for (const std::string& video_file : options_.video_files) {
      if (Result<void> loaded =
              driver_.LoadDmpFiles(options_.audio_file, video_file);
          !loaded) {
        return loaded;
      }
    }
    return Success();
  }

  // Runs the iterations, writing their rows to |csv|. Stops early after an
  // iteration in which a step hung, because the player is then in an unknown
  // state.
  void Run(CsvWriter* csv) {
    csv_ = csv;
    for (int i = 0; i < options_.iterations; ++i) {
      if (i > 0 && options_.gap > std::chrono::milliseconds::zero()) {
        std::this_thread::sleep_for(options_.gap);
      }
      RunIteration(i);
      if (hung_step_) {
        // Tools that run this test look for "took longer than <N> ms,
        // stopping" in its output. Keep the wording.
        ADD_FAILURE() << "Iteration " << i << ": " << *hung_step_
                      << " took longer than " << options_.hang_timeout.count()
                      << " ms, stopping";
        break;
      }
    }
  }

  // The number of iterations so far that did not end with the status `ok`.
  int failed_iterations() const { return failed_iterations_; }

 private:
  void RunIteration(int iteration) {
    result_ = IterationResult();
    result_.iteration = iteration;
    result_.start_time = WallClock::now();
    result_.video =
        options_.video_files[iteration % options_.video_files.size()];

    StartUp();
    TearDown();
    FinishIteration();
  }

  // Creates the player and feeds it until it presents. Sets the status of
  // |result_| to the step that failed, if one did.
  void StartUp() {
    const Clock::time_point startup_start = Clock::now();
    const std::optional<Clock::duration> cpu_start = GetProcessCpuTime();

    // Creating the player and waiting for it to initialize are one watched
    // step: a player that never initializes is stuck in its creation.
    auto create_result = EndurancePlayerDriver::CreateResult::kCreateFailed;
    bool initialized = false;
    RunWatched(kStepCreate, [&] {
      create_result = driver_.CreatePlayer(options_.audio_file, result_.video,
                                           options_.output_mode);
      if (create_result == EndurancePlayerDriver::CreateResult::kOk) {
        initialized = driver_.WaitUntilInitializedAndSeekToStart();
      }
    });

    const EndurancePlayerDriver::StartupTimes times = driver_.GetStartupTimes();
    if (times.create_start && last_teardown_end_) {
      result_.gap = *times.create_start - *last_teardown_end_;
    }
    if (times.created) {
      result_.create = *times.created - *times.create_start;
    }
    if (times.initialized) {
      result_.create_to_initialized = *times.initialized - *times.create_start;
    }

    switch (create_result) {
      case EndurancePlayerDriver::CreateResult::kOk:
        break;
      case EndurancePlayerDriver::CreateResult::kOutputModeNotSupported:
        result_.status = kStatusOutputModeNotSupported;
        return;
      case EndurancePlayerDriver::CreateResult::kCreateFailed:
        result_.status = kStatusCreateFailed;
        return;
    }
    if (!initialized) {
      result_.status = kStatusInitializeFailed;
      return;
    }
    if (hung_step_) {
      return;
    }

    auto feed_result = EndurancePlayerDriver::FeedResult::kStalled;
    RunWatched(kStepPresenting,
               [&] { feed_result = driver_.FeedUntilPresenting(); });
    if (feed_result != EndurancePlayerDriver::FeedResult::kPresenting) {
      result_.status = kStatusPresentingFailed;
      return;
    }

    result_.create_to_presenting =
        *driver_.GetStartupTimes().presenting - *times.create_start;
    result_.startup_wall = Clock::now() - startup_start;
    const std::optional<Clock::duration> cpu_end = GetProcessCpuTime();
    if (cpu_start && cpu_end) {
      result_.startup_cpu = *cpu_end - *cpu_start;
    }
  }

  // Destroys the player, if StartUp() created one.
  void TearDown() {
    if (driver_.GetStartupTimes().created.has_value()) {
      const Clock::time_point destroy_start = Clock::now();
      RunWatched(kStepDestroy, [&] { driver_.DestroyPlayer(); });
      result_.destroy = Clock::now() - destroy_start;
    }
    last_teardown_end_ = Clock::now();
  }

  // Completes |result_| and writes its row.
  void FinishIteration() {
    const std::optional<EndurancePlayerDriver::PlayerError> error =
        driver_.GetPlayerError();
    if (error) {
      result_.error_code = static_cast<int>(error->error);
      result_.error_message = error->message;
    }
    const MemoryUsage memory = GetMemoryUsage();
    result_.rss_kb = memory.rss_kb;
    result_.rss_peak_kb = memory.rss_peak_kb;
    result_.status =
        ResolveIterationStatus(result_.status, error.has_value(), hung_step_);
    result_.end_time = WallClock::now();

    if (result_.status != kStatusOk) {
      ++failed_iterations_;
    }
    csv_->WriteLine(FormatCsvRow(result_));
    // Tools that run this test look for "Endurance iteration <N> (" in the
    // log, one line per row of the results file. Keep the wording.
    SB_LOG(INFO) << "Endurance iteration " << result_.iteration << " ("
                 << result_.video << "): " << result_.status;
  }

  // Runs |step| under the watchdog. If it does not return within the hang
  // timeout, a row with the status `<name>_hung` is written at once, while
  // the step is still stuck, and |hung_step_| is set when it returns.
  template <typename Step>
  void RunWatched(std::string_view name, Step&& step) {
    // The watchdog reports on its own thread, so it gets a copy of the
    // result as it is now.
    watchdog_.Begin(
        [this, name, partial = result_] { ReportHang(partial, name); });
    step();
    if (watchdog_.End() && !hung_step_) {
      hung_step_ = name;
    }
  }

  // Called on the thread of the watchdog.
  void ReportHang(IterationResult partial, std::string_view step) {
    SB_LOG(ERROR) << "Endurance iteration " << partial.iteration << ": " << step
                  << " has not returned after " << options_.hang_timeout.count()
                  << " ms";
    partial.status = ResolveIterationStatus(partial.status,
                                            /*has_player_error=*/false, step);
    csv_->WriteLine(FormatCsvRow(partial));
  }

  const EnduranceOptions& options_;
  // Set for the duration of Run().
  CsvWriter* csv_ = nullptr;

  EndurancePlayerDriver driver_;
  // The row of the current iteration.
  IterationResult result_;
  // The first step that did not return within the hang timeout.
  std::optional<std::string_view> hung_step_;
  std::optional<Clock::time_point> last_teardown_end_;
  int failed_iterations_ = 0;

  // Declared last, so that it stops before the members its callback uses are
  // destroyed.
  EnduranceWatchdog watchdog_;
};

// Describes the run in "# name: value" lines ahead of the header.
void WriteCsvPreamble(const EnduranceOptions& options, CsvWriter* csv) {
  std::string videos;
  for (const std::string& video_file : options.video_files) {
    videos += (videos.empty() ? "" : ",") + video_file;
  }
  csv->WriteLine("# video: " + videos);
  csv->WriteLine("# audio: " + (options.audio_file.empty()
                                    ? std::string("none")
                                    : options.audio_file));
  csv->WriteLine("# output_mode: " +
                 std::string(OutputModeName(options.output_mode)));
  csv->WriteLine("# iterations: " + std::to_string(options.iterations));
  csv->WriteLine("# requested_gap_ms: " + std::to_string(options.gap.count()));
  csv->WriteLine("# hang_timeout_ms: " +
                 std::to_string(options.hang_timeout.count()));
  csv->WriteLine(FormatCsvHeader());
}

TEST(SbPlayerEnduranceTest, DISABLED_CreateDestroy) {
  // ::testing::internal::GetArgvs() is an internal GoogleTest API. It is used
  // because starboard_test_main owns main(), which leaves no other way to see
  // the command line.
  const Result<EnduranceOptions> options =
      ParseEnduranceOptions(::testing::internal::GetArgvs());
  ASSERT_TRUE(options.has_value()) << options.error();

  EnduranceRunner runner(*options);
  const Result<void> loaded = runner.LoadClips();
  ASSERT_TRUE(loaded.has_value()) << loaded.error();

  // Opened only now, so that a run that cannot start leaves no file.
  CsvWriter csv(options->csv_path);
  ASSERT_TRUE(csv.is_open()) << "Cannot open " << options->csv_path;

  WriteCsvPreamble(*options, &csv);
  // Checked here too, so that a run whose results cannot be stored stops
  // before it has spent hours.
  ASSERT_FALSE(csv.write_failed()) << "Cannot write to " << options->csv_path;
  runner.Run(&csv);

  // Tools that run this test read the number of failed iterations from the
  // failure that this prints, which names the expression. Keep the name
  // failed_iterations.
  EXPECT_EQ(runner.failed_iterations(), 0)
      << runner.failed_iterations() << " of " << options->iterations
      << " iterations failed, see " << options->csv_path;
  EXPECT_FALSE(csv.write_failed())
      << "Lines are missing from " << options->csv_path;
}

}  // namespace
}  // namespace starboard
